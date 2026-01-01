// Tests of the hair's motion on the live MetaHuman (AMwhLiveFace): a turn of the head alone (mwh.headturn), and a per-frame line that says how a
// motion runs along the strands (mwh.Trace.HairWave): how far the points at a third, at two thirds and at the tip of the longer guides are from where
// the head alone would carry them. Docs/CYCLE8.md, "Hair that moves like hair".

#include "AnimationRuntime.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "GroomComponent.h"
#include "HAL/IConsoleManager.h"
#include "MwhAnimInstance.h"
#include "MwhAnimTypes.h"
#include "MwhHairSimAsset.h"
#include "MwhHairSimComponent.h"
#include "MwhHairSimulation.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhSecondaryComponent.h"

namespace
{
	TAutoConsoleVariable<int32> CVarTraceHairWave(TEXT("mwh.Trace.HairWave"), 0,
		TEXT("A test line (UE_RUN MWH_HAIR_WAVE) every N frames (0: none) for each simulated group of each groom: over the guides longer than the group's 60th percentile, how far the points at a third, ")
		TEXT("at two thirds and at the tip are from their kinematic place (cm), the tips' median, p90, rise and offset in the head's frame, the strands whose lower half is far off, the edges' stretch, ")
		TEXT("and since the window began (mwh.Trace.HairWaveWindow) how far the tips travelled and how many points rose over 3 cm."));
	TAutoConsoleVariable<FString> CVarTraceHairWaveTag(TEXT("mwh.Trace.HairWaveTag"), TEXT("-"),
		TEXT("A word that every UE_RUN MWH_HAIR_WAVE line carries (tag=), to tell the parts of a test run apart; a new word starts a new window of the running numbers."));
	TAutoConsoleVariable<int32> CVarTraceHairGap(TEXT("mwh.Trace.HairGap"), 0,
		TEXT("With mwh.Trace.HairWave: a second test line (UE_RUN MWH_HAIR_GAP) every N of its frames (0: none) for each simulated groom: how many guide points and guides are inside the body's skin as drawn, ")
		TEXT("and how far from it (cm) the points are whose groomed place, as the head carries it, is outside the trunk's and arms' skin and within 6 cm of it (place_p50: those places; gap_p50, gap_p90: the hair). ")
		TEXT("under_strands: the guides over 1 cm inside that lie under their nearest vertex, no more than 1.5 cm beside it (the others hang over the neck's opening in the body's mesh); ")
		TEXT("collar: points and guides more than 0.4 cm under the worn garment about the neck, and the deepest (cm)."));
	/** How far from the skin mwh.Trace.HairGap looks (cm) */
	constexpr float HairGapReach = 6.f;
	/** The window the trace's running numbers count from (the tips' travel, the points that rose): another number starts a new one */
	int32 GHairWaveWindow = 0;
	FAutoConsoleCommand CmdHairWaveWindow(TEXT("mwh.Trace.HairWaveWindow"),
		TEXT("Starts a new window for mwh.Trace.HairWave's running numbers (travel, up3_ever): they count from now."),
		FConsoleCommandDelegate::CreateLambda([]() { ++GHairWaveWindow; }));

	/** The share of the guides taken as the longer ones: those at least as long as this percentile of the group's lengths */
	constexpr float HairWaveLongShare = 0.6f;

	/** The value at a share of a list's way from its least to its most (sorts the list) */
	float HairWavePercentile(TArray<float>& Values, float Share)
	{
		if (Values.IsEmpty())
		{
			return 0.f;
		}
		Values.Sort();
		return Values[FMath::Clamp(int32(float(Values.Num()) * Share), 0, Values.Num() - 1)];
	}

	double HairWaveMean(const TArray<float>& Values)
	{
		double Sum = 0.0;
		for (const float Value : Values)
		{
			Sum += Value;
		}
		return Values.IsEmpty() ? 0.0 : Sum / double(Values.Num());
	}
}

/** What the trace keeps of one group between its lines */
struct FMwhHairWaveGroup
{
	TWeakObjectPtr<const UMwhHairSimAsset> Asset;
	/** Per guide: one of the longer ones */
	TArray<uint8> Long;
	int32 NumLong = 0;
	/** The median length of those (cm) */
	float LongLength = 0.f;
	/** Since the window began: per guide the box its tip's offset has moved in (the head's frame), per point its largest rise (cm, world up) */
	TArray<FBox3f> TipBox;
	TArray<float> MostRise;
	int32 Window = -1;
	FString Tag;
};

struct FMwhHairDynTests
{
	// ---- mwh.headturn: from one turn of the head to another, eased; held; and back
	double Start = 0.0;
	FQuat From = FQuat::Identity;
	FQuat To = FQuat::Identity;
	float Seconds = 0.45f;
	float Hold = 0.f;
	bool bBack = false;

	// ---- mwh.Trace.HairWave
	FDelegateHandle Handle;
	int32 Frame = 0;
	double Time = 0.0;
	/** Per groom slot and group */
	TArray<TArray<FMwhHairWaveGroup>> Groups;

	/** The head's turn at a world time (component space of the body) */
	FQuat TurnAt(double Now) const
	{
		// (no speed and no acceleration at either end: x^3 (6 x^2 - 15 x + 10))
		auto Ease = [](double X)
		{
			X = FMath::Clamp(X, 0.0, 1.0);
			return X * X * X * (X * (6.0 * X - 15.0) + 10.0);
		};
		const double Elapsed = Now - Start;
		double Share = 1.0;
		if (Elapsed < double(Seconds))
		{
			Share = Ease(Elapsed / double(Seconds));
		}
		else if (bBack && Elapsed >= double(Seconds) + double(Hold))
		{
			Share = 1.0 - Ease((Elapsed - double(Seconds) - double(Hold)) / double(Seconds));
		}
		return FQuat::Slerp(From, To, float(Share));
	}
};

void AMwhLiveFace::StartHeadTurn(float Yaw, float Pitch, float Roll, float Seconds, float Hold, bool bBack)
{
	if (!HairDynTests)
	{
		HairDynTests = MakeShared<FMwhHairDynTests>();
	}
	FMwhHairDynTests& Tests = *HairDynTests;
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	// (from wherever the last turn has the head now)
	Tests.From = Tests.TurnAt(Now);
	// The body looks along +Y of its component space with Z up: the yaw about Z (a positive one turns the face towards -X), the nod about X with the
	// chin going down, the tilt about Y (a positive one takes the crown towards +X)
	Tests.To = FQuat(FVector::UpVector, FMath::DegreesToRadians(double(Yaw))) * FQuat(FVector(-1.0, 0.0, 0.0), FMath::DegreesToRadians(double(Pitch)))
		* FQuat(FVector(0.0, 1.0, 0.0), FMath::DegreesToRadians(double(Roll)));
	Tests.Seconds = FMath::Max(Seconds, 0.01f);
	Tests.Hold = FMath::Max(Hold, 0.f);
	Tests.bBack = bBack;
	Tests.Start = Now;
	const double Stop = Now + double(Tests.Seconds);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HEADTURN yaw=%.1f pitch=%.1f roll=%.1f seconds=%.3f hold=%.3f back=%d start=%.4f stop=%.4f back_start=%.4f back_stop=%.4f"),
		Yaw, Pitch, Roll, Tests.Seconds, Tests.Hold, bBack ? 1 : 0, Now, Stop, bBack ? Stop + double(Tests.Hold) : -1.0, bBack ? Stop + double(Tests.Hold) + double(Tests.Seconds) : -1.0));
}

void AMwhLiveFace::RestartHairSims()
{
	int32 Count = 0;
	for (const TObjectPtr<UMwhHairSimComponent>& Sim : HairSimComponents)
	{
		if (Sim && Sim->GetSimAsset())
		{
			Sim->ResetSimulation();
			++Count;
		}
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HAIR_RESTART t=%.4f grooms=%d"), GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0, Count));
}

void AMwhLiveFace::UpdateHairDynTests(FMwhPlayback& Playback)
{
	const bool bTrace = CVarTraceHairWave.GetValueOnGameThread() > 0;
	if (!HairDynTests)
	{
		if (!bTrace)
		{
			return;
		}
		HairDynTests = MakeShared<FMwhHairDynTests>();
	}
	FMwhHairDynTests& Tests = *HairDynTests;
	if (GetWorld())
	{
		Playback.HeadTurn = Tests.TurnAt(GetWorld()->GetTimeSeconds());
	}
	if (bTrace && !Tests.Handle.IsValid())
	{
		// (the lines are written once the frame's ticks have run: from the frame's own solve and the pose it followed)
		Tests.Handle = FWorldDelegates::OnWorldPostActorTick.AddUObject(this, &AMwhLiveFace::TraceHairWaveAfterTick);
	}
}

void AMwhLiveFace::TraceHairWaveAfterTick(UWorld* World, ELevelTick TickType, float DeltaSeconds)
{
	FMwhHairDynTests* Tests = HairDynTests.Get();
	if (World != GetWorld() || !Tests)
	{
		return;
	}
	const int32 Every = CVarTraceHairWave.GetValueOnGameThread();
	if (Every <= 0)
	{
		FWorldDelegates::OnWorldPostActorTick.Remove(Tests->Handle);
		Tests->Handle.Reset();
		return;
	}
	if (++Tests->Frame % Every != 0 || !FaceComponent || !FaceComponent->GetSkinnedAsset())
	{
		return;
	}
	const double Now = World->GetTimeSeconds();
	const float Dt = Tests->Time > 0.0 ? float(Now - Tests->Time) : 0.f;
	Tests->Time = Now;
	const FString Clip = AnimLibrary && AnimLibrary->Clips.IsValidIndex(PreviewClip) ? AnimLibrary->Clips[PreviewClip].Name : FString(TEXT("-"));
	const FString Tag = CVarTraceHairWaveTag.GetValueOnGameThread();

	// the head's frame: the groom's space (the face's component space) turned as the head bone is turned from its reference pose
	const int32 Head = FaceComponent->GetBoneIndex(TEXT("head"));
	const FTransform HeadNow = Head != INDEX_NONE ? FaceComponent->GetBoneTransform(Head, FTransform::Identity) : FTransform::Identity;
	const FTransform HeadRef = Head != INDEX_NONE ? FAnimationRuntime::GetComponentSpaceTransformRefPose(FaceComponent->GetSkinnedAsset()->GetRefSkeleton(), Head) : FTransform::Identity;
	const FQuat HeadTurn = (HeadNow.GetRotation() * HeadRef.GetRotation().Inverse()).GetNormalized();
	const FQuat4f Turn(HeadTurn);
	const FVector3f HeadAt(HeadNow.GetLocation());
	const FQuat4f ToWorld(FaceComponent->GetComponentTransform().GetRotation());
	const FVector HeadWorld = FaceComponent->GetComponentTransform().TransformPosition(HeadNow.GetLocation());
	double TurnAngle = FMath::RadiansToDegrees(HeadTurn.GetAngle());
	TurnAngle = TurnAngle > 180.0 ? 360.0 - TurnAngle : TurnAngle;
	const FVector3f Axes[3] = { FVector3f(1.f, 0.f, 0.f), FVector3f(0.f, 1.f, 0.f), FVector3f(0.f, 0.f, 1.f) };

	Tests->Groups.SetNum(HairSimComponents.Num());
	for (int32 Slot = 0; Slot < HairSimComponents.Num(); ++Slot)
	{
		UMwhHairSimComponent* Sim = HairSimComponents[Slot].Get();
		const UMwhHairSimAsset* Asset = Sim ? Sim->GetSimAsset() : nullptr;
		if (!Asset || !GroomComponents.IsValidIndex(Slot) || !GroomComponents[Slot] || !GroomComponents[Slot]->IsVisible())
		{
			continue;
		}
		TArray<FMwhHairWaveGroup>& Groups = Tests->Groups[Slot];
		Groups.SetNum(Asset->Groups.Num());
		for (int32 Group = 0; Group < Asset->Groups.Num(); ++Group)
		{
			const FMwhHairSimGroup& G = Asset->Groups[Group];
			TArray<FVector3f> Fed, Kinematic;
			if (G.CurveOffsets.Num() != G.NumCurves + 1 || !Sim->GetFedPoints(Group, Fed) || !Sim->GetKinematicPoints(Group, Kinematic) || Fed.Num() != Kinematic.Num()
				|| Fed.Num() != G.RestPositions.Num() || G.NumCurves <= 0)
			{
				continue;
			}
			FMwhHairWaveGroup& State = Groups[Group];
			if (State.Asset.Get() != Asset || State.Long.Num() != G.NumCurves)
			{
				// the longer guides: at least as long at rest as the group's 60th percentile
				State.Asset = Asset;
				TArray<float> Lengths;
				Lengths.SetNumZeroed(G.NumCurves);
				for (int32 Curve = 0; Curve < G.NumCurves; ++Curve)
				{
					for (int32 Point = G.CurveOffsets[Curve] + 1; Point < G.CurveOffsets[Curve + 1]; ++Point)
					{
						Lengths[Curve] += FVector3f::Dist(G.RestPositions[Point], G.RestPositions[Point - 1]);
					}
				}
				TArray<float> Sorted = Lengths;
				const float Least = HairWavePercentile(Sorted, HairWaveLongShare);
				State.Long.SetNumZeroed(G.NumCurves);
				TArray<float> LongLengths;
				for (int32 Curve = 0; Curve < G.NumCurves; ++Curve)
				{
					State.Long[Curve] = Lengths[Curve] >= Least ? 1 : 0;
					if (State.Long[Curve])
					{
						LongLengths.Add(Lengths[Curve]);
					}
				}
				State.NumLong = LongLengths.Num();
				State.LongLength = HairWavePercentile(LongLengths, 0.5f);
				State.Window = -1;
			}
			if (State.Window != GHairWaveWindow || State.Tag != Tag || State.MostRise.Num() != Fed.Num())
			{
				State.Window = GHairWaveWindow;
				State.Tag = Tag;
				State.TipBox.Init(FBox3f(ForceInit), G.NumCurves);
				State.MostRise.Init(-TNumericLimits<float>::Max(), Fed.Num());
			}

			TArray<float> Third, TwoThirds, Tip, AllTip, Stretch, Travel;
			FVector3f TipInHead = FVector3f::ZeroVector;
			FVector3f Swing = FVector3f::ZeroVector;
			int32 SwingCount[3] = { 0, 0, 0 };
			double Rise = 0.0;
			int32 Off3 = 0, Off5 = 0, All3 = 0, All5 = 0, Up3 = 0, UpEver = 0, NumPoints = 0, NumCurves = 0;
			for (int32 Curve = 0; Curve < G.NumCurves; ++Curve)
			{
				const int32 First = G.CurveOffsets[Curve];
				const int32 Count = G.CurveOffsets[Curve + 1] - First;
				if (Count < 2)
				{
					continue;
				}
				++NumCurves;
				const int32 Last = First + Count - 1;
				const int32 Half = First + Count / 2;
				double Lower = 0.0;
				for (int32 Point = First; Point <= Last; ++Point)
				{
					// the point's offset from where the head alone would carry it
					const FVector3f Offset = Fed[Point] - Kinematic[Point];
					const float Up = ToWorld.RotateVector(Offset).Z;
					State.MostRise[Point] = FMath::Max(State.MostRise[Point], Up);
					Up3 += Up > 3.f ? 1 : 0;
					UpEver += State.MostRise[Point] > 3.f ? 1 : 0;
					++NumPoints;
					if (Point >= Half)
					{
						Lower += double(Offset.Size());
					}
					if (Point > First)
					{
						// (against the same edge of the kinematic pose: the binding's fit to this head, whose edges are not the groom's own)
						const float Edge = FVector3f::Dist(Kinematic[Point], Kinematic[Point - 1]);
						if (Edge > 1.e-4f)
						{
							Stretch.Add(FVector3f::Dist(Fed[Point], Fed[Point - 1]) / Edge - 1.f);
						}
					}
				}
				Lower /= double(Last - Half + 1);
				All3 += Lower > 3.0 ? 1 : 0;
				All5 += Lower > 5.0 ? 1 : 0;
				const FVector3f TipOffset = Fed[Last] - Kinematic[Last];
				const FVector3f InHead = Turn.UnrotateVector(TipOffset);
				AllTip.Add(TipOffset.Size());
				State.TipBox[Curve] += InHead;
				if (!State.Long[Curve])
				{
					continue;
				}
				Off3 += Lower > 3.0 ? 1 : 0;
				Off5 += Lower > 5.0 ? 1 : 0;
				const int32 AtThird = First + FMath::RoundToInt32(float(Count - 1) / 3.f);
				const int32 AtTwoThirds = First + FMath::RoundToInt32(float(Count - 1) * 2.f / 3.f);
				Third.Add((Fed[AtThird] - Kinematic[AtThird]).Size());
				TwoThirds.Add((Fed[AtTwoThirds] - Kinematic[AtTwoThirds]).Size());
				Tip.Add(TipOffset.Size());
				TipInHead += InHead;
				Rise += double(ToWorld.RotateVector(TipOffset).Z);
				const FVector3f Extent = State.TipBox[Curve].GetSize();
				Travel.Add(Extent.GetMax());
				// how far round each of the head's axes the tip is from its place (cm along its circle about the axis): a turn's lag has one sign for every strand
				const FVector3f Arm = Turn.UnrotateVector(Kinematic[Last] - HeadAt);
				for (int32 Axis = 0; Axis < 3; ++Axis)
				{
					const FVector3f Tangent = FVector3f::CrossProduct(Axes[Axis], Arm);
					const float Size = Tangent.Size();
					if (Size > 0.5f)
					{
						Swing[Axis] += FVector3f::DotProduct(Tangent, InHead) / Size;
						++SwingCount[Axis];
					}
				}
			}
			if (Tip.IsEmpty() || NumPoints == 0)
			{
				continue;
			}
			const float Long = float(Tip.Num());
			TipInHead /= Long;
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				Swing[Axis] /= float(FMath::Max(SwingCount[Axis], 1));
			}
			const double ThirdMean = HairWaveMean(Third), TwoThirdsMean = HairWaveMean(TwoThirds), TipMean = HairWaveMean(Tip);
			const float TipP50 = HairWavePercentile(Tip, 0.5f), TipP90 = HairWavePercentile(Tip, 0.9f), AllP90 = HairWavePercentile(AllTip, 0.9f);
			const float TravelP50 = HairWavePercentile(Travel, 0.5f), TravelP90 = HairWavePercentile(Travel, 0.9f);
			const float StretchP99 = HairWavePercentile(Stretch, 0.99f);
			const FMwhHairSimStats& Stats = Sim->GetStats();
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HAIR_WAVE t=%.4f tag=%s clip=%s ct=%.3f item=%s group=%d dt=%.5f n=%d long=%d len=%.1f m13=%.3f m23=%.3f tip=%.3f tip_p50=%.3f tip_p90=%.3f all_p90=%.3f ")
				TEXT("tip_h=%.2f/%.2f/%.2f swing=%.2f/%.2f/%.2f rise=%.3f up3=%.4f up3_ever=%.4f off3=%.4f off5=%.4f all3=%.4f all5=%.4f travel=%.2f/%.2f stretch_p99=%.4f steps=%d solve_ms=%.2f sim_ms=%.2f home=%d ")
				TEXT("turn=%.1f head=%.1f/%.1f/%.1f"),
				Now, *Tag, *Clip, AnimTime, *Asset->GetName(), Group, Dt, NumCurves, Tip.Num(), State.LongLength, ThirdMean, TwoThirdsMean, TipMean, TipP50, TipP90, AllP90,
				TipInHead.X, TipInHead.Y, TipInHead.Z, Swing.X, Swing.Y, Swing.Z, Rise / double(Long), float(Up3) / float(NumPoints), float(UpEver) / float(NumPoints),
				float(Off3) / Long, float(Off5) / Long, float(All3) / float(FMath::Max(NumCurves, 1)), float(All5) / float(FMath::Max(NumCurves, 1)), TravelP50, TravelP90, StretchP99,
				Stats.SubSteps, Stats.SolveMs, Stats.SimulatedMs, Stats.Home, TurnAngle, HeadWorld.X, HeadWorld.Y, HeadWorld.Z));
		}
		// (mwh.Trace.HairGap) the guides against the body's skin as drawn
		const int32 GapEvery = CVarTraceHairGap.GetValueOnGameThread();
		if (GapEvery <= 0 || Tests->Frame % GapEvery != 0 || !Secondary || !BodyComponent)
		{
			continue;
		}
		const FTransform ToBody = GroomComponents[Slot]->GetComponentTransform() * BodyComponent->GetComponentTransform().Inverse();
		TArray<FVector3f> Points, Places;
		TArray<int32> StrandOf;
		int32 NumStrands = 0;
		for (int32 Group = 0; Group < Asset->Groups.Num(); ++Group)
		{
			const FMwhHairSimGroup& G = Asset->Groups[Group];
			TArray<FVector3f> Fed, Kinematic;
			if (G.CurveOffsets.Num() != G.NumCurves + 1 || !Sim->GetFedPoints(Group, Fed) || !Sim->GetKinematicPoints(Group, Kinematic) || Fed.Num() != Kinematic.Num()
				|| Fed.Num() != G.RestPositions.Num())
			{
				continue;
			}
			for (int32 Curve = 0; Curve < G.NumCurves; ++Curve, ++NumStrands)
			{
				for (int32 Point = G.CurveOffsets[Curve] + 1; Point < G.CurveOffsets[Curve + 1]; ++Point)
				{
					Points.Add(FVector3f(ToBody.TransformPosition(FVector(Fed[Point]))));
					Places.Add(FVector3f(ToBody.TransformPosition(FVector(Kinematic[Point]))));
					StrandOf.Add(NumStrands);
				}
			}
		}
		TArray<float> Signed, PlaceSigned, Gap, PlaceGap;
		TArray<FName> Bones, PlaceBones;
		TArray<float> Aside, UnderCollar;
		Secondary->ProbeSkin(Points, HairGapReach, Signed, Bones, &Aside);
		ProbeHairCollar(Points, UnderCollar);
		Secondary->ProbeSkin(Places, HairGapReach, PlaceSigned, PlaceBones);
		// (the neck lies under the hair of every groom: counted apart)
		auto IsTrunk = [](FName Bone)
		{
			const FString Name = Bone.ToString();
			return !Bone.IsNone() && !Name.StartsWith(TEXT("neck")) && !Name.StartsWith(TEXT("head"));
		};
		TSet<int32> DeepStrands, DeepTrunkStrands, UnderStrands, CollarStrands;
		int32 Inside = 0, Deep = 0, InCollar = 0;
		float Worst = 0.f, CollarWorst = 0.f;
		FName WorstBone;
		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			if (UnderCollar[Index] > 0.4f)
			{
				++InCollar;
				CollarStrands.Add(StrandOf[Index]);
				CollarWorst = FMath::Max(CollarWorst, UnderCollar[Index]);
			}
			if (Signed[Index] < -0.3f)
			{
				++Inside;
				if (Signed[Index] < -1.f)
				{
					if (Aside[Index] <= 1.5f)
					{
						UnderStrands.Add(StrandOf[Index]);
					}
					++Deep;
					DeepStrands.Add(StrandOf[Index]);
					if (IsTrunk(Bones[Index]))
					{
						DeepTrunkStrands.Add(StrandOf[Index]);
					}
				}
				if (Signed[Index] < Worst)
				{
					Worst = Signed[Index];
					WorstBone = Bones[Index];
				}
			}
			if (PlaceSigned[Index] > 0.f && PlaceSigned[Index] < HairGapReach && IsTrunk(PlaceBones[Index]))
			{
				PlaceGap.Add(PlaceSigned[Index]);
				Gap.Add(FMath::Min(Signed[Index], HairGapReach));
			}
		}
		const int32 NumLying = Gap.Num();
		const float PlaceP50 = HairWavePercentile(PlaceGap, 0.5f), GapP50 = HairWavePercentile(Gap, 0.5f), GapP90 = HairWavePercentile(Gap, 0.9f);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HAIR_GAP t=%.4f tag=%s item=%s points=%d strands=%d inside=%d deep=%d deep_strands=%d deep_trunk=%d worst_cm=%.2f worst_bone=%s ")
			TEXT("lying=%d place_p50=%.3f gap_p50=%.3f gap_p90=%.3f home=%d turn=%.1f under_strands=%d collar=%d/%d/%.2f"), Now, *Tag, *Asset->GetName(), Points.Num(), NumStrands, Inside, Deep, DeepStrands.Num(), DeepTrunkStrands.Num(),
			Worst, *WorstBone.ToString(), NumLying, PlaceP50, GapP50, GapP90, Sim->GetStats().Home, TurnAngle, UnderStrands.Num(), InCollar, CollarStrands.Num(), CollarWorst));
		// (with mwh.Debug.Hair 1: the solver's own nodes that are over 1 cm inside the skin, by the kind of the body each had as its nearest: how many, how deep that body
		// lets them be on the mean, how far they are from its surface, and how far from their groomed place. A node is kept out of that one body only)
		FMwhHairSimDebug Debug;
		if (!Sim->GetDebug(Debug))
		{
			continue;
		}
		TArray<FVector3f> NodeAt;
		TArray<FIntPoint> NodeOf;
		for (int32 Group = 0; Group < Debug.Groups.Num(); ++Group)
		{
			const FMwhHairSimDebug::FGroup& DebugGroup = Debug.Groups[Group];
			for (int32 Node = 0; Node < DebugGroup.Nodes.Num() && DebugGroup.StrandSize > 0; ++Node)
			{
				if (Node % DebugGroup.StrandSize > 1)
				{
					NodeAt.Add(FVector3f(ToBody.TransformPosition(FVector(DebugGroup.Nodes[Node]))));
					NodeOf.Add(FIntPoint(Group, Node));
				}
			}
		}
		TArray<float> NodeSigned;
		TArray<FName> NodeBones;
		Secondary->ProbeSkin(NodeAt, HairGapReach, NodeSigned, NodeBones);
		constexpr int32 NumKinds = 5;
		static const TCHAR* const KindNames[NumKinds] = { TEXT("asset"), TEXT("capsule"), TEXT("skin"), TEXT("face"), TEXT("none") };
		int32 KindCount[NumKinds] = {}, KindHit[NumKinds] = {}, DeepNodes = 0;
		double KindKeep[NumKinds] = {}, KindOff[NumKinds] = {};
		TMap<FName, int32> ByName;
		for (int32 Index = 0; Index < NodeAt.Num(); ++Index)
		{
			if (NodeSigned[Index] >= -1.f)
			{
				continue;
			}
			++DeepNodes;
			const FMwhHairSimDebug::FGroup& DebugGroup = Debug.Groups[NodeOf[Index].X];
			const int32 Node = NodeOf[Index].Y;
			const int32 BodyIndex = DebugGroup.Body.IsValidIndex(Node) ? DebugGroup.Body[Node] : INDEX_NONE;
			int32 Kind = NumKinds - 1;
			if (Debug.Bodies.IsValidIndex(BodyIndex))
			{
				const FMwhHairSimDebug::FBody& Near = Debug.Bodies[BodyIndex];
				Kind = Near.bSkin ? 2 : Near.bOwnRest ? 3 : Near.bHost ? 1 : 0;
				const FVector Local = FTransform(Near.Place).InverseTransformPosition(FVector(DebugGroup.Nodes[Node]));
				const double Half = Near.Type == 2 ? 0.5 * double(Near.Extent.Y) : 0.0;
				KindOff[Kind] += FVector(Local.X, Local.Y, Local.Z - FMath::Clamp(Local.Z, -Half, Half)).Size() - double(Near.Extent.X);
				ByName.FindOrAdd(Near.Name)++;
			}
			++KindCount[Kind];
			KindHit[Kind] += DebugGroup.Hit.IsValidIndex(Node) && DebugGroup.Hit[Node] != 0 ? 1 : 0;
			KindKeep[Kind] += DebugGroup.Keeps.IsValidIndex(Node) ? double(DebugGroup.Keeps[Node]) : 0.0;
		}
		FString Kinds, Names;
		for (int32 Kind = 0; Kind < NumKinds; ++Kind)
		{
			const double Per = 1.0 / double(FMath::Max(KindCount[Kind], 1));
			Kinds += FString::Printf(TEXT(" %s=%d/%d/%.2f/%.2f"), KindNames[Kind], KindCount[Kind], KindHit[Kind], KindKeep[Kind] * Per, KindOff[Kind] * Per);
		}
		ByName.ValueSort([](int32 A, int32 B) { return A > B; });
		int32 Listed = 0;
		for (const TPair<FName, int32>& Pair : ByName)
		{
			Names += FString::Printf(TEXT("%s%s:%d"), Listed > 0 ? TEXT(",") : TEXT(""), *Pair.Key.ToString(), Pair.Value);
			if (++Listed >= 6)
			{
				break;
			}
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HAIR_DEEP t=%.4f tag=%s item=%s nodes=%d deep=%d (count/pushed/keep_cm/off_cm)%s bodies=%s"), Now, *Tag, *Asset->GetName(), NodeAt.Num(), DeepNodes, *Kinds,
			Names.IsEmpty() ? TEXT("-") : *Names));
	}
}

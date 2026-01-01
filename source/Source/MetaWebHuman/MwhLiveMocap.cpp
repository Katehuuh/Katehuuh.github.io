#include "MwhLiveMocap.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkinnedAsset.h"
#include "HAL/IConsoleManager.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "ReferenceSkeleton.h"
#include "TwoBoneIK.h"

namespace
{
	TAutoConsoleVariable<float> CVarMocapMinCutoff(TEXT("mwh.Mocap.MinCutoff"), 1.5f,
		TEXT("Webcam body: the One Euro smoothing of the tracker's points, its cutoff at rest for the limbs (Hz; lower: steadier, slower). The trunk "
			"takes 0.6 of it, the hands and feet 1.3, and a point the tracker is unsure of down to 0.35 of that."));
	TAutoConsoleVariable<float> CVarMocapBeta(TEXT("mwh.Mocap.Beta"), 0.05f,
		TEXT("Webcam body: how much a point's speed raises its cutoff (Hz per cm/s; higher: less lag on fast moves, more jitter)."));
	TAutoConsoleVariable<float> CVarMocapHeadPitch(TEXT("mwh.Mocap.HeadPitch"), 12.f,
		TEXT("Webcam body: the head's look raised by this much (degrees): the nose lies below the ears' line when a person looks straight ahead."));
	TAutoConsoleVariable<int32> CVarMocapHeadFromFace(TEXT("mwh.Mocap.HeadFromFace"), 1,
		TEXT("Webcam body: 1: the head turns as the face's network sees it while it sees the face (the body tracker gives a third of a desk face's turns, ")
		TEXT("late and shaking); 0: from the body tracker's ears and nose, as before."));
	TAutoConsoleVariable<int32> CVarMocapFootLock(TEXT("mwh.Mocap.FootLock"), 1,
		TEXT("Webcam body: 1: a foot on the floor stays where it was put until it lifts or drifts 20 cm (the leg reaches it with two-bone IK)."));
	TAutoConsoleVariable<int32> CVarMocapJump(TEXT("mwh.Mocap.Jump"), 1,
		TEXT("Webcam body: 1: a jump read from the picture lifts the body (the feet rising over the floor line)."));
	TAutoConsoleVariable<int32> CVarMocapGate(TEXT("mwh.Mocap.Gate"), 1,
		TEXT("Webcam body: 1: a part (head, shoulders, hips, each arm, each leg) is tracked only while its points are seen inside the picture, else "
			"it rests; 0: every part follows the tracker whatever it sees (a test)."));
	TAutoConsoleVariable<int32> CVarMocapDepth(TEXT("mwh.Mocap.Depth"), 1,
		TEXT("Webcam body: 1: an arm's direction across the picture from the picture's points and its depth from the bone's length; 0: the tracker's "
			"own metric points (a test)."));
	TAutoConsoleVariable<float> CVarMocapBreath(TEXT("mwh.Mocap.Breath"), 1.f,
		TEXT("Webcam body: the breath added while tracking (chest and shoulders; 1: about 1.7 degrees of chest at the top of a breath, 0: none)."));
	TAutoConsoleVariable<float> CVarMocapFoundEase(TEXT("mwh.Mocap.FoundEase"), 0.3f,
		TEXT("Webcam body: a body found again, or a picture flipped by Mirror, goes on from the pose the body has and comes to the new one over this many "
			"seconds; 0: as before (Mirror, and a loss of over half a second, drop the arms to the sides first; a shorter loss jumps)."));
	TAutoConsoleVariable<int32> CVarTraceMocap(TEXT("mwh.Trace.Mocap"), 0,
		TEXT("1: a test line per body sample the webcam solves (UE_RUN MWH_MOCAP)."));
	TAutoConsoleVariable<int32> CVarTraceBones(TEXT("mwh.Trace.Bones"), 0,
		TEXT("1: a test line per frame with the body's limbs' directions in component space and the pelvis height (UE_RUN MWH_BONES), "
			"whatever drives them (a clip, the webcam): what the webcam body's accuracy test compares."));

	// MediaPipe's body points (each pair: the person's left, then the right), in a namespace of their own: the unity build compiles this
	// file together with others whose locals carry the same names
	namespace MpPose
	{
		constexpr int32 Nose = 0, Ear = 7, Shoulder = 11, Elbow = 13, Wrist = 15, Pinky = 17, Index = 19, Thumb = 21, Hip = 23, Knee = 25, Ankle = 27, Heel = 29,
			FootIndex = 31;
	}
	// each finger's four hand points (from the knuckle nearest the wrist to the tip): thumb, index, middle, ring, pinky
	constexpr int32 FingerPoints[5][4] = { { 1, 2, 3, 4 }, { 5, 6, 7, 8 }, { 9, 10, 11, 12 }, { 13, 14, 15, 16 }, { 17, 18, 19, 20 } };
	const TCHAR* const FingerNames[5] = { TEXT("thumb"), TEXT("index"), TEXT("middle"), TEXT("ring"), TEXT("pinky") };

	FQuat FrameXY(const FVector& X, const FVector& Y) { return FRotationMatrix::MakeFromXY(X, Y).ToQuat(); }
	FQuat FrameXZ(const FVector& X, const FVector& Z) { return FRotationMatrix::MakeFromXZ(X, Z).ToQuat(); }
	FQuat Between(const FVector& A, const FVector& B)
	{
		const FVector NA = A.GetSafeNormal(), NB = B.GetSafeNormal();
		return NA.IsNearlyZero() || NB.IsNearlyZero() ? FQuat::Identity : FQuat::FindBetweenNormals(NA, NB);
	}
	FVector Perp(const FVector& V, const FVector& Axis) { return (V - (V | Axis) * Axis).GetSafeNormal(); }
	/** The twist about Axis that turns From toward To (both seen across the axis), by Weight */
	FQuat TwistAbout(const FVector& Axis, const FVector& From, const FVector& To, float Weight)
	{
		const FVector A = Perp(From, Axis), B = Perp(To, Axis);
		if (A.IsNearlyZero() || B.IsNearlyZero() || Weight <= 0.f)
		{
			return FQuat::Identity;
		}
		return FQuat(Axis, FMath::Atan2((A ^ B) | Axis, A | B) * Weight);
	}
	/** Q, turned at most MaxDeg */
	FQuat Limit(const FQuat& Q, float MaxDeg)
	{
		FVector Axis;
		float Angle;
		Q.GetNormalized().ToAxisAndAngle(Axis, Angle);
		Angle = FMath::UnwindRadians(Angle);
		const float Max = FMath::DegreesToRadians(MaxDeg);
		return FMath::Abs(Angle) <= Max ? Q : FQuat(Axis, FMath::Sign(Angle) * Max);
	}
	FString Dir(const FVector& V)
	{
		const FVector N = V.GetSafeNormal();
		return FString::Printf(TEXT("%.3f,%.3f,%.3f"), N.X, N.Y, N.Z);
	}
	const FQuat MocapUnset(0.0, 0.0, 0.0, 0.0);
	bool IsMocapSet(const FQuat& Q) { return Q.SizeSquared() > 0.5; }

	/** The MetaHuman body's bones the solver drives, by name (made once: each sample only looks the names up in the skeleton) */
	struct FMocapBoneNames
	{
		FName Clavicle[2], Upper[2], Lower[2], Hand[2], Thigh[2], Calf[2], Foot[2], Ball[2];
		FName Finger[2][5][3];
		FName Pelvis, Neck1, Neck2, Head;
		FName Spine[5];

		FMocapBoneNames()
		{
			for (int32 A = 0; A < 2; ++A)
			{
				const TCHAR* X = A == 0 ? TEXT("_l") : TEXT("_r");
				Clavicle[A] = FName(*(FString(TEXT("clavicle")) + X));
				Upper[A] = FName(*(FString(TEXT("upperarm")) + X));
				Lower[A] = FName(*(FString(TEXT("lowerarm")) + X));
				Hand[A] = FName(*(FString(TEXT("hand")) + X));
				Thigh[A] = FName(*(FString(TEXT("thigh")) + X));
				Calf[A] = FName(*(FString(TEXT("calf")) + X));
				Foot[A] = FName(*(FString(TEXT("foot")) + X));
				Ball[A] = FName(*(FString(TEXT("ball")) + X));
				for (int32 F = 0; F < 5; ++F)
				{
					for (int32 K = 0; K < 3; ++K)
					{
						Finger[A][F][K] = FName(*FString::Printf(TEXT("%s_%02d%s"), FingerNames[F], K + 1, X));
					}
				}
			}
			Pelvis = FName(TEXT("pelvis"));
			Neck1 = FName(TEXT("neck_01"));
			Neck2 = FName(TEXT("neck_02"));
			Head = FName(TEXT("head"));
			for (int32 K = 0; K < 5; ++K)
			{
				Spine[K] = FName(*FString::Printf(TEXT("spine_%02d"), K + 1));
			}
		}
	};
	const FMocapBoneNames& MocapBoneNames()
	{
		static const FMocapBoneNames Names;
		return Names;
	}
}

void FMwhMocapSolver::Reset(bool bKeepPose)
{
	BodyFilters.Reset();
	HandFilters.Reset();
	HeadFilters[0] = HeadFilters[1] = FFilter();
	HeadSince = 1.f;
	LastCaptureMs = -1.0;
	FootHistory.Reset();
	AirSince = -1.0;
	AirCm = 0.f;
	// (the bone lengths, the picture's scale and the breath stay: the same person; after a gap in the samples the parts and their held turns stay
	// too: the body does not drop to its rest and come back)
	if (bKeepPose)
	{
		return;
	}
	for (FPartState& Part : Parts)
	{
		Part = FPartState();
	}
	HeldRel.Reset();
	LastTracked.Reset();
	LastRel.Reset();
	EaseFrom.Reset();
	EaseIn = 1.f;
	LastLift = 0.f;
	for (int32 Side = 0; Side < 2; ++Side)
	{
		bLocked[Side] = false;
		Release[Side] = 0.f;
		HandSeenMs[Side] = -1.0;
		for (int32 Finger = 0; Finger < 5; ++Finger)
		{
			for (int32 K = 0; K < 3; ++K)
			{
				FingerRel[Side][Finger][K] = FQuat::Identity;
			}
		}
	}
}

FVector FMwhMocapSolver::Smooth(FFilter& F, const FVector& Raw, double Dt, float CutoffScale) const
{
	// One Euro (Casiez et al.; the face's controls use Epic's same filter): a low pass whose cutoff rises with the point's speed
	if (!F.bSet || Dt <= 0.0)
	{
		F.Value = Raw;
		F.Speed = FVector::ZeroVector;
		F.bSet = true;
		F.Held = 0;
		return Raw;
	}
	const auto Alpha = [Dt](double Cutoff) { return 1.0 / (1.0 + 1.0 / (2.0 * PI * Cutoff * Dt)); };
	F.Speed = FMath::Lerp(F.Speed, (Raw - F.Value) / Dt, Alpha(1.0));
	F.Value = FMath::Lerp(F.Value, Raw, Alpha(CutoffScale * CVarMocapMinCutoff.GetValueOnGameThread() + CVarMocapBeta.GetValueOnGameThread() * F.Speed.Size()));
	return F.Value;
}

bool FMwhMocapSolver::Solve(const MwhWebcam::FBodySample& S, bool bMirror, const FReferenceSkeleton& Skeleton, const TArray<FTransform>& RefLocal, FResult& Out)
{
	using namespace MpPose;
	const double Start = FPlatformTime::Seconds();
	Out.Reset();
	const int32 NumBones = Skeleton.GetNum();
	if (!S.bFound || NumBones == 0 || RefLocal.Num() != NumBones)
	{
		return false;
	}
	const FMocapBoneNames& Names = MocapBoneNames();
	const auto Find = [&Skeleton](const FName& Name) { return Skeleton.FindBoneIndex(Name); };
	struct FSide
	{
		int32 Clavicle, Upper, Lower, Hand, Thigh, Calf, Foot, Ball;
		int32 Finger[5][3];
	};
	FSide Side[2];
	for (int32 A = 0; A < 2; ++A)
	{
		FSide& B = Side[A];
		B.Clavicle = Find(Names.Clavicle[A]);
		B.Upper = Find(Names.Upper[A]);
		B.Lower = Find(Names.Lower[A]);
		B.Hand = Find(Names.Hand[A]);
		B.Thigh = Find(Names.Thigh[A]);
		B.Calf = Find(Names.Calf[A]);
		B.Foot = Find(Names.Foot[A]);
		B.Ball = Find(Names.Ball[A]);
		for (int32 F = 0; F < 5; ++F)
		{
			for (int32 K = 0; K < 3; ++K)
			{
				B.Finger[F][K] = Find(Names.Finger[A][F][K]);
			}
		}
		if (B.Upper == INDEX_NONE || B.Lower == INDEX_NONE || B.Hand == INDEX_NONE || B.Thigh == INDEX_NONE || B.Calf == INDEX_NONE || B.Foot == INDEX_NONE
			|| B.Ball == INDEX_NONE || B.Finger[2][0] == INDEX_NONE || B.Finger[1][0] == INDEX_NONE || B.Finger[4][0] == INDEX_NONE)
		{
			return false;
		}
	}
	const int32 Pelvis = Find(Names.Pelvis), Neck1 = Find(Names.Neck1), Neck2 = Find(Names.Neck2), Head = Find(Names.Head);
	int32 Spine[5];
	for (int32 K = 0; K < 5; ++K)
	{
		Spine[K] = Find(Names.Spine[K]);
	}
	if (Pelvis == INDEX_NONE || Head == INDEX_NONE || Spine[4] == INDEX_NONE)
	{
		return false;
	}

	// ---- the reference pose in component space, and the character's own axes in it (up the spine, right across the shoulders, forward along the feet)
	RefCS.SetNum(NumBones);
	for (int32 B = 0; B < NumBones; ++B)
	{
		const int32 P = Skeleton.GetParentIndex(B);
		RefCS[B] = P == INDEX_NONE ? RefLocal[B] : RefLocal[B] * RefCS[P];
	}
	const auto At = [this](int32 B) { return RefCS[B].GetLocation(); };
	const auto RefDir = [&At](int32 From, int32 To) { return (At(To) - At(From)).GetSafeNormal(); };
	const FVector Up = (At(Head) - At(Pelvis)).GetSafeNormal();
	const FVector Right = Perp(At(Side[1].Upper) - At(Side[0].Upper), Up);
	const FVector Fwd = Perp(Perp((At(Side[0].Ball) - At(Side[0].Foot)) + (At(Side[1].Ball) - At(Side[1].Foot)), Up), Right);
	if (Up.IsNearlyZero() || Right.IsNearlyZero() || Fwd.IsNearlyZero())
	{
		return false;
	}

	// ---- the sample: its time step (a gap or a mirror flip starts again: the filters; the parts and the pose go on, the new pose comes in over the last)
	const double Dt = LastCaptureMs > 0.0 ? (S.CaptureMs - LastCaptureMs) / 1000.0 : 0.0;
	const float EaseTime = CVarMocapFoundEase.GetValueOnGameThread();
	const bool bFlipped = LastCaptureMs > 0.0 && bMirror != bLastMirror;
	Out.bJumped = LastCaptureMs <= 0.0 || Dt <= 0.0 || Dt > 0.35 || bFlipped;
	if (Out.bJumped)
	{
		const bool bKeepPose = LastCaptureMs > 0.0 && (!bFlipped || EaseTime > 0.f);
		Reset(bKeepPose);
		Out.bEased = bKeepPose && EaseTime > 0.f && LastRel.Num() == NumBones;
		if (Out.bEased)
		{
			EaseFrom = LastRel;
			EaseLift = LastLift;
			EaseIn = 0.f;
		}
	}
	LastCaptureMs = S.CaptureMs;
	bLastMirror = bMirror;
	const double StepDt = Out.bJumped ? 0.0 : Dt;
	if (HeldRel.Num() != NumBones)
	{
		HeldRel.Init(FQuat::Identity, NumBones);
		LastTracked.Init(MocapUnset, NumBones);
		LastRel.Init(MocapUnset, NumBones);
	}
	if (Out.bEased && bFlipped)
	{
		// (the picture flipped: the character's sides change places, each part and each held turn with its twin's, seen in a mirror between them; the feet
		// are put down anew)
		TArray<int32> Twin;
		Twin.SetNumUninitialized(NumBones);
		for (int32 B = 0; B < NumBones; ++B)
		{
			Twin[B] = B;
		}
		const auto Pair = [&Twin](int32 BoneL, int32 BoneR)
		{
			if (BoneL != INDEX_NONE && BoneR != INDEX_NONE)
			{
				Twin[BoneL] = BoneR;
				Twin[BoneR] = BoneL;
			}
		};
		Pair(Side[0].Clavicle, Side[1].Clavicle);
		Pair(Side[0].Upper, Side[1].Upper);
		Pair(Side[0].Lower, Side[1].Lower);
		Pair(Side[0].Hand, Side[1].Hand);
		Pair(Side[0].Thigh, Side[1].Thigh);
		Pair(Side[0].Calf, Side[1].Calf);
		Pair(Side[0].Foot, Side[1].Foot);
		Pair(Side[0].Ball, Side[1].Ball);
		const auto Reflect = [&Right](const FQuat& Q)
		{
			const FVector Axis(Q.X, Q.Y, Q.Z);
			const FVector Seen = Right * (2.0 * (Axis | Right)) - Axis;
			return FQuat(Seen.X, Seen.Y, Seen.Z, Q.W);
		};
		const TArray<FQuat> WasHeld = HeldRel, WasTracked = LastTracked;
		for (int32 B = 0; B < NumBones; ++B)
		{
			HeldRel[B] = Reflect(WasHeld[Twin[B]]);
			LastTracked[B] = Reflect(WasTracked[Twin[B]]);
		}
		for (int32 F = 0; F < 5; ++F)
		{
			for (int32 K = 0; K < 3; ++K)
			{
				const FQuat WasLeft = FingerRel[0][F][K];
				FingerRel[0][F][K] = Reflect(FingerRel[1][F][K]);
				FingerRel[1][F][K] = Reflect(WasLeft);
			}
		}
		Swap(Parts[PartArmL], Parts[PartArmR]);
		Swap(Parts[PartLegL], Parts[PartLegR]);
		Swap(HandSeenMs[0], HandSeenMs[1]);
		for (int32 A = 0; A < 2; ++A)
		{
			bLocked[A] = false;
			Release[A] = 0.f;
		}
	}
	// (the person faces the camera: the picture's right is their left, its down their down, away from the camera their back; a reflection turns the side)
	const double Across = bMirror ? 1.0 : -1.0;
	const auto Map = [&](float X, float Y, float Z) { return (Right * (Across * X) - Up * Y - Fwd * Z) * 100.0; };
	// the person's side that drives each of the character's sides (index 0: the character's left)
	const int32 PersonOf[2] = { bMirror ? 1 : 0, bMirror ? 0 : 1 };
	const int32 PL = PersonOf[0], PR = PersonOf[1];

	// ---- each point: how sure the tracker is that it sees it, and inside the picture (a point outside it is a guess, whatever its visibility)
	float Conf[33];
	FVector Raw[33];
	for (int32 I = 0; I < 33; ++I)
	{
		const FVector4f& Im = S.Image[I];
		const float Edge = FMath::Min(FMath::Min(Im.X, 1.f - Im.X), FMath::Min(Im.Y, 1.f - Im.Y));
		Conf[I] = FMath::SmoothStep(0.4f, 0.75f, S.World[I].W) * FMath::SmoothStep(0.f, 0.03f, Edge);
		Raw[I] = Map(S.World[I].X, S.World[I].Y, S.World[I].Z);
	}
	const auto Least = [&Conf](std::initializer_list<int32> Points)
	{
		float L = 1.f;
		for (const int32 I : Points)
		{
			L = FMath::Min(L, Conf[I]);
		}
		return L;
	};

	// ---- the arms' depth: across the picture from the picture's points (in cm by the picture's scale), the depth from the bone's length against
	// what the picture shows of it, its sign the tracker's (Docs/CYCLE4.md, Tracking: arms 20.7 -> 17.8 degrees off on the recorded clip)
	const auto Flat = [&Fwd](const FVector& V) { return V - (V | Fwd) * Fwd; };
	const auto ImageVec = [&](int32 From, int32 To)
	{
		return Right * (Across * double(S.Image[To].X - S.Image[From].X) * S.Aspect) - Up * double(S.Image[To].Y - S.Image[From].Y);
	};
	{
		// (the picture's scale: the tracker's metric points across the picture against the picture's own, over the shoulders and the trunk's sides)
		double Metric = 0.0, Picture = 0.0;
		const auto Add = [&](int32 A, int32 B)
		{
			if (FMath::Min(Conf[A], Conf[B]) > 0.6f)
			{
				Metric += Flat(Raw[B] - Raw[A]).Size();
				Picture += ImageVec(A, B).Size();
			}
		};
		Add(Shoulder, Shoulder + 1);
		Add(Hip, Shoulder);
		Add(Hip + 1, Shoulder + 1);
		if (Picture > 0.05)
		{
			const double K = Metric / Picture;
			CmPerImage = CmPerImage > 0.f ? float(CmPerImage + 0.05 * (K - CmPerImage)) : float(K);
		}
	}
	FVector Pt[33];
	FMemory::Memcpy(Pt, Raw, sizeof(Pt));
	for (int32 Person = 0; Person < 2; ++Person)
	{
		const int32 Chain[3] = { Shoulder + Person, Elbow + Person, Wrist + Person };
		// (each bone's length: about its 60th percentile over the session, followed a few millimetres a sample)
		for (int32 K = 0; K < 2; ++K)
		{
			if (FMath::Min(Conf[Chain[K]], Conf[Chain[K + 1]]) > 0.6f)
			{
				const float Len = float((Raw[Chain[K + 1]] - Raw[Chain[K]]).Size());
				float& L = BoneLen[Person][K];
				L = L <= 0.f ? Len : L + (Len > L ? 0.3f : -0.2f);
			}
		}
		if (CVarMocapDepth.GetValueOnGameThread() == 0 || CmPerImage <= 0.f)
		{
			continue;
		}
		FVector From = Pt[Chain[0]];
		for (int32 K = 0; K < 2; ++K)
		{
			const int32 A = Chain[K], B = Chain[K + 1];
			const double L = BoneLen[Person][K];
			if (L <= 0.0 || FMath::Min(Conf[A], Conf[B]) < 0.3f)
			{
				break;
			}
			const FVector Across2 = ImageVec(A, B) * CmPerImage;
			const double Size = Across2.Size();
			const double Depth = (Raw[B] - Raw[A]) | Fwd;
			const FVector V = Size < L ? Across2 + Fwd * (FMath::Sign(Depth) * FMath::Sqrt(L * L - Size * Size)) : Across2;
			const FVector To = From + V.GetSafeNormal() * L;
			if (B == Wrist + Person)
			{
				const FVector Shift = To - Pt[B];
				Pt[Pinky + Person] += Shift;
				Pt[Index + Person] += Shift;
				Pt[Thumb + Person] += Shift;
			}
			Pt[B] = To;
			From = To;
		}
	}

	// ---- a jump faster than 9 m/s is held (three samples at most), then the points are smoothed: a cutoff per joint, lower where the tracker is unsure
	BodyFilters.SetNum(33);
	HandFilters.SetNum(42);
	FVector P[33];
	for (int32 I = 0; I < 33; ++I)
	{
		FFilter& F = BodyFilters[I];
		FVector In = Pt[I];
		if (F.bSet && StepDt > 0.0 && (In - F.Value).Size() > 900.0 * StepDt + 6.0 && F.Held < 3)
		{
			++F.Held;
			In = F.Value;
			Conf[I] *= 0.5f;
		}
		else
		{
			F.Held = 0;
		}
		const bool bTrunk = I == Shoulder || I == Shoulder + 1 || I == Hip || I == Hip + 1;
		const bool bEnd = (I >= Wrist && I <= Thumb + 1) || I >= Ankle;
		P[I] = Smooth(F, In, StepDt, (bTrunk ? 0.6f : bEnd ? 1.3f : 1.f) * FMath::Lerp(0.35f, 1.f, Conf[I]));
	}
	const auto Mid = [&P](int32 A, int32 B) { return (P[A] + P[B]) * 0.5; };

	// ---- the parts: each on after 4 samples seen well, off after 3 seen badly; its weight follows in 0.3 s when on; off, the part holds its last
	// tracked pose for half a second (a hand that leaves the picture for a moment comes back where it was), then rests in 0.4 s
	float Score[PartNum];
	Score[PartHead] = FMath::Min(Conf[Nose], FMath::Max(Conf[Ear], Conf[Ear + 1]));
	const bool bFaceTurn = S.bHeadTurn && CVarMocapHeadFromFace.GetValueOnGameThread() != 0;
	if (bFaceTurn)
	{
		Score[PartHead] = 1.f;
	}
	Score[PartShoulders] = Least({ Shoulder, Shoulder + 1 });
	Score[PartHips] = Least({ Hip, Hip + 1 });
	for (int32 A = 0; A < 2; ++A)
	{
		const int32 Person = PersonOf[A];
		Score[PartArmL + A] = FMath::Min(Score[PartShoulders], Least({ Elbow + Person, Wrist + Person }));
		Score[PartLegL + A] = FMath::Min(Score[PartHips], Least({ Knee + Person, Ankle + Person }));
	}
	const bool bGate = CVarMocapGate.GetValueOnGameThread() != 0;
	for (int32 K = 0; K < PartNum; ++K)
	{
		FPartState& Part = Parts[K];
		const float Sc = bGate ? Score[K] : 1.f;
		Part.Good = Sc > 0.6f ? Part.Good + 1 : 0;
		Part.Bad = Sc < 0.35f ? Part.Bad + 1 : 0;
		Part.bOn = Part.bOn ? Part.Bad < 3 : Part.Good >= 4;
		Part.OffFor = Part.bOn ? 0.f : Part.OffFor + float(StepDt);
		Part.OnFor = Part.bOn ? Part.OnFor + float(StepDt) : 0.f;
		const float Step = float(StepDt) / (Part.bOn ? 0.3f : 0.4f);
		Part.Weight = Part.bOn ? FMath::Min(1.f, Part.Weight + Step) : Part.OffFor > 0.5f ? FMath::Max(0.f, Part.Weight - Step) : Part.Weight;
		Out.Weight[K] = Part.Weight;
		Out.Parts |= Part.bOn ? 1 << K : 0;
	}

	// the hands' points, smoothed (a hand is used only while its arm is tracked and its wrist is in the picture)
	FVector H[2][21];
	bool bHand[2] = { false, false };
	for (int32 A = 0; A < 2; ++A)
	{
		const int32 Person = PersonOf[A];
		bHand[A] = S.bHand[Person] && Parts[PartArmL + A].bOn && Conf[Wrist + Person] > 0.4f;
		if (bHand[A])
		{
			const double HandDt = HandSeenMs[A] > 0.0 && S.CaptureMs - HandSeenMs[A] < 350.0 ? StepDt : 0.0;
			for (int32 K = 0; K < 21; ++K)
			{
				const FVector3f& V = S.HandWorld[Person][K];
				H[A][K] = Smooth(HandFilters[A * 21 + K], Map(V.X, V.Y, V.Z), HandDt, 1.3f);
			}
			HandSeenMs[A] = S.CaptureMs;
		}
	}

	// ---- the turns: each driven bone's turn in component space from its reference (posed = Delta * reference); a bone not driven keeps its
	// place under its parent, so it has its nearest driven ancestor's turn
	Delta.Init(FQuat::Identity, NumBones);
	Driven.Init(false, NumBones);
	Order.Reset();
	const auto Inherit = [&](int32 B)
	{
		for (int32 Q = Skeleton.GetParentIndex(B); Q != INDEX_NONE; Q = Skeleton.GetParentIndex(Q))
		{
			if (Driven[Q])
			{
				return Delta[Q];
			}
		}
		return FQuat::Identity;
	};
	const auto Set = [&](int32 B, const FQuat& D)
	{
		if (B == INDEX_NONE)
		{
			return;
		}
		Delta[B] = D.GetNormalized();
		if (!Driven[B])
		{
			Driven[B] = true;
			Order.Add(B);
		}
	};
	// a bone's final turn: its parent's final turn, then between its rest and its tracked turn under the parent by how much of its part is tracked;
	// the tracked turn is kept while the part is on and held while it is off (the tracker's guesses are never followed)
	const auto Track = [&](int32 Store, const FQuat& DP, const FQuat& RestRel, const FQuat& TrackedRel, int32 Part)
	{
		const FPartState& State = Parts[Part];
		if (State.bOn)
		{
			// (a part that comes back into view goes from where it was held to where it is seen over about a fifth of a second, not at once)
			const float Follow = State.OnFor < 0.25f && StepDt > 0.0 ? FMath::Min(1.f, float(StepDt) / 0.08f) : 1.f;
			HeldRel[Store] = FQuat::Slerp(HeldRel[Store], TrackedRel.GetNormalized(), Follow).GetNormalized();
		}
		return (DP * FQuat::Slerp(RestRel, HeldRel[Store], State.Weight)).GetNormalized();
	};

	// trunk: the hips' line and the shoulders' line, with the trunk's up (upright while the hips are unseen); the spine shares the turn from the
	// pelvis to the chest. At rest the pelvis turns with the shoulders a little and the chest stands over it
	const float WHips = Parts[PartHips].Weight;
	const FVector TrunkUp = (Up * (1.f - WHips) + (Mid(Shoulder, Shoulder + 1) - Mid(Hip, Hip + 1)).GetSafeNormal() * WHips).GetSafeNormal();
	const FQuat RefTrunk = FrameXZ(Right, Up);
	const FQuat PelvisTracked = FrameXZ(P[Hip + PR] - P[Hip + PL], TrunkUp) * RefTrunk.Inverse();
	const FQuat ChestTracked = FrameXZ(P[Shoulder + PR] - P[Shoulder + PL], TrunkUp) * RefTrunk.Inverse();
	const FQuat PelvisRest = FQuat::Slerp(FQuat::Identity, Between(Right, Perp(P[Shoulder + PR] - P[Shoulder + PL], Up)), 0.6f * Parts[PartShoulders].Weight);
	const FQuat DPelvis = Track(Pelvis, FQuat::Identity, PelvisRest, PelvisTracked, PartHips);
	Set(Pelvis, DPelvis);
	const FQuat DChest = Track(Spine[4], DPelvis, FQuat::Identity, DPelvis.Inverse() * ChestTracked, PartShoulders);
	for (int32 K = 0; K < 5; ++K)
	{
		Set(Spine[K], FQuat::Slerp(DPelvis, DChest, float(K + 1) / 5.f));
	}
	// head: the ears' line and the look from between the ears to the nose (raised: the nose lies below the ears' line); at rest it looks ahead
	{
		const FVector Look = (P[Nose] - Mid(Ear, Ear + 1)).GetSafeNormal() + TrunkUp * FMath::Tan(FMath::DegreesToRadians(CVarMocapHeadPitch.GetValueOnGameThread()));
		FQuat Solved = FrameXY(P[Ear + PR] - P[Ear + PL], Look) * FrameXY(Right, Fwd).Inverse();
		if (bFaceTurn)
		{
			// (the character faces the picture: the picture's right is its left. The two directions as points 60 cm away for the One Euro: the
			// network's turns shake by a tenth to half a degree, so they are smoothed less than the body's points)
			const FVector Turn = FVector(S.HeadTurn) * (UE_DOUBLE_PI / 180.0);
			const FVector PictureRight = -Right;
			const FVector Ahead = Fwd * FMath::Cos(Turn.X) + PictureRight * FMath::Sin(Turn.X);
			const FVector EarsLevel = PictureRight * FMath::Cos(Turn.X) - Fwd * FMath::Sin(Turn.X);
			const FVector Gaze = Ahead * FMath::Cos(Turn.Y) - Up * FMath::Sin(Turn.Y);
			const FVector Crown = Up * FMath::Cos(Turn.Y) + Ahead * FMath::Sin(Turn.Y);
			const FVector Ears = EarsLevel * FMath::Cos(Turn.Z) - Crown * FMath::Sin(Turn.Z);
			const FVector SmoothGaze = Smooth(HeadFilters[0], Gaze * 60.0, StepDt, 2.5f);
			const FVector SmoothEars = Smooth(HeadFilters[1], Ears * 60.0, StepDt, 2.5f);
			Solved = FrameXY(-SmoothEars, SmoothGaze) * FrameXY(Right, Fwd).Inverse();
		}
		else
		{
			HeadFilters[0] = HeadFilters[1] = FFilter();
		}
		// (one tracker takes over from the other over about a fifth of a second)
		HeadSince = bFaceTurn == bHeadFromFace ? HeadSince + float(StepDt) : 0.f;
		bHeadFromFace = bFaceTurn;
		HeadSolved = FQuat::Slerp(HeadSolved, Solved, HeadSince < 0.3f && StepDt > 0.0 ? FMath::Min(1.f, float(StepDt) / 0.08f) : 1.f).GetNormalized();
		Solved = HeadSolved;
		const FQuat DHead = Track(Head, DChest, FQuat::Identity, Limit(DChest.Inverse() * Solved, 75.f), PartHead);
		Set(Neck1, FQuat::Slerp(DChest, DHead, 0.35f));
		Set(Neck2, FQuat::Slerp(DChest, DHead, 0.7f));
		Set(Head, DHead);
	}

	const float Out10 = FMath::DegreesToRadians(10.f);
	for (int32 A = 0; A < 2; ++A)
	{
		const FSide& B = Side[A];
		const int32 Person = PersonOf[A];
		const int32 ArmPart = PartArmL + A;
		const float WArm = Parts[ArmPart].Weight;
		// (the clavicles ride the chest; the breath lifts them below)
		Set(B.Clavicle, DChest);
		const FQuat D0 = Inherit(B.Upper);
		// arm at rest: the upper arm hanging 10 degrees out from the side, the forearm a little forward
		const FVector SideOut = A == 0 ? -Right : Right;
		const FVector Hang = -Up * FMath::Cos(Out10) + SideOut * FMath::Sin(Out10);
		const FVector RefUpper = RefDir(B.Upper, B.Lower), RefFore = RefDir(B.Lower, B.Hand);
		const FQuat URest = Between(D0.RotateVector(RefUpper), D0.RotateVector(Hang)) * D0;
		const FQuat LRest = Between(URest.RotateVector(RefFore), D0.RotateVector((Hang + Fwd * 0.36).GetSafeNormal())) * URest;
		// tracked: the upper arm swings from where it was the last sample (from its rest when the arm comes into view): never the long way round;
		// its twist turns the elbow's bend toward the forearm, 20 degrees a sample at most, and a straight arm's twist eases back to the reference's
		const FVector U = (P[Elbow + Person] - P[Shoulder + Person]).GetSafeNormal(), F = (P[Wrist + Person] - P[Elbow + Person]).GetSafeNormal();
		const FQuat Prev = IsMocapSet(LastTracked[B.Upper]) && WArm > 0.f ? LastTracked[B.Upper] : URest;
		FQuat DU = Between(Prev.RotateVector(RefUpper), U) * Prev;
		const float BendW = FMath::SmoothStep(0.42f, 0.7f, float((U ^ F).Size()));
		DU = Limit(TwistAbout(U, DU.RotateVector(Fwd), F, BendW), 20.f) * DU;
		const FVector RefNow = D0.RotateVector(RefUpper);
		if ((RefNow | U) > -0.5)
		{
			DU = FQuat::Slerp(DU, Between(RefNow, U) * D0, 0.1f * (1.f - BendW));
		}
		if (Parts[ArmPart].bOn)
		{
			LastTracked[B.Upper] = DU;
		}
		const FQuat DL = Between(DU.RotateVector(RefFore), F) * DU;
		const FQuat DUf = Track(B.Upper, D0, D0.Inverse() * URest, D0.Inverse() * DU, ArmPart);
		Set(B.Upper, DUf);
		const FQuat DLf = Track(B.Lower, DUf, URest.Inverse() * LRest, Limit(DU.Inverse() * DL, 135.f), ArmPart);
		Set(B.Lower, DLf);
		Out.Limbs |= Parts[ArmPart].bOn ? 1 << A : 0;
		// hand: the palm's frame (wrist to the middle knuckle, the pinky knuckle to the index's) from the hand tracker; while the tracker has lost
		// the hand for under half a second the palm holds (switching to the body's rougher hand points and back shook it); then from the body's
		// hand points; neither: the last one held. The palm's turn is low-passed (4 Hz): a frame from a small picture's points wobbles
		const double SinceHand = HandSeenMs[A] > 0.0 ? S.CaptureMs - HandSeenMs[A] : 1e9;
		FVector Along = FVector::ZeroVector, Across2 = FVector::ZeroVector;
		if (bHand[A])
		{
			Along = H[A][9] - H[A][0];
			Across2 = H[A][5] - H[A][17];
		}
		else if (SinceHand > 500.0 && Least({ Wrist + Person, Pinky + Person, Index + Person }) > 0.5f)
		{
			Along = (P[Pinky + Person] + P[Index + Person]) * 0.5 - P[Wrist + Person];
			Across2 = P[Index + Person] - P[Pinky + Person];
		}
		FQuat HandRel = HeldRel[B.Hand];
		if (!Along.IsNearlyZero() && !Across2.IsNearlyZero())
		{
			const FQuat Ref = FrameXY(RefDir(B.Hand, B.Finger[2][0]), At(B.Finger[1][0]) - At(B.Finger[4][0]));
			const FQuat Target = Limit(DL.Inverse() * (FrameXY(Along, Across2) * Ref.Inverse()), 80.f);
			const float Follow = StepDt > 0.0 && Parts[ArmPart].Weight > 0.f ? 1.f - FMath::Exp(-float(StepDt) * 2.f * PI * 4.f) : 1.f;
			HandRel = FQuat::Slerp(HeldRel[B.Hand], Target, Follow);
		}
		Set(B.Hand, Track(B.Hand, DLf, FQuat::Identity, HandRel, ArmPart));
		// fingers: each bone along its finger's points; a hand not seen keeps its fingers' last bend for half a second, then opens to the
		// reference pose over the next half (and with its arm at rest)
		const double Unseen = HandSeenMs[A] > 0.0 ? (S.CaptureMs - HandSeenMs[A]) / 1000.0 : 1e9;
		const float Keep = (bHand[A] ? 1.f : 1.f - FMath::Clamp(float(Unseen - 0.5) / 0.5f, 0.f, 1.f)) * WArm;
		Out.Fingers |= bHand[A] ? 1 << A : 0;
		for (int32 Finger = 0; Finger < 5; ++Finger)
		{
			for (int32 K = 0; K < 3; ++K)
			{
				const int32 Bone = B.Finger[Finger][K];
				if (Bone == INDEX_NONE)
				{
					continue;
				}
				const FQuat DP = Inherit(Bone);
				FQuat Rel = FingerRel[A][Finger][K];
				if (bHand[A])
				{
					// (the last bone has no child: it points as its parent does in its own frame)
					const int32 Next = K < 2 ? B.Finger[Finger][K + 1] : INDEX_NONE;
					const int32 Prev2 = K > 0 ? B.Finger[Finger][K - 1] : INDEX_NONE;
					const FVector RefAlong = Next != INDEX_NONE ? RefDir(Bone, Next)
						: Prev2 != INDEX_NONE ? RefCS[Bone].GetRotation().RotateVector(RefCS[Prev2].GetRotation().UnrotateVector(RefDir(Prev2, Bone))) : FVector::ZeroVector;
					const FVector Target = H[A][FingerPoints[Finger][K + 1]] - H[A][FingerPoints[Finger][K]];
					Rel = Limit(DP.Inverse() * (Between(DP.RotateVector(RefAlong), Target) * DP), 110.f);
					FingerRel[A][Finger][K] = Rel;
				}
				Set(Bone, DP * FQuat::Slerp(FQuat::Identity, Rel, Keep));
			}
		}

		// leg: the thigh along hip to knee (swung from where it was), twisted so the knee bends where the shin goes (a straight leg: its back away
		// from the toes); the shin along knee to ankle; the foot along heel to toes. At rest the leg stands straight down
		const int32 LegPart = PartLegL + A;
		const FVector TU = (P[Knee + Person] - P[Hip + Person]).GetSafeNormal(), TF = (P[Ankle + Person] - P[Knee + Person]).GetSafeNormal();
		const FVector Toe = P[FootIndex + Person] - P[Heel + Person];
		const float FootSeen = Least({ FootIndex + Person, Heel + Person });
		const FQuat T0 = IsMocapSet(LastTracked[B.Thigh]) && Parts[LegPart].Weight > 0.f ? LastTracked[B.Thigh] : FQuat::Identity;
		FQuat DT = Between(T0.RotateVector(RefDir(B.Thigh, B.Calf)), TU) * T0;
		const float Bent = FMath::SmoothStep(0.17f, 0.5f, float((TU ^ TF).Size()));
		const FVector Back = FootSeen > 0.f ? (Perp(-Toe, TU) * (1.f - Bent) + Perp(TF, TU) * Bent) : Perp(TF, TU);
		DT = Limit(TwistAbout(TU, DT.RotateVector(-Fwd), Back, FootSeen > 0.f ? 1.f : Bent), 20.f) * DT;
		if (Parts[LegPart].bOn)
		{
			LastTracked[B.Thigh] = DT;
		}
		const FQuat DC = Between(DT.RotateVector(RefDir(B.Calf, B.Foot)), TF) * DT;
		FQuat DF = DC;
		if (FootSeen > 0.f)
		{
			const FVector RefSole = Perp(At(B.Ball) - At(B.Foot), Up);
			DF = FQuat::Slerp(DC, DC * Limit(DC.Inverse() * (Between(DC.RotateVector(RefSole), Toe) * DC), 50.f), FootSeen);
		}
		const FQuat DTf = Track(B.Thigh, DPelvis, DPelvis.Inverse(), DPelvis.Inverse() * DT, LegPart);
		Set(B.Thigh, DTf);
		const FQuat DCf = Track(B.Calf, DTf, FQuat::Identity, Limit(DT.Inverse() * DC, 150.f), LegPart);
		Set(B.Calf, DCf);
		Set(B.Foot, Track(B.Foot, DCf, FQuat::Identity, DC.Inverse() * DF, LegPart));
		Out.Limbs |= Parts[LegPart].bOn ? 4 << A : 0;
	}

	// ---- the legs' places (component space, before any lift) by the turns
	const auto PosedRot = [&](int32 B) { return (Driven[B] ? Delta[B] : Inherit(B)) * RefCS[B].GetRotation(); };
	const auto PosedAt = [&](int32 B)
	{
		TArray<int32, TInlineAllocator<16>> Chain;
		for (int32 X = B; X != INDEX_NONE && X != Pelvis; X = Skeleton.GetParentIndex(X))
		{
			Chain.Add(X);
		}
		FVector Here = At(Pelvis);
		int32 Q = Pelvis;
		for (int32 I = Chain.Num() - 1; I >= 0; --I)
		{
			Here += PosedRot(Q).RotateVector(RefLocal[Chain[I]].GetTranslation());
			Q = Chain[I];
		}
		return Here;
	};
	// ---- the floor: the lowest foot (its ankle or its ball, against their height in the reference pose) stands on it; a jump lifts the body
	float Contact[2];
	for (int32 A = 0; A < 2; ++A)
	{
		Contact[A] = float(FMath::Min((PosedAt(Side[A].Foot) - At(Side[A].Foot)) | Up, (PosedAt(Side[A].Ball) - At(Side[A].Ball)) | Up));
	}
	const float Ground = FMath::Min(Contact[0], Contact[1]);
	float FootY = -1.f;
	for (int32 I = Ankle; I <= FootIndex + 1; ++I)
	{
		FootY = Conf[I] > 0.3f ? FMath::Max(FootY, S.Image[I].Y) : FootY;
	}
	if (CVarMocapJump.GetValueOnGameThread() != 0 && FootY > 0.f && (Out.Limbs & 12) == 12)
	{
		// (the feet's lowest point in the picture, against the lowest it was over the last two seconds: the floor line; in metres by the trunk's
		// length in the picture, its width taken in the height's units, against its length in metres)
		const FVector2f ImgSh((S.Image[Shoulder].X + S.Image[Shoulder + 1].X) * 0.5f * S.Aspect, (S.Image[Shoulder].Y + S.Image[Shoulder + 1].Y) * 0.5f);
		const FVector2f ImgHip((S.Image[Hip].X + S.Image[Hip + 1].X) * 0.5f * S.Aspect, (S.Image[Hip].Y + S.Image[Hip + 1].Y) * 0.5f);
		const FVector3f WSh = (FVector3f(S.World[Shoulder]) + FVector3f(S.World[Shoulder + 1])) * 0.5f, WHip = (FVector3f(S.World[Hip]) + FVector3f(S.World[Hip + 1])) * 0.5f;
		const float TrunkImage = (ImgSh - ImgHip).Size();
		FootHistory.Add({ S.CaptureMs, FVector2f(FootY, TrunkImage) });
		FootHistory.RemoveAll([&S](const TPair<double, FVector2f>& E) { return S.CaptureMs - E.Key > 2000.0; });
		// (only samples at the same distance from the camera: a person who steps closer or away has another floor line in the picture)
		float Floor = FootY;
		for (const TPair<double, FVector2f>& E : FootHistory)
		{
			Floor = FMath::Abs(E.Value.Y - TrunkImage) < 0.08f * TrunkImage ? FMath::Max(Floor, E.Value.X) : Floor;
		}
		float Air = TrunkImage > 0.02f ? FMath::Max(0.f, (Floor - FootY) * (WSh - WHip).Size() / TrunkImage - 0.04f) * 100.f : 0.f;
		if (StepDt > 0.0 && (Air - AirCm) / StepDt > 450.0)
		{
			// (no take-off is faster than about 4 m/s: a body that rose faster is a cut in the picture, another person, a camera that moved)
			FootHistory.Reset();
			FootHistory.Add({ S.CaptureMs, FVector2f(FootY, TrunkImage) });
			Air = 0.f;
		}
		if (Air > 0.f)
		{
			// (a jump is over within the second: a body off the floor for longer is a floor line that moved, a camera turned, the person walked)
			AirSince = AirSince < 0.0 ? S.CaptureMs : AirSince;
			if (S.CaptureMs - AirSince > 800.0)
			{
				FootHistory.Reset();
				FootHistory.Add({ S.CaptureMs, FVector2f(FootY, TrunkImage) });
				Air = 0.f;
				AirSince = -1.0;
			}
		}
		else
		{
			AirSince = -1.0;
		}
		AirCm = FMath::Min(Air, 60.f);
	}
	else
	{
		AirCm = 0.f;
	}
	Out.AirCm = AirCm;
	Out.LiftCm = -Ground + AirCm;
	const FVector Lift = Up * Out.LiftCm;

	// ---- a foot on the floor stays where it was put, on the floor: the leg reaches it with the engine's two-bone IK. Planted when it is within
	// 3 cm of the floor and slower than 40 cm/s; let go when it is 6 cm up or faster than 80 cm/s (between the two: as it was)
	const bool bLockAllowed = CVarMocapFootLock.GetValueOnGameThread() != 0 && AirCm < 1.f;
	const auto FlatUp = [&Up](const FVector& V) { return V - (V | Up) * Up; };
	for (int32 A = 0; A < 2; ++A)
	{
		const FSide& B = Side[A];
		const FVector AnkleAt = PosedAt(B.Foot) + Lift;
		const float Speed = StepDt > 0.0 ? float(FlatUp(AnkleAt - LastAnkle[A]).Size() / StepDt) : 0.f;
		LastAnkle[A] = AnkleAt;
		const float Height = Contact[A] - Ground;
		const bool bLeg = bLockAllowed && (Out.Limbs & (4 << A)) != 0;
		const bool bPlant = bLeg && Height < 3.f && Speed < 40.f;
		const bool bLetGo = !bLeg || Height > 6.f || Speed > 80.f;
		if (bPlant || (bLocked[A] && !bLetGo))
		{
			if (!bLocked[A] || FlatUp(AnkleAt - LockAt[A]).Size() > 20.0)
			{
				LockAt[A] = AnkleAt;
				bLocked[A] = true;
				Release[A] = 0.f;
			}
		}
		else if (bLocked[A])
		{
			bLocked[A] = false;
			Release[A] = 1.f;
			ReleaseAt[A] = LockAt[A];
		}
		float Hold = 0.f;
		FVector Goal = AnkleAt;
		if (bLocked[A])
		{
			Hold = 1.f;
			Goal = LockAt[A];
		}
		else if (Release[A] > 0.f)
		{
			Hold = Release[A];
			Goal = ReleaseAt[A];
			Release[A] = FMath::Max(0.f, Release[A] - float(StepDt / 0.15));
		}
		if (Hold <= 0.f)
		{
			continue;
		}
		// (a held foot stands on the floor: its height less how far it stood above it)
		const float Down = bLocked[A] ? FMath::Max(0.f, Height) : 0.f;
		const FVector Target = FlatUp(FMath::Lerp(AnkleAt, Goal, double(Hold))) + ((AnkleAt | Up) - Down) * Up;
		const FVector HipAt = PosedAt(B.Thigh) + Lift, KneeAt = PosedAt(B.Calf) + Lift;
		const FVector Bend = KneeAt - (HipAt + AnkleAt) * 0.5;
		const FVector Pole = KneeAt + (Bend.SizeSquared() > 1.0 ? Bend.GetSafeNormal() : Delta[B.Thigh].RotateVector(Fwd)) * 30.0;
		FVector NewKnee, NewAnkle;
		AnimationCore::SolveTwoBoneIK(HipAt, KneeAt, AnkleAt, Pole, Target, NewKnee, NewAnkle, /*bAllowStretching*/ false, 1.0, 1.0);
		const FQuat Q1 = Between(KneeAt - HipAt, NewKnee - HipAt);
		const FQuat Q2 = Between(Q1.RotateVector(AnkleAt - KneeAt), NewAnkle - NewKnee);
		// (the foot keeps its own turn in component space: only the thigh and the shin change)
		const FQuat FootTurn = Delta[B.Foot];
		Delta[B.Thigh] = (Q1 * Delta[B.Thigh]).GetNormalized();
		Delta[B.Calf] = (Q2 * Q1 * Delta[B.Calf]).GetNormalized();
		Delta[B.Foot] = FootTurn;
		Out.Locked |= bLocked[A] ? 1 << A : 0;
	}

	// ---- the breath: in over 40 % of the cycle, out over the next 45 %, a pause; the chest rises (the spine's top bones turn back a little, the neck
	// keeps the head's look) and the shoulders lift. Each a turn in component space at its bone, about the posed chest's axes
	const float BreathAmp = CVarMocapBreath.GetValueOnGameThread();
	if (StepDt > 0.0)
	{
		BreathPhase += StepDt / BreathPeriod;
		if (BreathPhase >= 1.0)
		{
			BreathPhase -= 1.0;
			BreathPeriod = FMath::FRandRange(3.6, 4.8);
		}
	}
	const double Ph = BreathPhase;
	const float Breath = BreathAmp * float(Ph < 0.4 ? 0.5 - 0.5 * FMath::Cos(PI * Ph / 0.4) : Ph < 0.85 ? 0.5 + 0.5 * FMath::Cos(PI * (Ph - 0.4) / 0.45) : 0.0);
	// (bone, turn): a few bones, each named once
	TArray<TPair<int32, FQuat>, TInlineAllocator<8>> BreathTurn;
	if (Breath > 0.f)
	{
		const FVector ChestUp = DChest.RotateVector(Up), ChestFwd = DChest.RotateVector(Fwd);
		const auto Extend = [&](float Deg)
		{
			const float R = FMath::DegreesToRadians(Deg * Breath);
			return Between(ChestUp, ChestUp * FMath::Cos(R) - ChestFwd * FMath::Sin(R));
		};
		BreathTurn.Emplace(Spine[2], Extend(0.4f));
		BreathTurn.Emplace(Spine[3], Extend(0.7f));
		BreathTurn.Emplace(Spine[4], Extend(0.6f));
		BreathTurn.Emplace(Spine[0], Extend(-0.3f));
		if (Neck1 != INDEX_NONE)
		{
			BreathTurn.Emplace(Neck1, Extend(-1.4f));
		}
		for (int32 A = 0; A < 2; ++A)
		{
			if (Side[A].Clavicle != INDEX_NONE)
			{
				const FVector Out2 = (PosedAt(Side[A].Upper) - PosedAt(Side[A].Clavicle)).GetSafeNormal();
				BreathTurn.Emplace(Side[A].Clavicle, Between(Out2, Out2 + ChestUp * FMath::Tan(FMath::DegreesToRadians(1.5f * Breath))));
			}
		}
	}

	// ---- the local transforms the body plays; no bone turns faster than 900 degrees a second under its parent (a sample that would spin it is
	// played part way)
	const float MaxStep = FMath::DegreesToRadians(900.f) * float(StepDt);
	// (after a gap or a flip the pose comes in over the last one played, from that pose itself on: Out.bEased)
	float EaseAlpha = 1.f;
	if (EaseIn < 1.f && EaseTime > 0.f && EaseFrom.Num() == NumBones)
	{
		EaseIn = FMath::Min(1.f, EaseIn + float(StepDt) / EaseTime);
		EaseAlpha = FMath::SmoothStep(0.f, 1.f, EaseIn);
	}
	LastLift = FMath::Lerp(EaseLift, Out.LiftCm, EaseAlpha);
	Out.Bones.Reserve(Order.Num());
	Out.Local.Reserve(Order.Num());
	for (const int32 B : Order)
	{
		const int32 Parent = Skeleton.GetParentIndex(B);
		const FQuat ParentRot = Parent == INDEX_NONE ? FQuat::Identity : PosedRot(Parent);
		FQuat Rel = (ParentRot.Inverse() * PosedRot(B)).GetNormalized();
		if (EaseAlpha < 1.f && IsMocapSet(EaseFrom[B]))
		{
			Rel = FQuat::Slerp(EaseFrom[B], Rel, EaseAlpha).GetNormalized();
		}
		if (StepDt > 0.0 && IsMocapSet(LastRel[B]))
		{
			const float Angle = float(LastRel[B].AngularDistance(Rel));
			Rel = Angle > MaxStep ? FQuat::Slerp(LastRel[B], Rel, MaxStep / Angle).GetNormalized() : Rel;
		}
		LastRel[B] = Rel;
		if (const TPair<int32, FQuat>* Turn = BreathTurn.FindByPredicate([B](const TPair<int32, FQuat>& T) { return T.Key == B; }))
		{
			Rel = (Rel * (PosedRot(B).Inverse() * Turn->Value * PosedRot(B))).GetNormalized();
		}
		FTransform Local = RefLocal[B];
		Local.SetRotation(Rel);
		if (B == Pelvis)
		{
			Local.SetTranslation(RefLocal[B].GetTranslation() + ParentRot.UnrotateVector(Up * LastLift));
		}
		Out.Bones.Add(Skeleton.GetBoneName(B));
		Out.Local.Add(Local);
	}
	Out.Ms = float((FPlatformTime::Seconds() - Start) * 1000.0);
	return true;
}

bool AMwhLiveFace::TickMocap()
{
	const float GameDt = GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f;
	const MwhWebcam::FBodyStatus Tracker = MwhWebcam::GetBodyStatus();
	const bool bTracking = Tracker.State == MwhWebcam::EBodyState::Live && BodyComponent && BodyComponent->GetSkinnedAsset() && !BodyRefPose.IsEmpty();
	if (!bTracking)
	{
		if (bMocapDriving)
		{
			// (the body goes back to its clip over half a second, the clip under the last tracked pose: no jump for the tissue and the cloth)
			// (the solver keeps the pose while it goes: a body found again meanwhile goes on from it)
			bMocapDriving = false;
			if (Mocap && CVarMocapFoundEase.GetValueOnGameThread() <= 0.f)
			{
				Mocap->Reset();
			}
			MwhWebcam::SetBodyParts(0);
			MwhPage::Line(TEXT("UE_RUN MWH_MOCAP_FADE"));
		}
		if (LiveWeight > 0.f)
		{
			LiveWeight = FMath::Max(0.f, LiveWeight - GameDt / 0.5f);
			if (LiveWeight <= 0.f)
			{
				if (Mocap)
				{
					Mocap->Reset();
				}
				PushLiveBodyPose({}, {}, 0.0, false);
				MwhPage::Line(TEXT("UE_RUN MWH_MOCAP_END"));
			}
		}
		return false;
	}
	MwhWebcam::FBodySample Sample;
	if (MwhWebcam::TakeBodySample(Sample) && Sample.bFound)
	{
		if (!Mocap)
		{
			Mocap = MakeShared<FMwhMocapSolver>();
		}
		FMwhMocapSolver::FResult& R = Mocap->Result;
		if (Mocap->Solve(Sample, MwhWebcam::GetMirror(), BodyComponent->GetSkinnedAsset()->GetRefSkeleton(), BodyRefPose, R))
		{
			const double SampleTime = Sample.CaptureMs / 1000.0;
			if (R.bEased && !LiveSamples.IsEmpty() && LiveInterval > 0.0 && LiveSamples.Last().Time < SampleTime - 2.0 * LiveInterval)
			{
				// (the last pose was held through the gap, and this one starts on it: it is moved up to one sample before, so that the gap is not taken for the
				// tracker's pace)
				LiveSamples.RemoveAt(0, LiveSamples.Num() - 1);
				LiveSamples.Last().Time = SampleTime - LiveInterval;
			}
			// (a start comes in from the clip over 0.35 s; a jump while driving that is not eased is shown at once and the tissue takes it at rest)
			PushLiveBodyPose(R.Bones, R.Local, SampleTime, R.bJumped && !R.bEased && bMocapDriving);
			if (!bMocapDriving)
			{
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_MOCAP_START bones=%d"), R.Bones.Num()));
			}
			bMocapDriving = true;
			MwhWebcam::SetBodyParts(R.Parts);
			if (CVarTraceMocap.GetValueOnGameThread() != 0)
			{
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_MOCAP n=%d cap=%.1f jumped=%d eased=%d air=%.1f lift=%.1f locked=%d limbs=%d fingers=%d parts=%d ")
					TEXT("w=%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f solve_ms=%.3f"), Sample.Frame, Sample.CaptureMs, R.bJumped ? 1 : 0, R.bEased ? 1 : 0, R.AirCm, R.LiftCm, R.Locked, R.Limbs,
					R.Fingers, R.Parts, R.Weight[0], R.Weight[1], R.Weight[2], R.Weight[3], R.Weight[4], R.Weight[5], R.Weight[6], R.Ms));
			}
		}
	}
	if (bMocapDriving)
	{
		LiveWeight = FMath::Min(1.f, LiveWeight + GameDt / 0.35f);
	}
	return bMocapDriving && LiveWeight >= 1.f;
}
void AMwhLiveFace::TraceBones() const
{
	if (CVarTraceBones.GetValueOnGameThread() == 0 || !BodyComponent || !BodyComponent->GetSkinnedAsset())
	{
		return;
	}
	// the limbs' directions in component space (each bone to its child) and the pelvis height: the same line whatever drives the body
	const TArray<FTransform>& Pose = BodyComponent->GetComponentSpaceTransforms();
	const auto Bone = [this, &Pose](const TCHAR* Name) { const int32 I = BodyComponent->GetBoneIndex(FName(Name)); return Pose.IsValidIndex(I) ? Pose[I].GetLocation() : FVector::ZeroVector; };
	static const TCHAR* const Pairs[][2] = { { TEXT("upperarm_l"), TEXT("lowerarm_l") }, { TEXT("lowerarm_l"), TEXT("hand_l") }, { TEXT("upperarm_r"), TEXT("lowerarm_r") },
		{ TEXT("lowerarm_r"), TEXT("hand_r") }, { TEXT("thigh_l"), TEXT("calf_l") }, { TEXT("calf_l"), TEXT("foot_l") }, { TEXT("thigh_r"), TEXT("calf_r") },
		{ TEXT("calf_r"), TEXT("foot_r") }, { TEXT("pelvis"), TEXT("neck_01") }, { TEXT("hand_l"), TEXT("middle_01_l") }, { TEXT("hand_r"), TEXT("middle_01_r") } };
	FString Line = FString::Printf(TEXT("UE_RUN MWH_BONES t=%.4f anim=%.4f mocap=%d pelvis_z=%.2f foot_z=%.2f,%.2f"), GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0, AnimTime,
		bMocapDriving ? 1 : 0, Bone(TEXT("pelvis")).Z, Bone(TEXT("foot_l")).Z, Bone(TEXT("foot_r")).Z);
	for (const auto& Pair : Pairs)
	{
		Line += FString::Printf(TEXT(" %s=%s"), Pair[0], *Dir(Bone(Pair[1]) - Bone(Pair[0])));
	}
	MwhPage::Line(Line);
}

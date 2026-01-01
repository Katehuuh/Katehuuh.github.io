#include "MwhAnimInstance.h"

#include "Animation/AnimCurveUtils.h"
#include "Animation/AnimSequence.h"
#include "BonePose.h"
#include "Components/SkeletalMeshComponent.h"
#include "HAL/IConsoleManager.h"
#include "MwhAnimTypes.h"
#include "MwhPage.h"
#include "TwoBoneIK.h"

namespace
{
	TAutoConsoleVariable<int32> CVarTraceLimb(TEXT("mwh.Trace.Limb"), 0,
		TEXT("A test line (UE_RUN MWH_LIMB_TRACE) for every frame of the body: the clip's time, the frame's, and per arm (left/right) how deep it lay in the trunk as animated, as the fix found it and as shown, and how far the wrist was moved (cm)."));
	TAutoConsoleVariable<int32> CVarTraceSoles(TEXT("mwh.Trace.Soles"), 0,
		TEXT("A test line (UE_RUN MWH_SOLES) for every frame of the body: the clip's time, per foot (left/right) how far its lowest point is under the floor in the clip and as shown (cm), how far the "
			"toes were bent up (degrees), and how far the body was raised (cm; mwh.Anim.Soles)."));
}

void UMwhAnimInstance::SetLeader(USkeletalMeshComponent* InLeader, const TArray<int32>& InBoneToLeaderBone)
{
	Leader = InLeader;
	BoneToLeaderBone = InBoneToLeaderBone;
	++RigSerial;
}

void UMwhAnimInstance::RefreshRig()
{
	// the RigLogic node takes the mesh's (new) DNA when it caches its bones
	RecalcRequiredBones();
	++RigSerial;
}

FAnimInstanceProxy* UMwhAnimInstance::CreateAnimInstanceProxy()
{
	return new FMwhAnimInstanceProxy(this);
}

void UMwhAnimInstance::DestroyAnimInstanceProxy(FAnimInstanceProxy* InProxy)
{
	delete static_cast<FMwhAnimInstanceProxy*>(InProxy);
}

// ---------------------------------------------------------------------------------------------------------------------

FMwhAnimInstanceProxy::FMwhAnimInstanceProxy(UAnimInstance* InInstance)
	: FAnimInstanceProxy(InInstance)
{
	Root.Proxy = this;
	Source.Proxy = this;
	RigLogic.AnimSequence.SetLinkNode(&Source);
}

void FMwhAnimInstanceProxy::GetCustomNodes(TArray<FAnimNode_Base*>& OutNodes)
{
	OutNodes.Add(&Root);
	OutNodes.Add(&RigLogic);
	OutNodes.Add(&Source);
}

void FMwhAnimInstanceProxy::PreUpdate(UAnimInstance* InInstance, float DeltaSeconds)
{
	FAnimInstanceProxy::PreUpdate(InInstance, DeltaSeconds);
	UMwhAnimInstance* Instance = CastChecked<UMwhAnimInstance>(InInstance);
	Playback = Instance->Playback;
	LimbFixStats = &Instance->LimbFixStats;
	if (CVarTraceLimb.GetValueOnGameThread() > 0 && LimbFixStats->Unread.exchange(0) != 0)
	{
		// (the frame evaluated last)
		const FMwhLimbFixStats& S = *LimbFixStats;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_LIMB_TRACE ct=%.4f dt=%.4f deepest=%.3f/%.3f found=%.3f/%.3f shown=%.3f/%.3f wrist=%.3f/%.3f"), S.ClipTime.load(), S.FrameTime.load(),
			S.Deepest[0].load(), S.Deepest[1].load(), S.Residual[0].load(), S.Residual[1].load(), S.Shown[0].load(), S.Shown[1].load(), S.WristMove[0].load(), S.WristMove[1].load()));
	}
	if (Playback.Soles && CVarTraceSoles.GetValueOnGameThread() > 0)
	{
		// (the frame evaluated last)
		const FMwhLimbFixStats& S = *LimbFixStats;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SOLES t=%.3f clip=%.2f/%.2f shown=%.2f/%.2f toes=%.1f/%.1f body=%.2f us=%.1f"), Playback.Time, S.SoleClip[0].load(), S.SoleClip[1].load(),
			S.SoleShown[0].load(), S.SoleShown[1].load(), S.ToeBend[0].load(), S.ToeBend[1].load(), S.BodyRaise.load(), S.SolesUs.load()));
	}
	if (Instance->RigSerial != RigSerial)
	{
		BoneToLeaderBone = Instance->BoneToLeaderBone;
		ControlCurves = Instance->ControlCurves;
		RigSerial = Instance->RigSerial;
	}
	// the leader has finished its pose this frame (the follower's tick waits for the leader's, which waits for its evaluation)
	USkeletalMeshComponent* Leader = Instance->Leader.Get();
	if (Leader && !BoneToLeaderBone.IsEmpty())
	{
		LeaderPose = Leader->GetBoneSpaceTransforms();
	}
	else
	{
		LeaderPose.Reset();
	}
}

void FMwhAnimInstanceProxy::EvaluateSource(FPoseContext& Output)
{
	Output.ResetToRefPose();
	if (bSourceFixed)
	{
		// (RigLogic's second evaluation: the pose the limb fix changed)
		Output.Pose.CopyBonesFrom(FixedPose);
		Output.Curve.CopyFrom(FixedCurve);
		return;
	}
	const FBoneContainer& Bones = Output.Pose.GetBoneContainer();

	// body: the clip at the preview's time
	if (const UAnimSequence* Sequence = Playback.Sequence)
	{
		double Time = Playback.Time;
		const double Length = Sequence->GetPlayLength();
		if (Length > 0.0)
		{
			Time = FMath::Fmod(Time, Length);
			Time = Time < 0.0 ? Time + Length : Time;
		}
		Time = FMath::Clamp(Time, 0.0, Length);
		FAnimationPoseData Data(Output);
		Sequence->GetAnimationPose(Data, FAnimExtractContext(Time, /*bExtractRootMotion*/ false, FDeltaTimeRecord(), /*bLooping*/ true));
	}
	// body: a live driver's pose on the bones it drives, between its last two samples
	if (const FMwhLivePose* Live = Playback.LivePose.Get())
	{
		for (int32 Entry = 0; Entry < Live->Bones.Num(); ++Entry)
		{
			const int32 Index = Bones.GetPoseBoneIndexForBoneName(Live->Bones[Entry]);
			if (Index != INDEX_NONE)
			{
				FTransform Local;
				Local.Blend(Live->From[Entry], Live->To[Entry], Playback.LivePoseAlpha);
				FTransform& Pose = Output.Pose[Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Index))];
				if (Playback.LivePoseWeight >= 1.f)
				{
					Pose = Local;
				}
				else
				{
					// (over the clip's pose by the weight)
					Pose.BlendWith(Local, FMath::Max(0.f, Playback.LivePoseWeight));
				}
			}
		}
	}
	// body: its feet out of the floor (the clips were made for other feet: toes and ball went under at the push-off of a step)
	if (Playback.Soles && (Playback.Sequence || Playback.LivePose))
	{
		const double SolesStart = FPlatformTime::Seconds();
		StandOnFloor(Output, *Playback.Soles);
		if (LimbFixStats)
		{
			LimbFixStats->SolesUs = float((FPlatformTime::Seconds() - SolesStart) * 1.0e6);
		}
	}
	// body, a test: the whole body lifted (a hop; the clip's own vertical motion is untouched)
	if (Playback.Lift != 0.f)
	{
		const int32 Index = Bones.GetPoseBoneIndexForBoneName(FName(Playback.LiftBone == 0 ? TEXT("root") : TEXT("pelvis")));
		if (Index != INDEX_NONE)
		{
			Output.Pose[Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Index))].AddToTranslation(FVector(0.0, 0.0, Playback.Lift));
		}
	}
	// body, a test: the head alone turned (mwh.headturn), each joint by its share of the turn about its own place, in component space
	if (!Playback.HeadTurn.IsIdentity(1.e-7))
	{
		const TCHAR* const TurnBones[3] = { TEXT("neck_01"), TEXT("neck_02"), TEXT("head") };
		const float TurnShares[3] = { 0.3f, 0.3f, 0.4f };
		for (int32 Joint = 0; Joint < 3; ++Joint)
		{
			const int32 Index = Bones.GetPoseBoneIndexForBoneName(FName(TurnBones[Joint]));
			if (Index == INDEX_NONE)
			{
				continue;
			}
			const FCompactPoseBoneIndex Bone = Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Index));
			if (!Bone.IsValid())
			{
				continue;
			}
			// (the parent's rotation in component space, with the joints before this one already turned)
			FQuat Parent = FQuat::Identity;
			for (FCompactPoseBoneIndex Up = Bone; !Up.IsRootBone();)
			{
				Up = Output.Pose.GetParentBoneIndex(Up);
				if (!Up.IsValid())
				{
					break;
				}
				Parent = Output.Pose[Up].GetRotation() * Parent;
			}
			const FQuat Part = FQuat::Slerp(FQuat::Identity, Playback.HeadTurn, TurnShares[Joint]);
			FTransform& Pose = Output.Pose[Bone];
			Pose.SetRotation((Parent.Inverse() * Part * Parent * Pose.GetRotation()).GetNormalized());
		}
	}
	// body, a test: a hand brought onto the trunk
	for (int32 Side = 0; Side < 2; ++Side)
	{
		if (Playback.ReachAlpha[Side] > 0.f)
		{
			Reach(Output, Side);
		}
	}

	// face: the leader's (the body's) local pose on every bone the two share
	if (!LeaderPose.IsEmpty())
	{
		for (FCompactPoseBoneIndex Bone : Output.Pose.ForEachBoneIndex())
		{
			const int32 MeshBone = Bones.MakeMeshPoseIndex(Bone).GetInt();
			const int32 LeaderBone = BoneToLeaderBone.IsValidIndex(MeshBone) ? BoneToLeaderBone[MeshBone] : INDEX_NONE;
			if (LeaderPose.IsValidIndex(LeaderBone))
			{
				Output.Pose[Bone] = LeaderPose[LeaderBone];
			}
		}
	}

	// face: every control of the rig (the clip's value, else 0: no control keeps a value from an earlier clip), the webcam's over it by its weight
	const float LiveFaceWeight = Playback.LiveFace ? FMath::Clamp(Playback.LiveFaceWeight, 0.f, 1.f) : 0.f;
	const UMwhFaceClip* const Clips[2] = { LiveFaceWeight < 1.f ? Playback.FaceClip : nullptr, LiveFaceWeight > 0.f ? Playback.LiveFace : nullptr };
	const float ClipWeights[2] = { 1.f - LiveFaceWeight, LiveFaceWeight };
	if (Clips[0] != MappedClips[0] || Clips[1] != MappedClips[1] || RigSerial != MappedSerial)
	{
		MappedSerial = RigSerial;
		CurveNames = ControlCurves;
		TMap<FName, int32> Index;
		if (Clips[0] || Clips[1])
		{
			for (int32 I = 0; I < CurveNames.Num(); ++I)
			{
				Index.Add(CurveNames[I], I);
			}
		}
		for (int32 Which = 0; Which < 2; ++Which)
		{
			MappedClips[Which] = Clips[Which];
			ClipToCurve[Which].Reset();
			if (Clips[Which])
			{
				for (const FName& Name : Clips[Which]->Curves)
				{
					const int32* Found = Index.Find(Name);
					const int32 Place = Found ? *Found : CurveNames.Add(Name);
					if (!Found)
					{
						Index.Add(Name, Place);
					}
					ClipToCurve[Which].Add(Place);
				}
			}
		}
		CurveValues.SetNumZeroed(CurveNames.Num());
	}
	if (!CurveNames.IsEmpty())
	{
		FMemory::Memzero(CurveValues.GetData(), CurveValues.Num() * sizeof(float));
		for (int32 Which = 0; Which < 2; ++Which)
		{
			if (Clips[Which])
			{
				Clips[Which]->Evaluate(Playback.Time, /*bLoop*/ true, ClipValues);
				for (int32 I = 0; I < ClipValues.Num() && I < ClipToCurve[Which].Num(); ++I)
				{
					CurveValues[ClipToCurve[Which][I]] += ClipValues[I] * ClipWeights[Which];
				}
			}
		}
		UE::Anim::FCurveUtils::BuildUnsorted(Output.Curve, CurveNames.Num(),
			[this](int32 I) { return CurveNames[I]; },
			[this](int32 I) { return CurveValues[I]; });
	}
}

void FMwhAnimInstanceProxy::StandOnFloor(FPoseContext& Output, const FMwhSoles& Soles)
{
	// (flesh gives: this much under the floor is no fault)
	constexpr double Gives = 0.15;
	const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
	auto Find = [&Bones](const FString& Name)
	{
		const int32 Index = Bones.GetPoseBoneIndexForBoneName(FName(*Name));
		return Index != INDEX_NONE ? Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Index)) : FCompactPoseBoneIndex(INDEX_NONE);
	};
	struct FLeg
	{
		FCompactPoseBoneIndex Thigh = FCompactPoseBoneIndex(INDEX_NONE), Calf = FCompactPoseBoneIndex(INDEX_NONE), Foot = FCompactPoseBoneIndex(INDEX_NONE), Ball = FCompactPoseBoneIndex(INDEX_NONE);
		FTransform Hip, ThighAt, CalfAt, FootAt, BallAt;
		/** How far the foot's points (heel to ball) are under the floor, and how far the whole foot is over it (cm) */
		double Under = 0.0, Over = 0.0;
	};
	FLeg Legs[2];
	const auto Lowest = [](const TArray<FVector>& Points, const FTransform& At)
	{
		double Z = TNumericLimits<double>::Max();
		for (const FVector& P : Points)
		{
			Z = FMath::Min(Z, At.TransformPosition(P).Z);
		}
		return Z;
	};
	const FCompactPoseBoneIndex Pelvis = Find(TEXT("pelvis"));
	if (!Pelvis.IsValid())
	{
		return;
	}
	for (int32 Side = 0; Side < 2; ++Side)
	{
		FLeg& Leg = Legs[Side];
		const TCHAR* Suffix = Side == 0 ? TEXT("_l") : TEXT("_r");
		Leg.Thigh = Find(FString(TEXT("thigh")) + Suffix);
		Leg.Calf = Find(FString(TEXT("calf")) + Suffix);
		Leg.Foot = Find(FString(TEXT("foot")) + Suffix);
		Leg.Ball = Find(FString(TEXT("ball")) + Suffix);
		if (!Leg.Thigh.IsValid() || !Leg.Calf.IsValid() || !Leg.Foot.IsValid() || !Leg.Ball.IsValid() || Output.Pose.GetParentBoneIndex(Leg.Calf) != Leg.Thigh ||
			Output.Pose.GetParentBoneIndex(Leg.Foot) != Leg.Calf || Output.Pose.GetParentBoneIndex(Leg.Ball) != Leg.Foot || Soles.Foot[Side].IsEmpty() || Soles.Toes[Side].IsEmpty())
		{
			return;
		}
		for (FCompactPoseBoneIndex Up = Output.Pose.GetParentBoneIndex(Leg.Thigh); Up.IsValid(); Up = Output.Pose.GetParentBoneIndex(Up))
		{
			Leg.Hip = Leg.Hip * Output.Pose[Up];
		}
		Leg.ThighAt = Output.Pose[Leg.Thigh] * Leg.Hip;
		Leg.CalfAt = Output.Pose[Leg.Calf] * Leg.ThighAt;
		Leg.FootAt = Output.Pose[Leg.Foot] * Leg.CalfAt;
		Leg.BallAt = Output.Pose[Leg.Ball] * Leg.FootAt;
		const double FootZ = Lowest(Soles.Foot[Side], Leg.FootAt) - Soles.FloorZ, ToesZ = Lowest(Soles.Toes[Side], Leg.BallAt) - Soles.FloorZ;
		// (no more than a hand's breadth: a pose that is meant to lie or kneel is not this floor's)
		Leg.Under = FMath::Clamp(-FootZ - Gives, 0.0, 10.0);
		Leg.Over = FMath::Max(0.0, FMath::Min(FootZ, ToesZ));
		if (LimbFixStats)
		{
			LimbFixStats->SoleClip[Side] = float(-FMath::Min(FootZ, ToesZ));
			LimbFixStats->SoleShown[Side] = LimbFixStats->SoleClip[Side].load();
			LimbFixStats->ToeBend[Side] = 0.f;
		}
	}
	// The body goes up by what both feet are under the floor, and by all that the foot that carries it is under while the other is in the air (more and more over 12 cm: over 4 it was one
	// centimetre in one frame of the Run): a leg that is nearly straight would have to bend its knee by 15 degrees for 1 cm
	const int32 Less = Legs[0].Under < Legs[1].Under ? 0 : 1;
	double Raise = FMath::Lerp(Legs[Less].Under, Legs[1 - Less].Under, FMath::SmoothStep(0.0, 12.0, Legs[Less].Over));
	{
		// (over an eighth of a second: a clip has 30 keys a second, and a foot lies deeper on a key than between two, so that a body that follows at once hops by up to a centimetre every
		// second frame of the Run. The leg takes the rest. Another clip, or a time set far from the last one, starts at the full height)
		const double Length = Playback.Sequence ? Playback.Sequence->GetPlayLength() : 0.0;
		const double Went = FMath::Abs(Playback.Time - SoleTime), Way = Length > 0.0 ? FMath::Fmod(Went, Length) : Went;
		if (SoleClip == Playback.Sequence && FMath::Min(Way, Length > 0.0 ? Length - Way : Way) < 0.25)
		{
			Raise = FMath::Lerp(SoleRaise, Raise, 1.0 - FMath::Exp(-8.0 * double(GetDeltaSeconds())));
		}
		SoleRaise = Raise;
		SoleClip = Playback.Sequence;
		SoleTime = Playback.Time;
	}
	if (Raise > 0.0)
	{
		FTransform Parent;
		for (FCompactPoseBoneIndex Up = Output.Pose.GetParentBoneIndex(Pelvis); Up.IsValid(); Up = Output.Pose.GetParentBoneIndex(Up))
		{
			Parent = Parent * Output.Pose[Up];
		}
		Output.Pose[Pelvis].AddToTranslation(Parent.InverseTransformVector(FVector(0.0, 0.0, Raise)));
	}
	if (LimbFixStats)
	{
		LimbFixStats->BodyRaise = float(Raise);
	}
	for (int32 Side = 0; Side < 2; ++Side)
	{
		FLeg& Leg = Legs[Side];
		double LegRaise = FMath::Max(0.0, Leg.Under - Raise);
		// The toes bend up at the ball until none of their points is under the floor (what a push-off does): a point's height over it is H + C + (Z - C) cos + S sin of the angle, and the
		// smallest turn up out of the floor is wanted. What is left at the most the toes bend, the leg takes
		constexpr double MostBend = UE_DOUBLE_PI / 3.0, MostLeg = 5.0;
		const FVector Axis = Leg.BallAt.TransformVectorNoScale(Soles.ToeAxis[Side]);
		const double JointZ = Leg.BallAt.GetLocation().Z + Raise - Soles.FloorZ + Gives;
		const auto BendFor = [&Leg, &Soles, &Axis, Side](double H)
		{
			double Bend = 0.0;
			for (const FVector& P : Soles.Toes[Side])
			{
				const FVector Arm = Leg.BallAt.TransformVector(P);
				if (Arm.Z >= -H)
				{
					continue;
				}
				const double C = Axis.Z * FVector::DotProduct(Axis, Arm), S = FVector::CrossProduct(Axis, Arm).Z, Span = FMath::Sqrt(FMath::Square(Arm.Z - C) + S * S);
				if (Span < 0.01)
				{
					continue;
				}
				double Angle = FMath::Atan2(S, Arm.Z - C) + UE_DOUBLE_PI + FMath::Acos(FMath::Clamp((H + C) / Span, -1.0, 1.0));
				Angle = FMath::Fmod(Angle + 4.0 * UE_DOUBLE_PI, 2.0 * UE_DOUBLE_PI);
				Bend = FMath::Max(Bend, Angle);
			}
			return Bend;
		};
		double ToeBend = BendFor(JointZ + LegRaise);
		if (ToeBend > MostBend)
		{
			double Left = 0.0;
			for (const FVector& P : Soles.Toes[Side])
			{
				Left = FMath::Max(Left, -(JointZ + LegRaise + FQuat(Axis, MostBend).RotateVector(Leg.BallAt.TransformVector(P)).Z));
			}
			LegRaise += FMath::Min(Left, MostLeg);
			ToeBend = FMath::Min(BendFor(JointZ + LegRaise), MostBend);
		}
		if (LegRaise > 0.01)
		{
			// (the foot keeps its own turn: only the thigh and the shin change)
			const FVector HipAt = Leg.ThighAt.GetLocation(), KneeAt = Leg.CalfAt.GetLocation(), AnkleAt = Leg.FootAt.GetLocation();
			const FVector Bend = KneeAt - (HipAt + AnkleAt) * 0.5;
			const FVector Toward = (Leg.BallAt.GetLocation() - AnkleAt).GetSafeNormal2D();
			const FVector Pole = KneeAt + (Bend.SizeSquared() > 1.0 ? Bend.GetSafeNormal() : Toward) * 30.0;
			FVector NewKnee, NewAnkle;
			AnimationCore::SolveTwoBoneIK(HipAt, KneeAt, AnkleAt, Pole, AnkleAt + FVector(0.0, 0.0, LegRaise), NewKnee, NewAnkle, /*bAllowStretching*/ false, 1.0, 1.0);
			const FQuat Q1 = FQuat::FindBetweenVectors(KneeAt - HipAt, NewKnee - HipAt);
			const FQuat Q2 = FQuat::FindBetweenVectors(Q1.RotateVector(AnkleAt - KneeAt), NewAnkle - NewKnee);
			const FQuat ThighTurn = (Q1 * Leg.ThighAt.GetRotation()).GetNormalized(), CalfTurn = (Q2 * Q1 * Leg.CalfAt.GetRotation()).GetNormalized();
			Output.Pose[Leg.Thigh].SetRotation((Leg.Hip.GetRotation().Inverse() * ThighTurn).GetNormalized());
			Output.Pose[Leg.Calf].SetRotation((ThighTurn.Inverse() * CalfTurn).GetNormalized());
			Output.Pose[Leg.Foot].SetRotation((CalfTurn.Inverse() * Leg.FootAt.GetRotation()).GetNormalized());
		}
		if (ToeBend > 0.0)
		{
			const FQuat BallTurn = FQuat(Axis, ToeBend) * Leg.BallAt.GetRotation();
			Output.Pose[Leg.Ball].SetRotation((Leg.FootAt.GetRotation().Inverse() * BallTurn).GetNormalized());
		}
		if (LimbFixStats)
		{
			const FTransform BallNow(FQuat(Axis, ToeBend) * Leg.BallAt.GetRotation(), Leg.BallAt.GetLocation() + FVector(0.0, 0.0, Raise + LegRaise), Leg.BallAt.GetScale3D());
			LimbFixStats->SoleShown[Side] = float(-FMath::Min(Lowest(Soles.Foot[Side], Leg.FootAt) + Raise + LegRaise - Soles.FloorZ, Lowest(Soles.Toes[Side], BallNow) - Soles.FloorZ));
			LimbFixStats->ToeBend[Side] = float(FMath::RadiansToDegrees(ToeBend));
		}
	}
}

void FMwhAnimInstanceProxy::Reach(FPoseContext& Output, int32 Side)
{
	// The arm's two bones turned so that the palm's middle (half way from the wrist to the middle finger's knuckle) comes to
	// the goal, the palm turned to face the skin there; the hand keeps its turn against the forearm, so the wrist's goal is
	// found in a few rounds (as in the MwhSecondary lab's contact test)
	const TCHAR* Suffix = Side == 0 ? TEXT("_l") : TEXT("_r");
	const FBoneContainer& Bones = Output.Pose.GetBoneContainer();
	auto Find = [&Bones, Suffix](const TCHAR* Name)
	{
		const int32 Index = Bones.GetPoseBoneIndexForBoneName(FName(*(FString(Name) + Suffix)));
		return Index != INDEX_NONE ? Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Index)) : FCompactPoseBoneIndex(INDEX_NONE);
	};
	const FCompactPoseBoneIndex Upper = Find(TEXT("upperarm")), Lower = Find(TEXT("lowerarm")), Hand = Find(TEXT("hand")), Knuckle = Find(TEXT("middle_01"));
	const FCompactPoseBoneIndex Index = Find(TEXT("index_01")), Pinky = Find(TEXT("pinky_01")), Tip = Find(TEXT("middle_03"));
	if (Upper == INDEX_NONE || Lower == INDEX_NONE || Hand == INDEX_NONE || Knuckle == INDEX_NONE)
	{
		return;
	}
	// the palm's middle in the hand's own space, and the way the palm faces there: across the knuckles of the index and the
	// little finger, on the side the middle finger's tip curls to
	FVector PalmLocal, PalmFacing = FVector::ZeroVector;
	{
		FCSPose<FCompactPose> Probe;
		Probe.InitPose(Output.Pose);
		const FTransform HandT = Probe.GetComponentSpaceTransform(Hand);
		const FVector KnuckleLocal = HandT.InverseTransformPosition(Probe.GetComponentSpaceTransform(Knuckle).GetLocation());
		PalmLocal = KnuckleLocal * 0.5;
		if (Index != INDEX_NONE && Pinky != INDEX_NONE && Tip != INDEX_NONE && !Playback.ReachNormal[Side].IsNearlyZero())
		{
			const FVector IndexLocal = HandT.InverseTransformPosition(Probe.GetComponentSpaceTransform(Index).GetLocation());
			const FVector PinkyLocal = HandT.InverseTransformPosition(Probe.GetComponentSpaceTransform(Pinky).GetLocation());
			const FVector TipLocal = HandT.InverseTransformPosition(Probe.GetComponentSpaceTransform(Tip).GetLocation());
			PalmFacing = FVector::CrossProduct(IndexLocal, PinkyLocal).GetSafeNormal();
			const FVector Finger = KnuckleLocal.GetSafeNormal();
			const FVector Curl = (TipLocal - KnuckleLocal) - Finger * FVector::DotProduct(TipLocal - KnuckleLocal, Finger);
			PalmFacing *= FVector::DotProduct(Curl, PalmFacing) < 0.0 ? -1.0 : 1.0;
		}
	}
	FCSPose<FCompactPose> Pose;
	Pose.InitPose(Output.Pose);
	FTransform RootT = Pose.GetComponentSpaceTransform(Upper);
	FTransform JointT = Pose.GetComponentSpaceTransform(Lower);
	FTransform EndT = Pose.GetComponentSpaceTransform(Hand);
	const FVector Goal = FMath::Lerp(EndT.TransformPosition(PalmLocal), Playback.ReachGoal[Side], double(FMath::Clamp(Playback.ReachAlpha[Side], 0.f, 1.f)));
	// the elbow keeps to the side it is on
	const FVector Pole = JointT.GetLocation() + (JointT.GetLocation() - 0.5 * (RootT.GetLocation() + EndT.GetLocation())).GetSafeNormal() * 50.0;
	const FQuat HandInForearm = JointT.GetRotation().Inverse() * EndT.GetRotation();
	const double Turned = FMath::Clamp(double(Playback.ReachAlpha[Side]), 0.0, 1.0);
	for (int32 Round = 0; Round < 6; ++Round)
	{
		FQuat HandRotation = JointT.GetRotation() * HandInForearm;
		if (!PalmFacing.IsNearlyZero())
		{
			const FQuat Turn = FQuat::FindBetweenNormals(HandRotation.RotateVector(PalmFacing), -Playback.ReachNormal[Side].GetSafeNormal());
			HandRotation = (FQuat::Slerp(FQuat::Identity, Turn, Turned) * HandRotation).GetNormalized();
		}
		EndT.SetRotation(HandRotation);
		const FVector Wrist = EndT.GetLocation() + (Goal - EndT.TransformPosition(PalmLocal));
		AnimationCore::SolveTwoBoneIK(RootT, JointT, EndT, Pole, Wrist, /*bAllowStretching*/ false, 1.0, 1.0);
		EndT.SetRotation(HandRotation);
	}
	Pose.SetComponentSpaceTransform(Upper, RootT);
	Pose.SetComponentSpaceTransform(Lower, JointT);
	Pose.SetComponentSpaceTransform(Hand, EndT);
	FCSPose<FCompactPose>::ConvertComponentPosesToLocalPoses(MoveTemp(Pose), Output.Pose);
}

// ---------------------------------------------------------------------------------------------------------------------

void FMwhSourceNode::Evaluate_AnyThread(FPoseContext& Output)
{
	Proxy->EvaluateSource(Output);
}

void FMwhRootNode::Initialize_AnyThread(const FAnimationInitializeContext& Context)
{
	Proxy->RigLogic.Initialize_AnyThread(Context);
}

void FMwhRootNode::CacheBones_AnyThread(const FAnimationCacheBonesContext& Context)
{
	Proxy->RigLogic.CacheBones_AnyThread(Context);
}

void FMwhRootNode::Update_AnyThread(const FAnimationUpdateContext& Context)
{
	Proxy->RigLogic.Update_AnyThread(Context);
}

void FMwhRootNode::Evaluate_AnyThread(FPoseContext& Output)
{
	Proxy->bSourceFixed = false;
	if (Proxy->Playback.bRigLogic)
	{
		// (without a DNA on the mesh the node only evaluates its input)
		Proxy->RigLogic.Evaluate_AnyThread(Output);
	}
	else
	{
		Proxy->Source.Evaluate_AnyThread(Output);
	}
	// The body's arms and hands kept out of its trunk (MwhSecondary's limb fix: Docs/SM_INTEGRATION.md). The fix reads the
	// trunk's skin from the whole pose, helper joints included; where it changed an arm, that arm's helper joints are
	// evaluated again on the changed pose
	FMwhLimbFixStats* Stats = Proxy->LimbFixStats;
	const FMwhSecLimbFixData* Data = Proxy->Playback.LimbFix.Get();
	if (Proxy->Playback.bResetLimbFix)
	{
		Proxy->LimbSolver.Reset();
	}
	if (!Data)
	{
		if (Stats)
		{
			Stats->Ms = 0.f;
			Stats->Changed = 0;
		}
		return;
	}
	const double Start = FPlatformTime::Seconds();
	FMwhSecLimbFixSettings Settings;
	Settings.DeltaTime = Proxy->GetDeltaSeconds();
	Settings.bMeasureShown = CVarTraceLimb.GetValueOnAnyThread() > 0;
	const bool bChanged = MwhSec::FixLimbs(Output, *Data, Settings, Proxy->LimbSolver);
	const TConstArrayView<FMwhSecLimbFix::FArmPose> Arms = Proxy->LimbSolver.GetArms();
	if (bChanged && Proxy->Playback.bRigLogic)
	{
		Proxy->FixedPose.CopyBonesFrom(Output.Pose);
		Proxy->FixedCurve.CopyFrom(Output.Curve);
		Proxy->bSourceFixed = true;
		Proxy->RigLogic.Evaluate_AnyThread(Output);
		Proxy->bSourceFixed = false;
	}
	if (Stats)
	{
		for (int32 Arm = 0; Arm < 2; ++Arm)
		{
			Stats->Deepest[Arm] = Arms.IsValidIndex(Arm) ? Arms[Arm].Deepest : 0.f;
			Stats->Residual[Arm] = Arms.IsValidIndex(Arm) ? Arms[Arm].Residual : 0.f;
			Stats->WristMove[Arm] = Arms.IsValidIndex(Arm) ? Arms[Arm].WristMove : 0.f;
			Stats->Shown[Arm] = Arms.IsValidIndex(Arm) ? Arms[Arm].Shown : 0.f;
		}
		Stats->ClipTime = float(Proxy->Playback.Time);
		Stats->FrameTime = Settings.DeltaTime;
		Stats->Unread = 1;
		Stats->Changed = bChanged ? 1 : 0;
		Stats->Ms = float((FPlatformTime::Seconds() - Start) * 1000.0);
	}
}

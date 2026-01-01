#include "MwhAnimInstance.h"

#include "Animation/AnimCurveUtils.h"
#include "Animation/AnimSequence.h"
#include "BonePose.h"
#include "Components/SkeletalMeshComponent.h"
#include "MwhAnimTypes.h"
#include "TwoBoneIK.h"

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
	// body, a test: the whole body lifted (a hop; the clip's own vertical motion is untouched)
	if (Playback.Lift != 0.f)
	{
		const int32 Index = Bones.GetPoseBoneIndexForBoneName(FName(Playback.LiftBone == 0 ? TEXT("root") : TEXT("pelvis")));
		if (Index != INDEX_NONE)
		{
			Output.Pose[Bones.MakeCompactPoseIndex(FMeshPoseBoneIndex(Index))].AddToTranslation(FVector(0.0, 0.0, Playback.Lift));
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

	// face: every control of the rig (the clip's value, else 0: no control keeps a value from an earlier clip)
	const UMwhFaceClip* Clip = Playback.FaceClip;
	if (Clip != MappedClip || RigSerial != MappedSerial)
	{
		MappedClip = Clip;
		MappedSerial = RigSerial;
		CurveNames = ControlCurves;
		ClipToCurve.Reset();
		if (Clip)
		{
			TMap<FName, int32> Index;
			for (int32 I = 0; I < CurveNames.Num(); ++I)
			{
				Index.Add(CurveNames[I], I);
			}
			for (const FName& Name : Clip->Curves)
			{
				const int32* Found = Index.Find(Name);
				ClipToCurve.Add(Found ? *Found : CurveNames.Add(Name));
			}
		}
		CurveValues.SetNumZeroed(CurveNames.Num());
	}
	if (!CurveNames.IsEmpty())
	{
		FMemory::Memzero(CurveValues.GetData(), CurveValues.Num() * sizeof(float));
		if (Clip)
		{
			Clip->Evaluate(Playback.Time, /*bLoop*/ true, ClipValues);
			for (int32 I = 0; I < ClipValues.Num() && I < ClipToCurve.Num(); ++I)
			{
				CurveValues[ClipToCurve[I]] = ClipValues[I];
			}
		}
		UE::Anim::FCurveUtils::BuildUnsorted(Output.Curve, CurveNames.Num(),
			[this](int32 I) { return CurveNames[I]; },
			[this](int32 I) { return CurveValues[I]; });
	}
}

void FMwhAnimInstanceProxy::Reach(FPoseContext& Output, int32 Side)
{
	// The arm's two bones turned so that the palm's middle (half way from the wrist to the middle finger's knuckle) comes to
	// the goal, the palm turned to face the skin there; the hand keeps its turn against the forearm, so the wrist's goal is
	// found in a few rounds (the MwhSecondary lab's contact test, SecLabAnimInstance.cpp)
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
		}
		Stats->Changed = bChanged ? 1 : 0;
		Stats->Ms = float((FPlatformTime::Seconds() - Start) * 1000.0);
	}
}

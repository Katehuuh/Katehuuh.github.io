#pragma once

#include "Animation/AnimInstance.h"
#include "Animation/AnimInstanceProxy.h"
#include "Animation/AnimNodeBase.h"
#include "AnimNode_RigLogic.h"
#include "MwhSecContact.h"
#include <atomic>
#include "MwhAnimInstance.generated.h"

class UAnimSequence;
class UMwhFaceClip;
struct FMwhAnimInstanceProxy;

/**
 * A live driver's pose of the body (a tracker's; the webcam's body tracking is the first meant): the local transforms of the bones it drives,
 * by name, as its last two samples. AMwhLiveFace::PushLiveBodyPose keeps them; the body plays them one sample behind, From to To, as a
 * clip's keys are played, so the skin moves as smoothly as under a clip whatever the tracker's rate.
 */
struct FMwhLivePose
{
	TArray<FName> Bones;
	TArray<FTransform> From;
	TArray<FTransform> To;
};

/** What one animated component plays, set on the game thread each frame by the live MetaHuman (clips loop) */
struct FMwhPlayback
{
	/** Body: the clip (none: the reference pose, the A pose of the rebound skeleton) */
	const UAnimSequence* Sequence = nullptr;
	/** Face: the clip's control curves (none: every control at 0, the neutral face) */
	const UMwhFaceClip* FaceClip = nullptr;
	double Time = 0.0;
	/** RigLogic on the mesh's DNA: the face's expressions, the body's correctives (helper joints) */
	bool bRigLogic = true;
	/** Body: the limb fix after RigLogic (MwhSecondary: the arms and hands kept out of the trunk); none: the pose as animated */
	TSharedPtr<const FMwhSecLimbFixData, ESPMode::ThreadSafe> LimbFix;
	/** Body, a test (mwh.Trace.Solvers): the limb fix forgets what it did on the frames before (its only memory) */
	bool bResetLimbFix = false;
	/** Body, a test of the limb fix (mwh.reach): per side (left, right) where the palm's middle goes (component space), how
	 *  much of the way (0: the clip's arm), and the skin's normal there (the palm is turned to face it) */
	FVector ReachGoal[2] = { FVector::ZeroVector, FVector::ZeroVector };
	float ReachAlpha[2] = { 0.f, 0.f };
	FVector ReachNormal[2] = { FVector::ZeroVector, FVector::ZeroVector };
	/** Body, a test of vertical body motion (mwh.hop): a lift (cm, up) added to the translation of the pelvis (LiftBone 1) or the root (0) after the clip */
	float Lift = 0.f;
	int32 LiftBone = 1;
	/** Body: a live driver's pose, over the clip's on the bones it drives (AMwhLiveFace::PushLiveBodyPose), this far from From to To */
	TSharedPtr<const FMwhLivePose, ESPMode::ThreadSafe> LivePose;
	float LivePoseAlpha = 1.f;
	/** How much of the live pose is over the clip's (1: all of it; the webcam comes in and goes over a fraction of a second) */
	float LivePoseWeight = 1.f;
};

/** What the limb fix did on the last evaluated frame (written where the pose is evaluated, read by the cost lines) */
struct FMwhLimbFixStats
{
	/** The fix's own time, with the helper joints' second evaluation when a pose was changed (ms) */
	std::atomic<float> Ms = 0.f;
	std::atomic<int32> Changed = 0;
	/** Per arm (left, right): how far under what the skin yields its deepest point was before (cm), what is left, how far the wrist moved */
	std::atomic<float> Deepest[2] = { 0.f, 0.f };
	std::atomic<float> Residual[2] = { 0.f, 0.f };
	std::atomic<float> WristMove[2] = { 0.f, 0.f };
};

/** The pose source of the graph: the clip (body), or the leader's pose and the clip's curves (face) */
struct FMwhSourceNode : public FAnimNode_Base
{
	FMwhAnimInstanceProxy* Proxy = nullptr;
	virtual void Evaluate_AnyThread(FPoseContext& Output) override;
};

/** The root: the source through RigLogic, or the source alone */
struct FMwhRootNode : public FAnimNode_Base
{
	FMwhAnimInstanceProxy* Proxy = nullptr;
	virtual void Initialize_AnyThread(const FAnimationInitializeContext& Context) override;
	virtual void CacheBones_AnyThread(const FAnimationCacheBonesContext& Context) override;
	virtual void Update_AnyThread(const FAnimationUpdateContext& Context) override;
	virtual void Evaluate_AnyThread(FPoseContext& Output) override;
};

/**
 * The MetaHuman's animation graph in code (the Creator's preview animation blueprint and post-process blueprints in one):
 *  - body: the clip at the preview's time, then RigLogic on the body's DNA (the body post-process: RBF and twist/swing
 *    correctives on the helper joints, driven by the animated joints' rotations);
 *  - face: the body's pose copied onto the bones the two share (the face post-process's Copy Pose From Mesh), the clip's
 *    control curves, then RigLogic on the face's DNA (the face rig).
 * The head movement IK of the Creator's post-process blueprints is left out: the Creator turns it off whenever a body
 * animation plays (its preview blueprint scales HeadControlSwitch to 0), and every preview clip with face curves has a body.
 * Beyond the Creator, on the body: MwhSecondary's limb fix after RigLogic (the arms and hands kept out of the trunk by the
 * engine's two-bone IK); where it changed an arm, RigLogic once more on the changed pose (the arm's helper joints).
 */
UCLASS(Transient, NotBlueprintable)
class METAWEBHUMAN_API UMwhAnimInstance : public UAnimInstance
{
	GENERATED_BODY()

public:
	/** The face: copies these bones' local poses from the leader each frame (mesh bone -> leader bone, INDEX_NONE: own) */
	void SetLeader(USkeletalMeshComponent* InLeader, const TArray<int32>& InBoneToLeaderBone);
	void SetPlayback(const FMwhPlayback& InPlayback) { Playback = InPlayback; }
	/** The face's control curves (its DNA's raw controls): each is set every frame, to the clip's value or to 0 */
	void SetControlCurves(const TArray<FName>& InCurves)
	{
		ControlCurves = InCurves;
		++RigSerial;
	}
	/** RigLogic reads the mesh's DNA again (after a new rig or body DNA) */
	void RefreshRig();
	const FMwhLimbFixStats& GetLimbFixStats() const { return LimbFixStats; }

protected:
	virtual FAnimInstanceProxy* CreateAnimInstanceProxy() override;
	virtual void DestroyAnimInstanceProxy(FAnimInstanceProxy* InProxy) override;

private:
	friend struct FMwhAnimInstanceProxy;
	TWeakObjectPtr<USkeletalMeshComponent> Leader;
	TArray<int32> BoneToLeaderBone;
	FMwhPlayback Playback;
	TArray<FName> ControlCurves;
	/** Counts the changes of the leader's bone map, the control curves and the rig: the proxy copies the first two only after one */
	uint32 RigSerial = 0;
	FMwhLimbFixStats LimbFixStats;
};

struct FMwhAnimInstanceProxy : public FAnimInstanceProxy
{
	FMwhAnimInstanceProxy(UAnimInstance* InInstance);

	virtual FAnimNode_Base* GetCustomRootNode() override { return &Root; }
	virtual void GetCustomNodes(TArray<FAnimNode_Base*>& OutNodes) override;
	virtual void PreUpdate(UAnimInstance* InInstance, float DeltaSeconds) override;

	void EvaluateSource(FPoseContext& Output);

	FMwhRootNode Root;
	FMwhSourceNode Source;
	FAnimNode_RigLogic RigLogic;

	// game-thread snapshot (PreUpdate)
	FMwhPlayback Playback;
	TArray<FTransform> LeaderPose;
	TArray<int32> BoneToLeaderBone;
	TArray<FName> ControlCurves;
	uint32 RigSerial = 0;

	/** The limb fix: its solver, and the pose it changed (the source of RigLogic's second evaluation) */
	FMwhSecLimbFix LimbSolver;
	FCompactHeapPose FixedPose;
	FBlendedHeapCurve FixedCurve;
	bool bSourceFixed = false;
	FMwhLimbFixStats* LimbFixStats = nullptr;

private:
	/** A test of the limb fix (mwh.reach): the arm's two bones turned so that the palm's middle comes to the goal */
	void Reach(FPoseContext& Output, int32 Side);

	/** Curve names: the controls, then the clip's curves that are not controls; and each clip curve's place in that list */
	TArray<FName> CurveNames;
	TArray<float> CurveValues;
	TArray<int32> ClipToCurve;
	const UMwhFaceClip* MappedClip = nullptr;
	uint32 MappedSerial = MAX_uint32;
	TArray<float> ClipValues;
};

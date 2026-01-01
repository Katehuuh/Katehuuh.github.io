#pragma once

#include "CoreMinimal.h"

/**
 * The body as its own limbs meet it, at rest (Docs/SECONDARY_MOTION.md, 5.8): points of the trunk's skin with their
 * normals (the skin proxy) and points of the arms' and hands' skin (the limb points). Made with the flesh layer's rest
 * state whenever the body's shape changes and never changed afterwards: it is shared between threads as it is.
 *
 * Capsules cannot stand in for the trunk here: a belly is no capsule (the trunk's fitted slices lie up to 8 cm under a
 * heavy belly's skin), and a hand that rests on skin shows an error of a few millimetres.
 */
struct MWHSECONDARY_API FMwhSecContactRest
{
	/** Skin weights of a set of points: per point the first of its influences (points + 1 entries), then per influence a
	 *  slot of the pose's skin matrices and a weight (a point's weights sum to 1) */
	struct FSkin
	{
		TArray<int32> Offsets;
		TArray<uint16> Slots;
		TArray<float> Weights;
	};

	/** A sphere that follows a bone and holds a group of points (its centre in the rest pose, component space): what is
	 *  far from every sphere is far from the points */
	struct FBoneSphere
	{
		int32 Slot = INDEX_NONE;
		FVector3f Center = FVector3f::ZeroVector;
		float Radius = 0.f;
	};

	// ---- the skin proxy: points of the trunk's and the thighs' surface, a few centimetres apart
	TArray<FVector3f> ProxyPositions;
	TArray<FVector3f> ProxyNormals;
	/** The surface's mean curvature at each point, 1/cm (positive: convex): the surface about a point is a bowl, not a plane */
	TArray<float> ProxyCurvature;
	/** Whether a point lies at the proxy's edge (where the arms begin, at the neck): the skin beyond it is not the proxy's */
	TArray<uint8> ProxyRim;
	FSkin ProxySkin;
	/** Per proxy point the flesh handles that move it (points + 1 offsets), and how much of each handle's displacement it takes */
	TArray<int32> ProxyHandleOffsets;
	TArray<int32> ProxyHandles;
	TArray<float> ProxyHandleWeights;
	TArray<FBoneSphere> ProxySpheres;
	/** The points' spacing on the mesh the asset was built from (cm) */
	float Spacing = 3.5f;

	// ---- the limb points
	TArray<FVector3f> LimbPositions;
	FSkin LimbSkin;
	/** Per limb point its distance from the trunk's skin in the rest pose (cm; large where it is far): skin that lies
	 *  against a limb at rest (the armpit) is not a contact */
	TArray<float> LimbRestDistance;
	/**
	 * An arm: its three bones (upper arm, forearm, hand) as bones of the mesh and as slots, its points by part (a part's
	 * first point; [3]: one past the hand's last), and a sphere about each part's points (its centre in the rest pose,
	 * component space; it follows the part's bone)
	 */
	struct FArm
	{
		int32 Bones[3] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
		int32 Slots[3] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
		int32 First[4] = { 0, 0, 0, 0 };
		FVector3f Center[3] = { FVector3f::ZeroVector, FVector3f::ZeroVector, FVector3f::ZeroVector };
		float Radius[3] = { 0.f, 0.f, 0.f };
	};
	TArray<FArm> Arms;

	/** Per slot: the mesh's bone, and its inverse reference matrix as the mesh is skinned */
	TArray<int32> SlotBones;
	TArray<FMatrix44f> SlotRefInverse;

	bool IsValid() const { return !ProxyPositions.IsEmpty() && !Arms.IsEmpty(); }
};

/**
 * The skin proxy and the limb points in a pose, and the trunk's surface as a field about the proxy's points: at a point
 * near the skin, the weighted mean of the distances to the bowls through the proxy points about it (each point's
 * tangent plane, bent by the surface's curvature there), and the gradient of that as the skin's normal.
 */
class MWHSECONDARY_API FMwhSecSkinField
{
public:
	/** Skins the proxy and the limb points (SkinMatrices: per slot, as FMwhSecFleshPose has them) */
	void Update(const FMwhSecContactRest& Rest, TConstArrayView<FMatrix44f> SkinMatrices);

	TConstArrayView<FVector3f> GetLimbPoints() const { return Limb; }
	TConstArrayView<FVector3f> GetProxyPoints() const { return Positions; }
	TConstArrayView<FVector3f> GetProxyNormals() const { return Normals; }

	/** The proxy points within a distance of a point, added to Out */
	void Gather(const FVector3f& Center, float Radius, TArray<int32>& Out) const;

	struct FSample
	{
		/** The signed distance to the skin (negative: under it) and the skin's outward normal there */
		float Distance = MAX_flt;
		FVector3f Normal = FVector3f::ZeroVector;
		/** PerProxy's value there (0 without) */
		float Value = 0.f;
	};

	/**
	 * The surface at a point, from the candidates given. A point beyond the reach of every candidate (far outside, or
	 * deep inside) takes the nearest one's bowl. False without a candidate.
	 * PerProxy: a number per proxy point, read at the point with the same weights (FSample::Value).
	 */
	bool Sample(const FMwhSecContactRest& Rest, const FVector3f& X, TConstArrayView<int32> Candidates, float Reach, FSample& Out,
		TConstArrayView<float> PerProxy = TConstArrayView<float>()) const;

	/** The flesh handles that move the skin at a point and how much of each handle's displacement the skin there takes */
	void HandleWeights(const FMwhSecContactRest& Rest, const FVector3f& X, TConstArrayView<int32> Candidates, float Reach,
		TArray<TPair<int32, float>, TInlineAllocator<32>>& Out) const;

private:
	TArray<FVector3f> Positions;
	TArray<FVector3f> Normals;
	TArray<FVector3f> Limb;
};

/** The limb fix's switches */
struct MWHSECONDARY_API FMwhSecLimbFixSettings
{
	/** How far off the skin a limb point stays where the tissue does not yield (cm) */
	float Clearance = 0.15f;
	/** What the limb's own flesh gives where it lies against the trunk, by part: upper arm, forearm, hand (cm). An upper
	 *  arm that hangs beside the chest lies in it by about this much on every body, unseen in the armpit's fold */
	float PartYield[3] = { 1.5f, 0.6f, 0.2f };
	/** The share of the upper arm, from the shoulder, whose points are left alone: the armpit */
	float ArmpitShare = 0.35f;
	/** How many times as readily the elbow swings about the line from the shoulder to the wrist as the wrist moves: the
	 *  hand stays where the pose put it while the elbow can make room */
	float ElbowEase = 4.f;
	/** The most the elbow is swung (radians) */
	float MaxSwivel = 1.2f;
	/** The furthest the wrist is taken from where the pose put it (cm), and the furthest one limb point moves the wrist
	 *  or the elbow in one round (cm; the hand's own points twice that) */
	float MaxWristMove = 20.f;
	float MaxStep = 3.f;
	/** The furthest the elbow is swung in one round (radians): small steps, so that a limb deep in the body comes out
	 *  the same way in the next frame as in this one */
	float MaxSwivelStep = 0.35f;
	/** The least a point of the forearm or the upper arm is taken to move with the wrist and the elbow together (a share,
	 *  squared): a point near the shoulder does not send the hand far for its own centimetre */
	float LeastGive = 0.15f;
	int32 Iterations = 5;
	/** A push on the hand this far from the wrist turns the hand as readily as it moves it (cm) */
	float HandLever = 6.f;
	/** The most the hand is turned against the pose's (degrees) */
	float MaxHandTurn = 45.f;
	/** A limb point's push is taken this share at a time (under 1: the points of a part settle together) */
	float Relaxation = 0.8f;
	/** A limb point that lies against the skin in the rest pose may come this much nearer than there (cm) */
	float RestSlack = 0.3f;
	/** The frame's time (s; the caller sets it), and the fastest the fix changes from frame to frame: the wrist's offset
	 *  (cm/s), the elbow's swing and the hand's turn (rad/s). 0 for the time: no bound, the fix has no memory */
	float DeltaTime = 1.f / 60.f;
	float MaxRate = 60.f;
	float MaxSwivelRate = 3.f;
	float MaxTurnRate = 4.f;
	/** A test: the pose as shown is measured too (FArmPose::Shown), one more round */
	bool bMeasureShown = false;
};

/** What the limb fix needs of the body at hand: made by UMwhSecondaryComponent whenever the rest shape changes, never changed */
struct MWHSECONDARY_API FMwhSecLimbFixData
{
	TSharedPtr<const FMwhSecContactRest, ESPMode::ThreadSafe> Rest;
	/** Per proxy point: how far a limb may press the skin in there (cm): a share of the tissue's depth, nothing where the body is firm */
	TArray<float> Allowance;
	/**
	 * The same for the forearm and the hand with a garment worn (empty: bare): where the garment covers the trunk, less than nothing (the
	 * limb stays as far off the skin as the garment stands off it: a garment does not yield as the flesh does). The upper arm keeps
	 * Allowance: beside a covered chest its sleeve and the garment's side lie together in the armpit's fold, as cloth does
	 */
	TArray<float> CoveredAllowance;
	/** Per limb point: how far the worn garment's sleeve stands off it (cm), which the forearm and the hand keep off the trunk besides (empty: bare arms) */
	TArray<float> LimbClearance;
};

/**
 * Keeps the arms and hands out of the trunk in a pose. What it finds for a pose has no memory; what it does changes
 * no faster than a hand moves (FMwhSecLimbFixSettings::MaxRate), which is its only state. For each arm near the trunk: the hand is moved and turned until none of its points is under the skin by more
 * than the tissue there yields; the forearm's and the upper arm's points swing the elbow about the line from the
 * shoulder to the wrist and, where that cannot do it (a straight arm in a wide trunk), move the wrist; the arm's two
 * bones are then solved for that wrist and elbow by the engine's two-bone IK (AnimationCore::SolveTwoBoneIK). What is
 * left under the skin is the dent the flesh layer makes.
 */
class MWHSECONDARY_API FMwhSecLimbFix
{
public:
	struct FArmPose
	{
		/** The arm's three bones in component space (as given when the arm was left alone) */
		FTransform Upper, Lower, Hand;
		bool bChanged = false;
		/** The deepest a limb point was under what the skin yields before (cm, 0: none), and after */
		float Deepest = 0.f;
		float Residual = 0.f;
		/** How far the wrist was moved (cm) */
		float WristMove = 0.f;
		/** The deepest a limb point is in the pose as shown, after the bounds on the rate (cm; only with FMwhSecLimbFixSettings::bMeasureShown) */
		float Shown = 0.f;
	};

	/**
	 * BoneTransform: a bone of the mesh (index into its reference skeleton) in component space, in the pose to fix.
	 * True when an arm was changed; GetArms then has one entry per arm of the data (none when the data is not usable).
	 */
	bool Solve(const FMwhSecLimbFixData& Data, const FMwhSecLimbFixSettings& Settings, TFunctionRef<FTransform(int32)> BoneTransform);

	/** What the last Solve found, per arm (kept by the solver from frame to frame: a frame allocates nothing) */
	TConstArrayView<FArmPose> GetArms() const { return Arms; }

	/** Forgets what it did on the last frame (a pose that no motion led to: the next frame's fix is taken as found) */
	void Reset() { States.Reset(); }

private:
	void SolveArm(const FMwhSecLimbFixData& Data, const FMwhSecLimbFixSettings& Settings, int32 ArmIndex, FArmPose& Out);

	/** What the fix did to an arm on the last frame it was solved */
	struct FArmState
	{
		FVector Offset = FVector::ZeroVector;
		double Swivel = 0.0;
		FQuat Turn = FQuat::Identity;
		bool bValid = false;
		bool bActive = false;
	};
	TArray<FArmState> States;
	TArray<FArmPose> Arms;
	FMwhSecSkinField Field;
	TArray<FMatrix44f> SkinMatrices;
	TArray<FVector> Local;
	TArray<float> Along;
	TArray<int32> Candidates;
};

struct FPoseContext;

namespace MwhSec
{
	/**
	 * The limb fix on an animation pose, in place: for an animation graph's node that runs after the body's animation
	 * (and after the helper joints, whose share of the trunk's skin it reads). True when the pose was changed: the arm's
	 * helper joints (twists, correctives) are then those of the pose before, and RigLogic is to be evaluated again on it.
	 * Solver: the caller's (it keeps the scratch memory from frame to frame; one per animation instance); what it found is its GetArms.
	 */
	MWHSECONDARY_API bool FixLimbs(FPoseContext& Output, const FMwhSecLimbFixData& Data, const FMwhSecLimbFixSettings& Settings, FMwhSecLimbFix& Solver);
}

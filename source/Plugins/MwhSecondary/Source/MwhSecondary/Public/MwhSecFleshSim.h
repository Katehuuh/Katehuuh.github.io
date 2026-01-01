#pragma once

#include "CoreMinimal.h"
#include "MwhSecContact.h"

class UMwhSecFleshAsset;

/** A capsule on a bone, in the body's rest pose (component space): what the solver gets when a rest shape is set */
struct FMwhSecRestCapsule
{
	/** The slot (in the pose's skin matrices) of the bone the capsule follows; INDEX_NONE: the capsule is not used */
	int32 BoneSlot = INDEX_NONE;
	FVector3f A = FVector3f::ZeroVector;
	FVector3f B = FVector3f::ZeroVector;
	float RadiusA = 0.f;
	float RadiusB = 0.f;
	/** A ball's outward way at its foremost point (the way the surface it was fitted to faces; zero for the other fits) */
	FVector3f Facing = FVector3f::ZeroVector;
};

/**
 * The body's rest state as the flesh layer needs it: given whenever the body's shape, reference pose or skin weights
 * change (a body slider, a new body). Everything is in the mesh's rest pose, component space, centimetres.
 */
struct MWHSECONDARY_API FMwhSecFleshRest
{
	/** Per handle of the asset */
	TArray<FVector3f> HandlePositions;
	TArray<FVector3f> HandleNormals;
	/** The asset's regions' rim vertices, one region after the other */
	TArray<FVector3f> RimPositions;
	/** The handles' skin weights: per handle the first of its influences (handles + 1 entries), then per influence a slot
	 *  of the pose's skin matrices and a weight (a handle's weights sum to 1) */
	TArray<int32> InfluenceOffsets;
	TArray<uint16> InfluenceSlots;
	TArray<float> InfluenceWeights;
	/** Per collider of the asset */
	TArray<FMwhSecRestCapsule> Capsules;
	/** The trunk's skin and the arms' as points (none: the tissue meets the colliders only) */
	TSharedPtr<const FMwhSecContactRest, ESPMode::ThreadSafe> Contact;
};

/** What the solver is told of a frame */
struct MWHSECONDARY_API FMwhSecFleshPose
{
	/** Per slot: the bone's reference-pose inverse times its component-space transform, as the mesh is skinned */
	TArray<FMatrix44f> SkinMatrices;
	FTransform ComponentToWorld = FTransform::Identity;
	/** The frame's time in seconds */
	float DeltaTime = 1.f / 60.f;
	/** World gravity in cm/s2 */
	FVector3f Gravity = FVector3f(0.f, 0.f, -981.f);
};

/** What the solver is told of a frame besides the pose (the tissue's settled numbers are constants of MwhSecFleshSim.cpp) */
struct MWHSECONDARY_API FMwhSecFleshSettings
{
	/** Scales every region's tissue depth (1: as measured on the body) */
	float Softness = 1.f;
	/** The component moved further than this in a frame: a teleport, not felt (cm) */
	float TeleportDistance = 300.f;
	/**
	 * How much faster than real time the clip the skin follows plays (its play rate; 1 and under: as authored). A body's speeds go with it and its accelerations with
	 * its square, so the solver's two jump limits do too: a run at three times the rate is no pose that was set.
	 */
	float TimeScale = 1.f;
	/**
	 * The host knows a pose was just set (a clip started or restarted: UMwhSecondaryComponent::NotePoseSet): in these frames an acceleration above the jump limit
	 * as it is for a clip played at its authored rate is a pose that was set, whatever the play rate, which the limits go with and which can hide the start of a fast clip.
	 */
	bool bPoseSet = false;
	/** The arms' and hands' skin against the trunk's (FMwhSecContactRest): the skin under a limb point goes down to it, by the handles about it */
	bool bLimbContacts = true;
	/** Which parts of an arm press the skin: bit 0 the upper arm, 1 the forearm, 2 the hand */
	uint8 LimbParts = 0x7;
	/** The deepest a limb presses the skin in (cm; 0: as deep as the limb goes): a hand on the tissue dents it a little */
	float LimbMaxDent = 0.f;
	/**
	 * What a contact moves goes with it, and no further. Under a limb point a handle goes down its own skin's normal, no faster than a contact pushes, no lower
	 * under its own skin than the point is under the skin, and once on the point inward no faster than the point does. A handle a collider pushed leaves the
	 * collider no faster than the collider's own surface moves. (The speed a press gave the tissue was its own to go on with: it swung on by that speed over
	 * its own frequency, centimetres on a heavy belly, and back out through the hand.) False: the earlier rule
	 */
	bool bContactsHold = true;
	/** Within the frames the host names a pose as set (bPoseSet), a cut of the pose this small is that pose too (false: only one over the jump limits) */
	bool bSmallPoseCuts = true;
	/** 0 the solver, 1 no displacement (targets only), 2 an analytic wave on the handles (a test of the feed) */
	int32 Mode = 0;
	/** Gather what a debug view shows of the frame: the handles a collider pushed and the limb points that press (GetDebugContacts, GetDebugLimbPoints) */
	bool bDebug = false;
};

/** What a frame's solve reports */
struct MWHSECONDARY_API FMwhSecFleshStats
{
	int32 Handles = 0;
	int32 SubSteps = 0;
	int32 Iterations = 0;
	int32 Contacts = 0;
	/** Limb points that pressed the skin in on the last sub-step, and the deepest of them (cm under the skin as the body's shape has it) */
	int32 LimbContacts = 0;
	float LimbDepth = 0.f;
	int32 PoseJumps = 0;
	/** The largest and the mean displacement of a handle at the end of the frame (cm) */
	float MaxDisplacement = 0.f;
	float MeanDisplacement = 0.f;
	/** The largest speed of a handle relative to the skin (cm/s) */
	float MaxSpeed = 0.f;
	/** The tracked points' own motion this frame (cm/s, cm/s2): what the jump thresholds are compared with */
	float MotionSpeed = 0.f;
	float MotionAcceleration = 0.f;
	/** The handle whose skin moved fastest */
	int32 MotionHandle = INDEX_NONE;
	float SolveMs = 0.f;
};

/** A region's numbers on the body at hand (for logs and tests) */
struct MWHSECONDARY_API FMwhSecRegionState
{
	FName Name;
	/** The rim's RMS radius (cm) and the region's bulge (largest protrusion over the rim's size) */
	float Size = 0.f;
	float Bulge = 0.f;
	/** The deepest handle (cm), the region's lowest own frequency (Hz), the region's mass (g) */
	float MaxDepth = 0.f;
	float Frequency = 0.f;
	float Mass = 0.f;
	/** At the end of the last frame: the largest displacement (cm) and the displacement of its deepest handle (component space, cm) */
	float MaxDisplacement = 0.f;
	FVector3f ApexDisplacement = FVector3f::ZeroVector;
	/** ... the fastest a handle moves against its skin (cm/s), and the largest share of the farthest it may go that a handle is at (1: at the limit) */
	float MaxSpeed = 0.f;
	float LimitShare = 0.f;
};

/**
 * The flesh layer for one body: handles on the soft regions, held to the skinned body by the tissue under them.
 *
 * No component and no engine objects: skin matrices in, each handle's displacement out (in the mesh's bind space, the
 * space morph deltas are in). Every call is made from one thread at a time; Step is meant for a worker.
 *
 * The model (Docs/SECONDARY_MOTION.md, 5.1): a handle is a column of tissue of some depth d under a patch of skin of
 * area a: mass rho a d, held against shear by G a / d and to its neighbours by G d. Depth is read from the body's rest
 * shape: how far the region stands out over a film stretched across its rim.
 *
 * The tissue is simulated in the skin's own frame: its state is each handle's displacement from its skinned point and
 * the velocity of that displacement. What moves it is the skin's acceleration (felt through a low-pass filter: a motion
 * sampled once a frame says nothing true about its acceleration above a few hertz), gravity's change against the rest
 * pose, and contacts. A still body has zero displacement in every pose, at every frame rate.
 */
class MWHSECONDARY_API FMwhSecFleshSim
{
public:
	FMwhSecFleshSim();
	~FMwhSecFleshSim();

	/** Takes the asset's topology; no body yet */
	void Init(const UMwhSecFleshAsset& Asset);

	/**
	 * The body's rest state. The first call makes the body; a later one is a change of shape: the handles keep their
	 * displacement and velocity against the skin, nothing is felt as motion.
	 */
	void SetRest(FMwhSecFleshRest&& Rest);

	/** A host's own knowledge of a region (more or less soft than its shape says): scales the depth read from the shape */
	void SetRegionSoftness(FName Region, float Scale);

	/** The handles at their targets, no velocity, on the next step */
	void Reset() { bReset = true; }

	/** One frame */
	void Step(const FMwhSecFleshPose& Pose, const FMwhSecFleshSettings& Settings);

	/** Per handle, the displacement in bind space after the last step: what the morph weights are */
	TConstArrayView<FVector3f> GetBindDisplacements() const { return BindDisplacements; }
	/** Per handle, in component space after the last step: where the skinned handle is, and how far the tissue is from it */
	TConstArrayView<FVector3f> GetTargets() const { return Targets; }
	TConstArrayView<FVector3f> GetDisplacements() const { return Displacements; }
	/** Per handle, the skin's normal in component space after the last step */
	TConstArrayView<FVector3f> GetNormals() const { return Normals; }
	/** The colliders in component space after the last step (two points and two radii each) */
	struct FCapsule
	{
		FVector3f A, B;
		float RadiusA, RadiusB;
		bool bValid;
	};
	TConstArrayView<FCapsule> GetCapsules() const { return Capsules; }

	/** The pairs of neighbouring handles the tissue holds together */
	TConstArrayView<FIntPoint> GetEdges() const { return Edges; }
	/** With FMwhSecFleshSettings::bDebug, after a step: the handles a collider pushed on its last sub-step (X: the handle, Y: the collider), and the
	 *  limb points that pressed the skin (component space) */
	TConstArrayView<FIntPoint> GetDebugContacts() const { return DebugContacts; }
	TConstArrayView<FVector3f> GetDebugLimbPoints() const { return DebugLimbPoints; }

	TConstArrayView<float> GetDepths() const { return Depth; }
	/** Per handle, the farthest the tissue goes from its skin (cm) */
	TConstArrayView<float> GetLimits() const { return Limit; }
	const FMwhSecFleshStats& GetStats() const { return Stats; }
	TArray<FMwhSecRegionState> GetRegionStates() const;
	/** A region by its name (INDEX_NONE: none), and the displacement of its deepest handle after the last step (component space, cm) */
	int32 FindRegion(FName Name) const;
	FVector3f GetApexDisplacement(int32 Region) const;
	/** ... and how fast that handle moves against its skin (component space, cm/s) */
	FVector3f GetApexVelocity(int32 Region) const;
	int32 GetNumHandles() const { return NumHandles; }

private:
	struct FRegion
	{
		FName Name;
		int32 First = 0;
		int32 Num = 0;
		int32 RimFirst = 0;
		int32 RimNum = 0;
		float ShearModulus = 2500.f;
		float DampingRatio = 0.4f;
		float StrainLimit = 0.6f;
		float SkinLimit = 0.33f;
		float KneeShare = 0.45f;
		float KneeGain = 12.f;
		float VolumeStiffness = 3.f;
		float BaseDepth = 1.f;
		float LeanBulge = 0.3f;
		float DepthGain = 1.f;
		float ReferenceSize = 1.f;
		float Softness = 1.f;
		TArray<float> Film;
		/** Which colliders the region's handles meet */
		TBitArray<> Collides;
		// on the body at hand
		float Size = 0.f;
		float Bulge = 0.f;
		/** The region's lowest own frequency, rad/s (Rayleigh's quotient with the depth profile as the shape) */
		float Frequency = 0.f;
		/** Compliance of the volume constraint, and its multiplier within a sub-step */
		float VolumeCompliance = 0.f;
		float VolumeLambda = 0.f;
		/** The handle with the deepest tissue */
		int32 Deepest = INDEX_NONE;
	};

	void UpdateBody();
	void SkinHandles(const FMwhSecFleshPose& Pose, TArray<FVector3f>& OutTargets, TArray<FMatrix44f>& OutBlend) const;
	void PlaceCapsules(const FMwhSecFleshPose& Pose, TArray<FCapsule>& Out) const;
	int32 SolveContacts(float Alpha, float PreviousAlpha, float MaxPush, float H, bool bHold, TConstArrayView<FVector3f> Start);
	void GatherLimbContacts(const FMwhSecFleshPose& Pose, const FMwhSecFleshSettings& Settings);
	void StartLimbStep(const FMwhSecFleshSettings& Settings, float Alpha, float PreviousAlpha);
	int32 SolveLimbContacts(const FMwhSecFleshSettings& Settings, float MaxStep);
	void EndLimbStep(float H);
	void WriteOutput();

	int32 NumHandles = 0;
	TArray<FRegion> Regions;
	TArray<int32> HandleRegion;
	TArray<float> ReferenceArea;
	TArray<FIntPoint> Edges;
	int32 NumColliders = 0;

	// the body at rest
	bool bHasRest = false;
	/** The rest shape changed since the last step: that step puts the handles where they were against the skin */
	bool bRebase = false;
	float GlobalSoftness = 1.f;
	FMwhSecFleshRest Rest;
	// per handle, from the rest shape
	TArray<float> Depth;
	TArray<float> Area;
	TArray<float> Mass;
	TArray<float> InvMass;
	TArray<float> Stiffness;
	TArray<float> Omega;
	TArray<float> Damping;
	/** Where the skin's stiff range begins, how many times as stiff as the tissue it is, and the farthest a handle goes */
	TArray<float> Knee;
	TArray<float> KneeGain;
	TArray<float> Limit;
	TArray<float> EdgeStiffness;
	/** Per pair of neighbouring handles: their distance at rest (cm) */
	TArray<float> EdgeLength;
	/** Per handle and collider: the handle's distance from the capsule's axis at rest (a contact never pushes a handle
	 *  further out than it is at rest: skin that lies against a limb in the rest pose is not a contact) */
	TArray<float> RestDistance;

	// The tissue's state between frames, in bind space (it turns with the skin): displacement, and its velocity
	bool bHasState = false;
	bool bReset = true;
	TArray<FVector3f> BindDisplacements;
	TArray<FVector3f> BindVelocities;
	// the frame, component space
	TArray<FVector3f> Displacements;
	TArray<FVector3f> Velocities;
	TArray<FVector3f> Positions;
	TArray<FVector3f> Targets;
	TArray<FVector3f> PreviousTargets;
	TArray<FVector3f> Normals;
	TArray<FMatrix44f> Blend;
	TArray<FCapsule> Capsules;
	TArray<FCapsule> PreviousCapsules;
	// The skin's motion: how many earlier frames are known (two give an acceleration), its velocity in component space and
	// in the world, and the filtered acceleration (component space)
	int32 HistoryFrames = 0;
	TArray<FVector> PreviousWorldTargets;
	TArray<FVector3f> SkinVelocities;
	TArray<FVector3f> SkinWorldVelocities;
	TArray<FVector3f> ForcingStage;
	TArray<FVector3f> Forcing;
	// the acceleration of a frame that was above the jump acceleration, held back until the next frame says whether it was undone (a pose that was set)
	bool bHeld = false;
	/** ... the acceleration it was held back for being over, and the speed a spike is at least */
	float HeldLimit = 0.f;
	float HeldSpike = 0.f;
	TArray<FVector3f> HeldAcceleration;
	TArray<FVector3f> ThisAcceleration;
	// ... and per handle its speed in that frame and in the one before it, and the same for the frame being solved
	TArray<float> HeldSpeed, HeldSpeedBefore, ThisSpeed, ThisSpeedBefore;
	FTransform PreviousComponentToWorld = FTransform::Identity;
	float PreviousDeltaTime = 0.f;
	float Time = 0.f;

	FMwhSecFleshStats Stats;
	int32 TotalPoseJumps = 0;
	// scratch
	TArray<FVector3f> Acceleration;
	TArray<FVector3f> StepTargets;
	TArray<FVector3f> StepStart;
	TArray<FVector3f> DisplacementStart;
	TArray<FVector3f> TetherLambda;
	/** Per handle a collider pushed in the sub-step: the way of the push, and the collider's own speed that way (cm/s); zero: not pushed */
	TArray<FVector3f> PushWay;
	TArray<float> PushSpeed;
	TArray<float> KneeLambda;
	TArray<FVector3f> EdgeLambda;

	// The arms' skin against the trunk's: a limb point near the skin, the skin's normal there, the handles that move the
	// skin there (LimbWeights), and its distance from the skin as the body's shape has it, now and a frame ago
	struct FLimbContact
	{
		FVector3f Normal;
		int32 FirstWeight;
		int32 NumWeights;
		float Distance;
		float Previous;
		/** How high over the skin as the body's shape has it the skin under the point may be in this sub-step, and might at the sub-step's start (cm) */
		float Target;
		float TargetStart;
	};
	FMwhSecSkinField Field;
	TArray<FLimbContact> LimbContacts;
	TArray<TPair<int32, float>> LimbWeights;
	TArray<float> LimbDistance;
	TArray<float> PreviousLimbDistance;
	/** Per handle: how far the limb points pushed it in the sub-step so far (cm, negative) */
	TArray<float> LimbPushed;
	TArray<int32> FieldCandidates;
	bool bDebug = false;
	TArray<FIntPoint> DebugContacts;
	TArray<FVector3f> DebugLimbPoints;
};

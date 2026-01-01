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
	/**
	 * Per handle: how much the body's volume grows per centimetre the handle goes, as the field in use draws it on this body (cm2, bind space; the first-order
	 * change: over the field's triangles a third of each one's outward area vector to each corner, by the corner's weight of the handle and less what its
	 * normal share takes out). Empty: the regions are drawn as solved (FMwhSecFleshSim::DrawVolume)
	 */
	TArray<FVector3f> VolumeGradient;
	/**
	 * The film's point under a handle in any pose, for the regions that ask for it (FMwhSecFleshRegion::PoseVolume; empty: none does). The film's point is the
	 * rim's points by the handle's row of film weights, and a rim point in a pose is its rest point through its bones' matrices by its skin weights. Summed
	 * per bone beforehand, that is one weighted point per bone of the rim: per handle the first of its entries (handles + 1 entries; a handle of a region
	 * that does not ask has none), then per entry a slot of the pose's skin matrices and the point (xyz: rest positions by weight, w: the weights' sum)
	 */
	TArray<int32> FilmOffsets;
	TArray<uint16> FilmSlots;
	TArray<FVector4f> FilmPoints;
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
	/** 0 the solver, 1 no displacement (targets only), 2 an analytic wave on the handles (a test of the feed), 3 to 5: every handle 3 cm along the body's X, Y or Z
	 *  (a test of what the mesh shows of a displacement) */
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
	/** The deepest handle (cm), the region's lowest own frequency (Hz: the lowest mode of its handles, the bounce along gravity), the region's mass (g) */
	float MaxDepth = 0.f;
	float Frequency = 0.f;
	float Mass = 0.f;
	/** The frequency the region sways at across gravity (Hz; FMwhSecFleshRegion::Sway: Frequency where the region does not hang) */
	float SwayFrequency = 0.f;
	/** The lift of slow motion in the last frame (FMwhSecFleshRegion::Lift): the gain on the slow part of the body's push (1: none), that part's level
	 *  as it is held (cm/s2), and the push under which it is lifted on the body at hand (cm/s2; 0: the region is not lifted) */
	float Lift = 1.f;
	float LiftLevel = 0.f;
	float LiftWant = 0.f;
	/** What stands out over the film across the rim on the body at hand, measured on its mesh (cm3: a breast's own volume), and the farthest a handle of the region may go (cm) */
	float Volume = 0.f;
	float MaxLimit = 0.f;
	/** At the end of the last frame: the largest displacement (cm) and the displacement of its deepest handle (component space, cm) */
	float MaxDisplacement = 0.f;
	FVector3f ApexDisplacement = FVector3f::ZeroVector;
	/** ... the fastest a handle moves against its skin (cm/s), and the largest share of the farthest it may go that a handle is at (1: at the limit) */
	float MaxSpeed = 0.f;
	float LimitShare = 0.f;
	/** ... and how much the region's volume differs from its own (a share of Volume; positive: swollen) */
	float VolumeChange = 0.f;
	/**
	 * The volume step of the last frame (FMwhSecFleshRegion::Neck): how far the region's flank went out along its normals to keep the drawn volume (cm;
	 * negative: in), and the drawn volume's first-order change before the step and after it (shares of Volume; all 0: the region has no such step)
	 */
	float NeckMove = 0.f;
	float DrawnVolumeBefore = 0.f;
	float DrawnVolumeChange = 0.f;
	/** How far the region is asked to stand out for the height its pose took (FMwhSecFleshRegion::PoseVolume; cm as a mean over its skin, 0: not asked) */
	float PoseBulge = 0.f;
};

/** What a host knows of a region that its shape does not say (FMwhSecFleshSim::SetRegionSoftnesses) */
struct FMwhSecRegionHold
{
	FName Region;
	/** More or less soft than the shape says (1: as measured; under 1: held by what is worn, or by underwear printed on the skin) */
	float Softness = 1.f;
	/** A garment lies on the region: how far its skin may go out into the cloth is limited (NeckOutCloth). Underwear printed on the skin is no garment */
	bool bCovered = false;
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

	/** A host's own knowledge of a region (more or less soft than its shape says): scales the depth read from the shape. No garment lies on it (FMwhSecRegionHold) */
	void SetRegionSoftness(FName Region, float Scale);
	/** ... of several regions at once: the body is made anew once for all of them */
	void SetRegionSoftnesses(TConstArrayView<FMwhSecRegionHold> Holds);

	/**
	 * A tissue number of the regions whose name starts with the text, set over the asset's (tuning and A/B tests on one page: mwh.Sec.Tune). Parameters:
	 * shear_modulus, damping, strain_limit, skin_limit, knee, knee_gain, volume, base_depth, lean_bulge, depth_gain, depth_exponent, reference_depth, flat_bulge, full_bulge,
	 * flat_stiffening, up_limit, gravity_gain, limit_floor, coherence, sway, sway_bulge, sway_damping, sway_room, lift, lift_room. The name "solver": the solver's own
	 * numbers of the lift of slow motion, the same for every region: lift_cutoff, lift_level_cutoff, lift_power, lift_attack, lift_release, lift_floor, lift_ceiling.
	 * Cycle 8, the volume step (FMwhSecFleshRegion::Neck): neck, neck_from, neck_to; the fold of the trunk (FMwhSecFleshRegion::PoseVolume): pose_volume;
	 * "solver": lift_firm_from, lift_firm_most, lift_firm_gain, lift_fade_from, lift_fade_to, lift_firm_wait (the lift of firm regions), neck_out_cloth,
	 * neck_out_held (the volume step's limits: NeckOutCloth).
	 * False: no such region or parameter
	 */
	bool TuneRegions(const FString& NameStart, const FString& Parameter, float Value);

	/** The handles at their targets, no velocity, on the next step */
	void Reset() { bReset = true; }

	/** One frame */
	void Step(const FMwhSecFleshPose& Pose, const FMwhSecFleshSettings& Settings);

	/** Per handle, the displacement in bind space after the last step: what the morph weights are */
	TConstArrayView<FVector3f> GetBindDisplacements() const { return BindDisplacements; }
	/**
	 * Per handle, what the body is DRAWN with after the last step (bind space): the solver's displacements and, on the regions that keep their volume
	 * (FMwhSecFleshRegion::Neck), the flank's way in or out. Whatever asks where the skin is reads these; the solver's own state is GetBindDisplacements
	 */
	TConstArrayView<FVector3f> GetDrawnBindDisplacements() const { return DrawnBind.Num() == BindDisplacements.Num() ? DrawnBind : BindDisplacements; }
	/** Per handle, how fast its displacement changes in bind space after the last step (cm/s): what takes the drawn skin a frame on (the hair's skin spheres) */
	TConstArrayView<FVector3f> GetBindVelocities() const { return BindVelocities; }
	/** Per handle: the body's volume per centimetre of its way as drawn (cm2, bind space; empty: none), and how much of the flank's way it takes (0: none, the apex) */
	TConstArrayView<FVector3f> GetVolumeGradient() const { return Rest.VolumeGradient; }
	TConstArrayView<float> GetFlanks() const { return Flank; }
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
		float DepthExponent = 1.f;
		float ReferenceDepth = 4.f;
		float FlatBulge = 0.f;
		float FullBulge = 0.f;
		float FlatStiffening = 1.f;
		float UpLimit = 1.f;
		float GravityGain = 1.f;
		float LimitFloor = 0.f;
		float Coherence = 0.f;
		/** Across gravity the region's own frequency is this share of what it is along it (FMwhSecFleshRegion::Sway), wholly from SwayBulge on */
		float Sway = 1.f;
		float SwayBulge = 0.f;
		/** The sway's damping ratio (0: DampingRatio) */
		float SwayDamping = 0.f;
		/** How many times as far a hanging handle goes across gravity as along it before the knee and the limit (FMwhSecFleshRegion::SwayRoom) */
		float SwayRoom = 1.f;
		/** The lift of slow motion: the largest gain (1: none) and the share of the region's room quiet motion is lifted towards (FMwhSecFleshRegion::Lift, LiftRoom) */
		float Lift = 1.f;
		float LiftRoom = 0.f;
		/** How much of the region hangs in its skin on the body at hand (0: a layer on what is under it, 1: a mass that hangs) */
		float Hangs = 1.f;
		/** How many times as stiff the region is for being flat (FMwhSecFleshRegion::FlatStiffening), on the body at hand */
		float Stiffening = 1.f;
		float ReferenceSize = 1.f;
		float Softness = 1.f;
		/** A garment lies on the region (FMwhSecRegionHold::bCovered) */
		bool bCovered = false;
		TArray<float> Film;
		/** Which colliders the region's handles meet */
		TBitArray<> Collides;
		// on the body at hand
		float Size = 0.f;
		float Bulge = 0.f;
		/** What stands out over the film across the rim (cm3) */
		float Volume = 0.f;
		/** The region's lowest own frequency, rad/s, along gravity and across it (LowestMode; the same where the region does not hang) */
		float Frequency = 0.f;
		float SwayFrequency = 0.f;
		/** The lift of slow motion on the body at hand: the push under which the slow part is lifted (cm/s2; 0: not lifted), that part's level as held, the gain of the last frame */
		float LiftWant = 0.f;
		float LiftLevel = 0.f;
		float LiftGain = 1.f;
		/** ... the same push held only shortly (what the lift's floor is read from: motion that is there now) */
		float LiftNow = 0.f;
		/** ... and the push at the region's deepest handle in the band its level is read in (cm/s2, the body's space) */
		FVector3f LiftBand = FVector3f::ZeroVector;
		/** Compliance of the volume constraint, and its multiplier within a sub-step */
		float VolumeCompliance = 0.f;
		float VolumeLambda = 0.f;
		/** The handle with the deepest tissue */
		int32 Deepest = INDEX_NONE;
		/** The lift of a firm region (UpdateFirmLift): how many times LiftFirmFrom its sway is fast (1: not firm, lifted as before), and the higher push it is lifted towards (cm/s2) */
		float LiftFirm = 1.f;
		float LiftWantFirm = 0.f;
		/** ... and for how long its motion has been slow (s; FeelSlowTime): the firm part comes in once that is LiftFirmWait */
		float LiftSlowTime = 0.f;
		/** The volume step (FMwhSecFleshRegion::Neck; DrawVolume): the share taken back, and where on the region's profile the flank ends (shares of its largest protrusion) */
		float Neck = 0.f;
		float NeckFrom = 0.7f;
		float NeckTo = 1.f;
		/** ... on the body at hand: the largest the flank's way can be (cm), and the last frame's way and first-order volume change before and after (cm3) */
		float NeckLimit = 0.f;
		float NeckMove = 0.f;
		float DrawnBefore = 0.f;
		float DrawnAfter = 0.f;
		/**
		 * The fold of the trunk (FMwhSecFleshRegion::PoseVolume; FeelPoseVolume): the share, the region's skin on the body at hand (the sum of its handles'
		 * areas, cm2; 0: its film cannot be followed), and how far it is asked to stand out now as a mean over that skin (cm)
		 */
		float PoseVolume = 0.f;
		float PoseArea = 0.f;
		float PoseBulge = 0.f;
	};

	void UpdateBody();
	/** The volume step's part of UpdateBody: each handle's share of the flank's way, from its protrusion (Protrusion: the region's handles') */
	void UpdateFlank(FRegion& Region, TConstArrayView<float> Protrusion);
	/** After WriteOutput: what the body is drawn with (DrawnBind), the regions that keep their volume with their flank in or out. FrameTime: the frame's seconds */
	void DrawVolume(float FrameTime, const FMwhSecFleshSettings& Settings);
	/** The lift of slow motion for a firm region (cycle 8): its part of UpdateBody (after LiftWant and the sway's frequency), and the gain on the slow push at the region's level now */
	void UpdateFirmLift(FRegion& Region);
	float FirmLiftGain(const FRegion& Region) const;
	/** Per frame, before the gain: how long the region has been in slow motion (FRegion::LiftSlowTime) */
	void FeelSlowTime(FRegion& Region, float FrameTime) const;
	/**
	 * The fold of the trunk (cycle 8, FMwhSecFleshRegion::PoseVolume): its part of UpdateBody, and per frame, once the handles are skinned, how far each region
	 * that asks is to stand out (FRegion::PoseBulge), which the volume constraint of the solve then holds it to. bStart: the tissue starts anew in this frame
	 */
	void UpdatePoseVolume(FRegion& Region);
	void FeelPoseVolume(const FMwhSecFleshPose& Pose, float FrameTime, bool bStart);
	/**
	 * ... its numbers (TuneRegions "solver": lift_firm_from, lift_firm_most, lift_firm_gain, lift_fade_from, lift_fade_to): a region whose sway is faster than
	 * LiftFirmFrom (Hz) is lifted towards a push that many times LiftCeiling (LiftFirmMost times at most; 1: no region is firm, the lift of cycle 7a), with a
	 * gain of that many times its own largest (LiftFirmGain at most), and this extra lift fades out between the levels LiftFadeFrom and LiftFadeTo (cm/s2),
	 * under the Walk's
	 */
	float LiftFirmFrom = 2.5f;
	float LiftFirmMost = 2.2f;
	float LiftFirmGain = 12.f;
	float LiftFadeFrom = 150.f;
	float LiftFadeTo = 330.f;
	/**
	 * ... and it acts only in motion that has been slow for a while (lift_firm_wait, s: nothing until then, whole from twice it; 0: at once). A clip that begins, a
	 * Walk too, passes through the slow levels on its way up (13 to 19 frames): lifted there, its first step threw the seat a third farther than cycle 7a did
	 */
	float LiftFirmWait = 0.3f;
	/**
	 * How far the volume step's flank goes out at most (cm; 0: no limit of its own, tuning "solver": neck_out_cloth, neck_out_held): in a region a garment lies on
	 * (cloth lies on the skin), and in one that is only held firmer (underwear printed on the skin: nothing lies on it)
	 */
	float NeckOutCloth = 0.3f;
	float NeckOutHeld = 0.f;
	/**
	 * The lowest own frequency (rad/s) of a region's handles (Num from First) held to their skin by Tether (per handle) and to each other by Hold (per pair of
	 * Edges). Shape (per handle of the region): the first guess in, the mode out
	 */
	float LowestMode(int32 First, int32 Num, TConstArrayView<float> Tether, TConstArrayView<float> Hold, TArrayView<float> Shape) const;
	void SkinHandles(const FMwhSecFleshPose& Pose, TArray<FVector3f>& OutTargets, TArray<FMatrix44f>& OutBlend) const;
	void PlaceCapsules(const FMwhSecFleshPose& Pose, TArray<FCapsule>& Out) const;
	int32 SolveContacts(float Alpha, float PreviousAlpha, float MaxPush, float H, bool bHold, TConstArrayView<FVector3f> Start);
	void GatherLimbContacts(const FMwhSecFleshPose& Pose, const FMwhSecFleshSettings& Settings);
	void StartLimbStep(const FMwhSecFleshSettings& Settings, float Alpha, float PreviousAlpha);
	int32 SolveLimbContacts(const FMwhSecFleshSettings& Settings, float MaxStep);
	void EndLimbStep(float H);
	/**
	 * What moves the tissue against its skin in a frame of FrameTime, into Acceleration (in: the skin's own acceleration of the frame, what the jump rule left of it;
	 * out: gravity's change against the rest pose less that acceleration as it is felt, its slow part by the regions' lift), and what a sub-step of H leaves of each
	 * handle's swing (Decay, AcrossDecay). Returns gravity in the body's space
	 */
	FVector3f FeelMotion(const FMwhSecFleshPose& Pose, float FrameTime, float H);
	void WriteOutput();

	int32 NumHandles = 0;
	TArray<FRegion> Regions;
	TArray<int32> HandleRegion;
	TArray<float> ReferenceArea;
	TArray<FIntPoint> Edges;
	/** Per handle the pairs of Edges it is in, one handle after the other (NeighbourOffsets: handles + 1 entries) */
	TArray<int32> NeighbourOffsets;
	TArray<int32> NeighbourEdges;
	int32 NumColliders = 0;
	/** The lift of slow motion: the solver's own numbers (MwhSecFleshSim.cpp, DefaultLiftCutoff and on; TuneRegions "solver") */
	float LiftCutoff, LiftLevelCutoff, LiftPower, LiftAttack, LiftRelease, LiftFloor, LiftCeiling;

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
	/** Per handle: the frequency its swing dies at (rad/s: its region's, or its own column's where that is stiffer) and the damping ratio of it, along gravity and across it */
	TArray<float> DampingFrequency;
	TArray<float> DampingRatio;
	TArray<float> AcrossDampingFrequency;
	TArray<float> AcrossDampingRatio;
	/** Per handle, across gravity (FMwhSecFleshRegion::Sway): the tether's stiffness; the tether's own where the handle does not hang */
	TArray<float> AcrossStiffness;
	/** Per handle: one less the inverse square of its sway room (0: across gravity counts whole towards the knee and the limit) */
	TArray<float> AcrossSlack;
	/** A region sways softer than it bounces */
	bool bAnySway = false;
	/** Where the skin's stiff range begins, how many times as stiff as the tissue it is, and the farthest a handle goes */
	TArray<float> Knee;
	TArray<float> KneeGain;
	TArray<float> Limit;
	TArray<float> EdgeStiffness;
	/** ... and across gravity (FMwhSecFleshRegion::Sway) */
	TArray<float> EdgeAcrossStiffness;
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
	// What is drawn (DrawVolume): never read back by the solve. Per handle its share of the flank's way (UpdateBody), and how much a limb holds it (0 to 1, eased)
	TArray<FVector3f> DrawnBind;
	TArray<float> Flank;
	TArray<float> Touch;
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
	/** ... and its slow part (one more pole, at LiftCutoff): what the lift of slow motion lifts */
	TArray<FVector3f> SlowForcing;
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
	/** Per handle: what is left of its velocity after a sub-step of the frame's length, along gravity and across it */
	TArray<float> Decay;
	TArray<float> AcrossDecay;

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

#pragma once

#include "CoreMinimal.h"
#include "MwhHairStyle.h"

class UMwhHairSimAsset;
class UPhysicsAsset;
class USkinnedAsset;

/** One frame's guides: what the groom's guide-cache input takes */
struct MWHHAIRSIM_API FMwhHairSimFrame
{
	/** Per groom group (empty where the group is not simulated): the guide points in the groom's space */
	TArray<TArray<FVector3f>> Points;
	TArray<FBox> Bounds;
	/** Wall time of the solve (ms) and the node-against-body contacts it handled */
	double SolveMs = 0.0;
	int32 Collisions = 0;
	/** The solve's wall time by phase (ms): the skinning, the tasks, the velocity grid's merge, the hand-over */
	static constexpr int32 NumPhases = 4;
	double PhaseMs[NumPhases] = {};
	/** With FMwhHairSimSettings::bProfile: the CPU time of each part, summed over the tasks (FMwhHairSimulation::GetProfile) */
	float ProfileMs[7] = {};
	/** The time the frame's sub-steps simulated (ms): SolveMs over it is what a simulated second costs */
	float SimulatedMs = 0.f;
	/**
	 * How the hair's roots moved this frame in the simulation's space (the mean over the tracked target vertices): their speed
	 * (m/s), the change of their velocity since the frame before (m/s2), and whether the frame was taken as a pose jump
	 */
	float MotionSpeed = 0.f;
	float MotionAcceleration = 0.f;
	bool bPoseJump = false;
	/** Points that were no number or had left the point before them (put back on its line at their rest length), and the first of them */
	int32 BadPoints = 0;
	/** Strands with an edge of more than twice its rest length after the frame, and strands laid anew in it (FMwhHairSimSettings::MendAfter) */
	int32 Caught = 0;
	int32 Laid = 0;
	/** Strands that hung far off their groomed place for long and are coming home (FMwhHairStyle::bHome) */
	int32 Home = 0;
	FString FirstBad;
};

/**
 * A collision capsule the host places itself every frame, besides the physics asset's bodies: what that asset does not
 * cover and what depends on the character at hand (the upper arms and the trunk of the body under the head, a garment).
 */
struct FMwhHairSimCapsule
{
	/** Where it is now, in the target mesh's component space: its axis is the Z axis, its middle the origin */
	FTransform Place = FTransform::Identity;
	/** Where it is when the groom is at rest (the target mesh in its reference pose) */
	FTransform RestPlace = FTransform::Identity;
	float Radius = 0.f;
	/** The length of its axis (0: a sphere) */
	float Length = 0.f;
	/**
	 * The surface of the body's skin (a host's spheres on it): a node that rests inside it keeps no depth there (RestDepth is for a collider that is
	 * only near the skin), so a hair that was groomed on another body comes out of this one instead of lying in it
	 */
	bool bSkin = false;
	/** The trunk's skin: hair that was groomed lying on it has a share of its groomed place carried by this body, as it moves and turns (FMwhHairStyle::Chest) */
	bool bCarries = false;
	/**
	 * How deep a node may rest inside it, in cm (bSkin: 0). Below 0: 1 cm. A node that rests nearer to a body than the group's collision
	 * radius keeps that distance (the groom solver's rule: hair stays on the shoulders it was shaped on); the host's capsules follow the
	 * character at hand, which the groom was not shaped on: for them the rule holds down to this depth only, and hair that would rest
	 * deeper inside is moved out.
	 */
	float RestDepth = -1.f;
	/** What a debug view calls it */
	FName Name;
};

/** Developer settings of a simulation (0: the groom asset's value) */
struct MWHHAIRSIM_API FMwhHairSimSettings
{
	int32 SubSteps = 0;
	int32 Iterations = 0;
	/** Cheaper settings (the quality ladder's; 0: no limit): a group with more iterations than MaxIterations runs that many */
	int32 MaxIterations = 0;
	/**
	 * Longer sub-steps (1: the groom solver's, whose clock runs sub-steps of 1 / (24 SubSteps) s, as many as fit in the frame): the
	 * time that clock gives a frame's sub-steps is run in that many times fewer, equal ones. It is the same share of a frame at every
	 * frame rate, which is why the quality ladder uses it.
	 */
	float StepScale = 1.f;
	/**
	 * The order of the edges within an iteration (the springs solver). False: the groom solver's, made for a GPU (even edges,
	 * then odd ones, against the frames of the iteration before). True: from the root to the tip, each edge against the
	 * edges before it as the iteration has just left them. Both orders go to the same solution of a sub-step; the second
	 * gets near it in fewer iterations, which is what lets MaxIterations be small.
	 */
	bool bSweep = false;
	/** 0: the solver. 1: the kinematic pose only (every node where the head puts it). 2: an analytic wave on it (feed test). */
	int32 Mode = 0;
	bool bViscosity = true;
	bool bCollision = true;
	/**
	 * The air the groom moves through, besides its asset's own (the Air Velocity setting, which the Creator's grooms leave at zero):
	 * a wind in world space (cm/s) added to it, and a scale on the groups' Air Drag. A character that runs in place has no relative
	 * wind from its own run; the host gives it the one the run would make. (0 and 1: the asset's.)
	 */
	FVector3f ExternalWind = FVector3f::ZeroVector;
	float AirDragScale = 1.f;
	/** Scales on the groups' Bend Stiffness and Bend Damping (1: the asset's) */
	float BendStiffnessScale = 1.f;
	float BendDampingScale = 1.f;
	/** A scale on the groups' Strands Viscosity, the velocity grid's pull (1: the asset's; a strand's pull is at most 1) */
	float ViscosityScale = 1.f;
	/**
	 * The strands' makeup, 0 to 1 (0: every strand of a group as the groom asset sets the group, which is how the Creator's solver runs it).
	 * Each strand's bend stiffness and the velocity grid's pull on it are set from what it is made of: a strand that a motion bends less
	 * than one MakeupLength (cm) long of 0.1 GPa (the asset's unit: the long styles' own) is softened to that (a short style's strands, a
	 * fringe), down to 5 % of its own stiffness (MakeupRodsFloor for the rods solver, which has no gravity preloading); its gravity
	 * preloading grows so that it rests where the asset's strand rests. Where the hair about a strand is sparser than the group's median,
	 * the pull on it is scaled by that density (sparse strays move on their own, the mass swings together). A change restarts the hair
	 * from its groomed shape.
	 */
	float Makeup = 0.f;
	float MakeupLength = 0.f;
	float MakeupRodsFloor = 1.f;
	/**
	 * A groom made for the rods solver (Cosserat rods: Medium Sideswept Fringe) runs on the springs solver instead, as every other groom
	 * does, so it takes the makeup and the gravity preloading that holds a softened strand's groomed shape (the rods solver has none)
	 */
	bool bRodsAsSprings = true;
	/** Measure where the solver's time goes (GetProfile) */
	bool bProfile = false;
	/** Gather what a debug view shows of a frame (GetDebug: which bodies pushed a node, and which nodes) */
	bool bDebug = false;
	/** A node's nearest body is searched through a grid over the hair (false: among every body; the same body either way, at another cost) */
	bool bNearestGrid = true;
	/**
	 * The skin's spheres (FMwhHairSimCapsule::bSkin) come first: a node inside one of them has the nearest of them as its body, whatever body it
	 * is deeper in, and keeps no depth there. Without it the node's body is the one it is deepest in, often a capsule under the skin in which
	 * it keeps a depth of up to RestDepth: the hair then lies in the skin. False: the nearest body of all, and that depth in the skin's spheres too.
	 */
	bool bSkinKeepsOut = true;
	/**
	 * The most a node keeps from one of the host's bodies (the body under the head: its skin spheres and capsules), in cm; under 0: the groom solver's rule
	 * for every body. That rule holds a node as far from its nearest body as it is from the nearest body in the groomed rest shape, the group's collision
	 * radius at most (5 and 10 cm on the long grooms): what keeps the groom's volume about the head it was made on. Under the head it holds hair that
	 * hangs centimetres off the shoulders and the back of a slimmer body at rest that far off them in every pose, as on a body that is not there. The
	 * host's bodies are the skin as it is: hair comes to lie on them. The face's spheres keep each node's own rest distance as before.
	 */
	float HostContact = 0.3f;
	/**
	 * A node that has moved more than half a centimetre since its nearest body was taken takes it again at the next sub-step, from where it is
	 * then (false: once a frame, from where the frame finds the node, as the groom solver does). A node that a hard move slides far within a
	 * frame leaves the side of a small body (a face sphere of 3 cm) and passes into the next one, which it would meet only a frame later, from
	 * inside. Hair that does not move costs nothing more and is solved as before.
	 */
	bool bNearestPerStep = true;
	/**
	 * The hair's rest state (its lengths, the bend that holds the groomed shape against gravity, the distances kept from the head's bodies) is taken from
	 * the head as shaped, in its reference pose. False: in the pose the hair is reset in, as the groom solver does (which resets with the character
	 * at rest): hair put on while a clip bent the head hung centimetres off to one side from then on.
	 */
	bool bRestUpright = true;
	/**
	 * A reset (five frames at the kinematic pose) takes the rest state on its first frame, and again on its last only if the head changed meanwhile (a face
	 * drag), and takes the rest distances to the body under the head only when that body changed. False: all of it on each of the five frames, 5 to 7 times a frame's cost each. (With bRestUpright only: a rest
	 * state taken in the pose of the reset is each frame's own.)
	 */
	bool bResetOnce = true;
	/**
	 * A strand with a part on either side of the neck or a shoulder is held there by the collisions, an edge drawn out between the two. One that has had
	 * an edge of more than twice its rest length and a centimetre for this long (s) is laid along one side from there on; a pose jump lays the
	 * strands it carried into a body at once; and one with a point that is no number starts over from the groomed shape. 0: none of it, they stay until the next reset.
	 */
	float MendAfter = 0.15f;
	/**
	 * When the host's list of capsules changes, one that was another body at its place in the list the frame before (another size, another rest
	 * place) did not move there: it starts where it is. False: it starts from where that other body was, and is swept through the hair within a frame.
	 */
	bool bNewBodiesStill = true;
	/**
	 * Pose jumps are told from the clip's own motion at any play rate and frame rate: a clip played TimeScale times as fast may have that many times
	 * its speeds and the square of it times its accelerations, a jump leads the roots at least 1.5 cm off their way, and the frame after a jump,
	 * which has no velocity before it, is not judged. False: 150 m/s2 whatever plays, the frame after a jump measured against rest (a fast clip was
	 * taken for a chain of jumps, and the hair hung stiff).
	 */
	bool bJumpByRate = true;
	/** How much faster than real time the clip on the character plays (1 and under: 1) */
	float TimeScale = 1.f;
	/** The host set a pose that no motion led to (a clip started), this frame or a few before: a jump is judged as at play rate 1, on every frame */
	bool bPoseSet = false;
	/** How the hair moves beyond the groom solver's own rules (MwhHairStyle.h) */
	FMwhHairStyle Style;
};

/** What a debug view shows of a simulation's last frame (FMwhHairSimulation::GetDebug) */
struct MWHHAIRSIM_API FMwhHairSimDebug
{
	/** A collision body: one of the physics asset's, or one of the host's capsules (after them) */
	struct FBody
	{
		/** The bone of a body of the physics asset, a host's capsule's name */
		FName Name;
		/** 0 a box, 1 a sphere, 2 a capsule along its Z axis */
		uint8 Type = 1;
		/** A box's three sizes; a sphere's radius in X; a capsule's radius in X and its axis' length in Y (cm) */
		FVector3f Extent = FVector3f::ZeroVector;
		/** Where the frame's solve had it at the frame's end, and at its start (the groom's space) */
		FTransform3f Place = FTransform3f::Identity;
		FTransform3f Before = FTransform3f::Identity;
		/** One of the host's; the body's skin itself (FMwhHairSimCapsule::bSkin); one that keeps each node's own rest distance (a rest depth of its own: the
		 *  face's spheres); a body of the physics asset the host's capsules stand in for (out of every node's reach) */
		bool bHost = false;
		bool bSkin = false;
		bool bOwnRest = false;
		bool bOff = false;
		/** How many nodes took it as their nearest body this frame, and (with FMwhHairSimSettings::bDebug) how many times a node was pushed off it:
		 *  every iteration of every sub-step counts */
		int32 Nearest = 0;
		int32 Hits = 0;
		/** How far the solve's place of it is from where its bone is at the time of GetDebug (cm; the bones' own places compared): its lag */
		float Lag = 0.f;
	};
	TArray<FBody> Bodies;
	/** A simulated group: its strands' nodes after the frame, strand by strand (StrandSize each: one behind the root, the root, the others along the
	 *  guide; the groom's space), per node whether a body pushed it this frame (with bDebug), and the frame's sub-steps and iterations */
	struct FGroup
	{
		int32 StrandSize = 0;
		TArray<FVector3f> Nodes;
		/** Per node the body it took as its nearest this frame (an index into Bodies; INDEX_NONE: none, as the two nodes at the root) */
		TArray<int32> Body;
		TArray<uint8> Hit;
		/** Per node the distance it keeps from its nearest body this frame, in cm (with bDebug; under 0: it may lie that deep inside the body) */
		TArray<float> Keeps;
		int32 SubSteps = 0;
		int32 Iterations = 0;
	};
	TArray<FGroup> Groups;
};

/**
 * The simulation of one groom on one target mesh, without any component: it takes the pose of the target mesh's bones and
 * gives the groom's guide points. UMwhHairSimComponent drives one from a groom component; a test can drive one directly.
 *
 * A frame is SetPose (reads the bones; cheap, on the thread that owns the pose) then Solve (the work; on any thread, it
 * spreads over worker tasks). The two must not overlap, and neither may run twice at once.
 */
class MWHHAIRSIM_API FMwhHairSimulation
{
public:
	FMwhHairSimulation();
	~FMwhHairSimulation();
	FMwhHairSimulation(const FMwhHairSimulation&) = delete;
	FMwhHairSimulation& operator=(const FMwhHairSimulation&) = delete;

	/**
	 * Prepares the solver's data. Asset must outlive this object. Physics holds the collision bodies (none: no collision),
	 * LocalBone names the bone whose space the simulation runs in, NumTasks how many tasks at most solve at once (each
	 * keeps a velocity grid of its own per group). False when no group of the asset can be simulated.
	 */
	bool Init(const UMwhHairSimAsset& Asset, const USkinnedAsset& Mesh, const UPhysicsAsset* Physics, FName LocalBone, int32 NumTasks);

	/**
	 * The pose for the next Solve: BoneComponentSpace gives a bone's transform in the mesh component's space by its index in
	 * the mesh's reference skeleton. A local bone that moved more than TeleportDistance since the last pose restarts the
	 * simulation. Returns false (and solves nothing next) when DeltaTime is not positive.
	 */
	bool SetPose(TFunctionRef<FTransform(int32)> BoneComponentSpace, const FTransform& ComponentToWorld, float DeltaTime, float TimeDilation, float TeleportDistance);

	void SetSettings(const FMwhHairSimSettings& InSettings);

	/**
	 * The host's capsules, for the frames from the next SetPose on (kept until given again; their number and sizes may
	 * change from frame to frame: a capsule keeps its place in the list while it exists). To be called where SetPose is.
	 */
	void SetCapsules(TConstArrayView<FMwhHairSimCapsule> Capsules);

	/**
	 * The physics asset's bodies on these bones are left out while the host gives capsules: the host's capsules stand in
	 * for them (the asset's shoulders and chest are those of the body it was made on, the host's those of the body at hand).
	 */
	void SetReplacedBones(TConstArrayView<FName> Bones);

	/** Runs the frame of the last pose */
	void Solve(FMwhHairSimFrame& Out);

	/** Restarts from the kinematic pose on the next frames */
	void Reset();

	/**
	 * The target mesh's own rest shape, where it differs from the one the asset was built with (a sculpted face): its LOD 0
	 * positions indexed as its vertex buffer. Empty: back to the asset's.
	 */
	void SetTargetRestPositions(TConstArrayView<FVector3f> Lod0Positions);

	/** The target mesh's inverse reference matrices, read again (the joints of a sculpted mesh moved with its shape) */
	void SetTargetReferencePose(const USkinnedAsset& Mesh);

	/**
	 * The inverse component-space reference matrices the target is skinned with, indexed by the mesh's bones: a mesh
	 * component's reference pose override (USkinnedMeshComponent::SetRefPoseOverride), which the GPU skins with instead of
	 * the asset's. The tracked vertices are skinned with these, so the roots follow the skin as drawn.
	 */
	void SetTargetReferencePose(TConstArrayView<FMatrix44f> RefBasesInv);

	bool IsGroupSimulated(int32 Group) const;
	int32 NumSimulatedGroups() const;
	int32 NumStrands() const;
	int32 NumNodes() const;
	int32 NumPoints() const;
	int32 NumBodies() const;
	/** The host's capsules of the last pose */
	int32 NumCapsules() const;
	/** Sub-steps and iterations of the first simulated group's last frame */
	int32 LastSubSteps() const;
	int32 LastIterations() const;

	/** After a Solve: a group's full guide points in the groom's space (not shortened for the guide-cache input) */
	const TArray<FVector3f>* GetPoints(int32 Group) const;
	/** After a Solve: the binding's kinematic fit of every guide point of the group for that pose */
	bool GetKinematicPoints(int32 Group, TArray<FVector3f>& Out) const;
	/** What a simulated group is made of and what the makeup settings made of it, after its first frame (one line; empty: not simulated) */
	FString DescribeMakeup(int32 Group) const;
	/**
	 * After a Solve with FMwhHairSimSettings::bProfile: the CPU time of each part of the frame, summed over the tasks (ms),
	 * ProfileSections of them: the roots' targets, the velocity grid's read, the nearest bodies, the constraint iterations,
	 * the collision points, the velocity grid's write, the guide points
	 */
	static constexpr int32 ProfileSections = 7;
	void GetProfile(float OutMs[ProfileSections]) const;
	/**
	 * After a Solve: what a debug view shows of it (the arrays of Out are reused). The bones and the host's capsules as they are at the time of
	 * the call (as SetPose and SetCapsules take them) give each body's lag
	 */
	void GetDebug(FMwhHairSimDebug& Out, TFunctionRef<FTransform(int32)> BoneComponentSpace, TConstArrayView<FMwhHairSimCapsule> Capsules) const;

private:
	struct FImpl;
	TUniquePtr<FImpl> Impl;
};

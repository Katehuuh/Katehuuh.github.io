#pragma once

#include "Components/ActorComponent.h"
#include "CoreMinimal.h"
#include "MwhHairSimComponent.generated.h"

class UGroomComponent;
class UMwhHairSimAsset;
class USkinnedMeshComponent;
struct FMwhHairSimCapsule;
struct FMwhHairSimDebug;
struct FMwhHairSimRuntime;

/** A collision capsule on a bone of a skinned mesh, in the bone's space (centimetres): its axis from A to B */
struct FMwhHairSimBoneCapsule
{
	FName Bone;
	/** What a debug view calls it (none: its bone's name) */
	FName Name;
	FVector3f A = FVector3f::ZeroVector;
	FVector3f B = FVector3f::ZeroVector;
	float Radius = 0.f;
	/** The body's skin itself (a sphere whose surface is the skin): no hair rests inside it, however deep it was groomed (see FMwhHairSimCapsule::bSkin) */
	bool bSkin = false;
	/**
	 * A sphere on the groom's target mesh (the face) instead of a bone of the capsules' body: A is its centre in that mesh's reference pose
	 * (component space), skinned every frame as a vertex is, by up to four of the mesh's bones (TargetBones: indices into its reference
	 * skeleton; TargetWeights). Bone, B and bSkin are not used.
	 */
	bool bOnTarget = false;
	/**
	 * A sphere under the skin of the capsules' body that follows the skin as the skin is posed: A is a point of the skin and B the sphere's centre, both
	 * in that mesh's reference pose (component space); both are skinned every frame as a vertex is, by up to four of the body's bones (TargetBones,
	 * TargetWeights), and the centre is kept as far under the skin point as at rest. Bone is not used.
	 */
	bool bSkinned = false;
	/** A sphere of the trunk's skin: hair that lies on it has a share of its groomed place carried by it (FMwhHairSimCapsule::bCarries) */
	bool bCarries = false;
	int32 TargetBones[4] = { INDEX_NONE, INDEX_NONE, INDEX_NONE, INDEX_NONE };
	float TargetWeights[4] = { 0.f, 0.f, 0.f, 0.f };
	/** How deep a node may rest inside it, in cm (below 0: 1 cm, the solver's own: FMwhHairSimCapsule::RestDepth) */
	float RestDepth = -1.f;
	/**
	 * The capsule goes with what moves the body's skin under it, the soft tissue (cycle 8): the index of its offset among the ones the host gives each frame
	 * (UMwhHairSimComponent::SetCapsuleOffsets; INDEX_NONE or no such offset: it does not move). A sphere under the skin (bSkinned) takes the offset in the
	 * body's reference pose, before it is skinned, as the GPU moves the vertex it stands for; a capsule on a bone takes it in the body's component space
	 */
	int32 Offset = INDEX_NONE;
};

/** What the solver did on its last frame (for overlays, logs and tests) */
USTRUCT(BlueprintType)
struct MWHHAIRSIM_API FMwhHairSimStats
{
	GENERATED_BODY()

	/** Whether the groom's guides come from this component now */
	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	bool bFeeding = false;

	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	int32 Groups = 0;

	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	int32 Strands = 0;

	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	int32 Nodes = 0;

	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	int32 Points = 0;

	/** Sub-steps and iterations of the first group's last frame */
	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	int32 SubSteps = 0;

	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	int32 Iterations = 0;

	/** Wall time of the last frame's solve, from its start on a worker to its end (ms) */
	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	float SolveMs = 0.f;

	/** Time the last tick took on the game thread (ms) */
	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	float GameThreadMs = 0.f;

	/** Time the render thread waited for the last finished frame's solve before feeding it (ms): the solve runs beside the game
	 *  thread, and the render command that hands its guides to the groom blocks until it is done */
	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	float RenderWaitMs = 0.f;

	/** The time the last solve's sub-steps simulated (ms): SolveMs over it is what a simulated second costs the workers */
	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	float SimulatedMs = 0.f;

	/** How the hair's roots moved in the last solved frame, in the simulation's space: their speed (m/s) and the change of
	 *  their velocity since the frame before (m/s2); and the frames taken as pose jumps so far */
	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	float MotionSpeed = 0.f;

	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	float MotionAcceleration = 0.f;

	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	int32 PoseJumps = 0;

	/** Strands that hung far off their groomed place for long and are coming home, in the last solved frame (mwh.HairSim.StyleHome) */
	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	int32 Home = 0;

	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	int32 Collisions = 0;

	/** The collision bodies of the physics asset, and the host's capsules that found their bone (SetBodyCapsules) */
	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	int32 Bodies = 0;

	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	int32 Capsules = 0;

	/** The last solve's wall time by phase (ms): the skinning, the tasks, the velocity grid's merge, the hand-over */
	float PhaseMs[4] = {};

	/**
	 * With mwh.HairSim.Profile: the last solve's CPU time by part, summed over its tasks (ms): the roots' targets, the
	 * velocity grid's read, the nearest bodies, the constraint iterations, the collision points, the velocity grid's write,
	 * the guide points (0 without)
	 */
	float ProfileMs[7] = {};

	/** The quality level the last frame was solved at: 0 the groom's own settings, above 0 cheaper ones (mwh.HairSim.Quality) */
	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	int32 Quality = 0;

	UPROPERTY(BlueprintReadOnly, Category = "HairSim")
	int64 Frames = 0;
};

/**
 * Simulates the guides of one groom component on the CPU and gives them to the groom through its guide-cache input, for
 * platforms where the Niagara groom solver cannot run (Wasm + WebGPU: its shaders cook as stubs). Put one on the actor per
 * simulated groom component and call SetGroom with the groom and the UMwhHairSimAsset built from its binding.
 *
 * Each tick (after the target mesh's pose is final) it reads the pose of the bones the groom depends on, starts the solve
 * on worker tasks, and hands the result to the render thread, which waits for it before the frame's hair update: the hair
 * roots stay on the skin without a frame of delay. The game thread only gathers bone transforms.
 *
 * The component simulates when mwh.HairSim.Enable is on, the asset simulates at the groom's LOD (as the Creator: LOD 0-2 of
 * the Core Data grooms), and the groom is visible. Otherwise it detaches and the groom shows its own (rest) guides.
 * Epic's own solver must not run on the same groom: r.HairStrands.Simulation=0 where this component is used.
 *
 * The grooms' own solver settings are used unless the solver is what holds the frames back; a quality ladder shared by all
 * components steps to cheaper ones then (mwh.HairSim.Quality, mwh.HairSim.MinFps, mwh.HairSim.HoldShare).
 *
 * A pose that no motion led to (a clip restarted or looped, a pose or a preset applied) is found from the roots' motion and
 * the strands are carried there rigidly; ResetSimulation restarts from the groomed shape.
 *
 * Developer console variables: mwh.HairSim.Enable, mwh.HairSim.Mode (0 solver, 1 kinematic pose only, 2 analytic wave),
 * mwh.HairSim.SubSteps, mwh.HairSim.Iterations, mwh.HairSim.Tasks, mwh.HairSim.Viscosity, mwh.HairSim.Collision,
 * mwh.HairSim.Capsules, mwh.HairSim.Feed, mwh.HairSim.Profile, mwh.HairSim.Debug; the strands' makeup: mwh.HairSim.Makeup*,
 * mwh.HairSim.RodsAsSprings; scales for tests: mwh.HairSim.BendScale, BendDampingScale, ViscosityScale. What differs from the groom solver's
 * resets, pose jumps and contacts, 0 each for its way: mwh.HairSim.RestUpright, ResetOnce, MendCaught, NewBodiesStill, JumpByRate.
 */
UCLASS(ClassGroup = (Simulation), meta = (BlueprintSpawnableComponent))
class MWHHAIRSIM_API UMwhHairSimComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UMwhHairSimComponent();
	virtual ~UMwhHairSimComponent() override;

	/** The bone whose space the simulation runs in (the groom component's Local Bone) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "HairSim")
	FName LocalBone = TEXT("root");

	/** A move of the local bone beyond this distance in one frame restarts the simulation (cm) */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "HairSim")
	float TeleportDistance = 50.f;

	/** The groom to drive and its sim asset (built from the binding the groom uses). Null stops and detaches. */
	UFUNCTION(BlueprintCallable, Category = "HairSim")
	void SetGroom(UGroomComponent* InGroom, UMwhHairSimAsset* InAsset);

	/** Restarts from the kinematic pose (after a teleport, a pose jump, a change of the target mesh's shape) */
	UFUNCTION(BlueprintCallable, Category = "HairSim")
	void ResetSimulation();

	/**
	 * The target mesh's own rest shape is not the one the asset was built with (a sculpted face): its LOD 0 positions, indexed
	 * as its vertex buffer. The guides are then fitted to this shape, as the engine's RBF does on the GPU. Empty: the shape
	 * the asset was built with. Kept by the component: it can be given before the simulation starts, and stays until changed.
	 */
	void SetTargetRestPositions(TConstArrayView<FVector3f> Lod0Positions);

	/**
	 * Collision bodies besides the physics asset's: capsules on bones of Body (null: the mesh the groom is bound to). For
	 * what the face's physics asset does not cover and what depends on the character at hand: the upper arms and the
	 * trunk of the body under the head. Capsules on bones Body does not have are left out. They may be given anew at any
	 * time, with other sizes (a body slider): the hair is not reset, and every node's rest distance to them is taken again
	 * (a few milliseconds of worker time for a long groom: give them when a shape is committed, not on every frame of a
	 * drag). An empty list takes them away.
	 * ReplacedAssetBones: the physics asset's bodies on these bones are left out while there are capsules. The face's
	 * physics asset has the shoulders and the upper chest of the body it was made on; the capsules are the body at hand.
	 */
	void SetBodyCapsules(USkinnedMeshComponent* Body, TConstArrayView<FMwhHairSimBoneCapsule> Capsules, TConstArrayView<FName> ReplacedAssetBones = TConstArrayView<FName>());
	/** The centres of the spheres on the target mesh (FMwhHairSimBoneCapsule::bOnTarget) moved, in the order they were given in, all else as it is: the mesh is being shaped */
	void MoveTargetSpheres(TConstArrayView<FVector3f> Centres);
	/** Each frame: how far the capsules that have an offset (FMwhHairSimBoneCapsule::Offset) are from where their bones put them, cm (none: no capsule moves) */
	void SetCapsuleOffsets(TConstArrayView<FVector3f> Offsets) { CapsuleOffsets = Offsets; }

	/**
	 * The air the groom moves through besides its asset's own, from the next frame on (kept until given again): a wind in world space
	 * (cm/s) and a scale on the groups' Air Drag. For a character whose clip runs in place: the relative wind of the run it plays.
	 */
	void SetExternalAir(const FVector& WindCmPerSecond, float AirDragScale, float BendStiffnessScale = 1.f, float BendDampingScale = 1.f);

	/** How much faster than real time the clip on the character plays (its play rate, 1 and under: 1): a faster clip's accelerations are no pose jump */
	void SetTimeScale(float InTimeScale) { TimeScale = FMath::Max(InTimeScale, 1.f); }
	/** The host set a pose no motion led to (a clip started or restarted): for the next few frames a large acceleration is that pose, at any play rate */
	void NotePoseSet() { PoseSetFrames = 4; }
	/** The groomed shape is carried by each strand's own root, not by the head bone: for a groom on the face's moving skin (a beard, the brows; FMwhHairStyle::bGoalFromRoot) */
	void SetGoalFromRoot(bool bFromRoot) { bGoalFromRoot = bFromRoot; }

	/**
	 * The target mesh's reference pose changed (the joints of a sculpted face moved with its shape, or a new reference pose
	 * override was set on the mesh component): its inverse reference matrices are read again, the component's override where
	 * it has one (the GPU skins with it). A simulation that starts later reads them when it starts.
	 */
	UFUNCTION(BlueprintCallable, Category = "HairSim")
	void RefreshTargetReferencePose();

	UFUNCTION(BlueprintPure, Category = "HairSim")
	const FMwhHairSimStats& GetStats() const { return Stats; }

	UGroomComponent* GetGroom() const { return Groom; }
	UMwhHairSimAsset* GetSimAsset() const { return SimAsset; }

	/** The guide points last given to the groom for a group, in the groom's space (waits for the frame's solve; tests) */
	bool GetFedPoints(int32 GroupIndex, TArray<FVector3f>& Out);
	/** The binding's kinematic fit of every guide point for the last pose, in the groom's space (tests) */
	bool GetKinematicPoints(int32 GroupIndex, TArray<FVector3f>& Out);
	/** What a simulated group is made of and what the makeup settings made of it (one line; empty: not simulated) */
	FString DescribeMakeup(int32 GroupIndex);
	/**
	 * A debug view's: while on, each solve also gathers which bodies pushed a node and which nodes (nothing else changes); GetDebug gives what
	 * the last tick's solve met and gave (it waits for that solve), and how far each body of that solve is from where its bone is at the time of
	 * the call (its lag: call it once every tick of the frame has run); false while nothing is simulated
	 */
	void SetDebug(bool bOn) { bDebug = bOn; }
	bool GetDebug(FMwhHairSimDebug& Out);

	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;
	virtual void OnUnregister() override;

private:
	bool WantsToSimulate(USkinnedMeshComponent*& OutMesh) const;
	/** The host's capsules where their bones are now, in the target mesh's component space (the capsules that have a bone and a size) */
	void PlaceCapsules(const USkinnedMeshComponent& Mesh, TArray<FMwhHairSimCapsule>& Placed) const;
	void Detach();
	void WaitForSolve();

	/** The target's rest shape given by SetTargetRestPositions (empty: the asset's) */
	TArray<FVector3f> TargetRestPositions;

	UPROPERTY(Transient)
	TObjectPtr<UGroomComponent> Groom;

	UPROPERTY(Transient)
	TObjectPtr<UMwhHairSimAsset> SimAsset;

	/** The host's capsules (SetBodyCapsules) and the mesh whose bones they are on (none: the groom's) */
	TArray<FMwhHairSimBoneCapsule> BodyCapsules;
	/** This frame's offsets of the capsules that go with the body's soft tissue (SetCapsuleOffsets) */
	TArray<FVector3f> CapsuleOffsets;
	TArray<FName> ReplacedBodyBones;
	/** The time step of the tick before (the pose a tick reads is that step's: mwh.HairSim.PoseStep) */
	float LastTickDeltaTime = 0.f;
	TWeakObjectPtr<USkinnedMeshComponent> CapsuleBody;

	/** SetExternalAir's wind (world, cm/s) and drag scale */
	FVector ExternalWind = FVector::ZeroVector;
	float ExternalAirDragScale = 1.f;
	float ExternalBendStiffnessScale = 1.f;
	float ExternalBendDampingScale = 1.f;
	/** SetTimeScale; NotePoseSet: for how many frames it still counts */
	float TimeScale = 1.f;
	int32 PoseSetFrames = 0;
	bool bGoalFromRoot = false;
	bool bDebug = false;
	/** The last mwh.HairSim.Dump this groom wrote */
	int32 Dumped = 0;

	TSharedPtr<FMwhHairSimRuntime, ESPMode::ThreadSafe> Runtime;
	FMwhHairSimStats Stats;
};

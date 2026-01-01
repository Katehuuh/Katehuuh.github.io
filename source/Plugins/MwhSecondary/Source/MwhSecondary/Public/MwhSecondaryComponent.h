#pragma once

#include "CoreMinimal.h"
#include "ClothCollisionData.h"
#include "Components/ActorComponent.h"
#include "Engine/EngineBaseTypes.h"
#include "MwhSecFleshSim.h"
#include "Tasks/Task.h"
#include "MwhSecFleshBinding.h"
#include "MwhSecondaryComponent.generated.h"

class UMwhSecFleshAsset;
class UMwhSecondaryComponent;
class USkeletalMeshComponent;
class USkinnedMeshComponent;
struct FExternalMorphSet;
namespace MwhSec { struct FFollowBinding; }

/** The component's second tick of a frame: takes the solve's result once everything else has ticked */
USTRUCT()
struct FMwhSecEndTickFunction : public FTickFunction
{
	GENERATED_BODY()

	UMwhSecondaryComponent* Target = nullptr;

	virtual void ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent) override;
	virtual FString DiagnosticMessage() override { return TEXT("FMwhSecEndTickFunction"); }
};

template<>
struct TStructOpsTypeTraits<FMwhSecEndTickFunction> : public TStructOpsTypeTraitsBase2<FMwhSecEndTickFunction>
{
	enum { WithCopy = false };
};

/** What the component measured in its last frame (milliseconds) */
struct MWHSECONDARY_API FMwhSecStats
{
	FMwhSecFleshStats Flesh;
	/** The game thread's own work: reading the pose and launching, taking the result and writing the weights */
	float GameThreadMs = 0.f;
	/** How long the game thread waited for the solve at the end of the frame (0 when the solve had finished) */
	float EndWaitMs = 0.f;
	int32 Morphs = 0;
	int32 MorphDeltas = 0;
};

/**
 * Secondary motion of one character: runs the solver's layers each frame after the body's animation and gives their
 * result to the body mesh.
 *
 * The flesh layer (soft tissue) needs a body mesh and its flesh asset: SetBody. The mesh must keep a CPU copy of its
 * LOD 0 vertex buffers and its material must be compiled for morph targets. When a host changes the body's shape at run
 * time (vertex buffers, reference pose, skin weights), it calls RefreshRestShape afterwards: on every step of a slider
 * drag as well (it is cheap and never felt as motion), and RebuildBasis once the shape is committed.
 *
 * Console variables: mwh.Sec.* (MwhSecondaryComponent.cpp).
 */
UCLASS(ClassGroup = (Simulation), meta = (BlueprintSpawnableComponent))
class MWHSECONDARY_API UMwhSecondaryComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UMwhSecondaryComponent();

	/** The body and its flesh asset (null: the layer is taken off) */
	UFUNCTION(BlueprintCallable, Category = "Secondary Motion")
	void SetBody(USkinnedMeshComponent* InBody, UMwhSecFleshAsset* InAsset);

	/** The body's rest shape, reference pose or skin weights changed */
	UFUNCTION(BlueprintCallable, Category = "Secondary Motion")
	void RefreshRestShape();

	/** The body's rest shape is final for now: the normals' part of the morph basis is rebuilt from it */
	UFUNCTION(BlueprintCallable, Category = "Secondary Motion")
	void RebuildBasis();

	/** The tissue at rest on the skin, on the next frame */
	UFUNCTION(BlueprintCallable, Category = "Secondary Motion")
	void ResetSimulation();

	/** A region more or less soft than its shape says (1: as measured) */
	UFUNCTION(BlueprintCallable, Category = "Secondary Motion")
	void SetRegionSoftness(FName Region, float Scale);

	/**
	 * A garment whose clothing simulation (the engine's Chaos cloth) meets the body (Docs/SECONDARY_MOTION.md 6.4, way 1):
	 * every frame its cloth gets the body's colliders named in ClothColliders as external collisions, and those named like
	 * a soft region (the breasts' balls, the belly's) moved by that region's tissue, so cloth over a chest or a belly is
	 * pushed out as the tissue swings out and follows it back within its own limits. Each collider is made small enough
	 * that no particle of the garment's cloth at rest (its clothing assets' simulation mesh, in the body's reference pose)
	 * lies within the cloth's collision thickness and ClothClearance of it: at rest nothing pushes the fitted garment.
	 * The garment shares the body's reference pose. Its cloth tick waits for this component's tick, so the collisions are
	 * set before its simulation starts (from the tissue of the frame before). RefreshClothWearer after the garment's
	 * clothing rest shape changed (a fit).
	 */
	void AddClothWearer(USkeletalMeshComponent* Garment);
	void RemoveClothWearer(USkeletalMeshComponent* Garment);
	void RefreshClothWearer(USkeletalMeshComponent* Garment);

	/** The colliders given to cloth wearers (names, wildcards * and ?) */
	UPROPERTY(EditAnywhere, Category = "Secondary Motion")
	TArray<FString> ClothColliders = { TEXT("hips"), TEXT("waist"), TEXT("ribs"), TEXT("chest"), TEXT("chest_top"), TEXT("shoulders"), TEXT("breast_*"), TEXT("belly") };
	/** The hands' colliders, given to cloth wearers while the hands press (SetHandContacts, mwh.Sec.HandContacts): a hand on a garment pushes its
	 *  cloth; a clip's resting hand leaves the garment as it was. Both lists are read when a wearer is fitted (RefreshClothWearer after a change) */
	UPROPERTY(EditAnywhere, Category = "Secondary Motion")
	TArray<FString> ClothHandColliders = { TEXT("palm_*"), TEXT("thumb_*"), TEXT("index_*"), TEXT("middle_*"), TEXT("ring_*"), TEXT("pinky_*") };

	/** The cloth's own collision thickness, which the solver adds to every collider (cm: Chaos cloth's default), and the
	 *  gap left beyond it to the cloth at rest (cm) */
	UPROPERTY(EditAnywhere, Category = "Secondary Motion")
	float ClothThickness = 1.f;

	UPROPERTY(EditAnywhere, Category = "Secondary Motion")
	float ClothClearance = 0.3f;

	/**
	 * The body as other things meet it: the asset's colliders fitted to the body at hand, each a capsule in its bone's
	 * space. For a host to pass on to what lies on the body (a hair solver's collision bodies, a cloth solver's). They
	 * change with the rest shape (GetCapsuleVersion).
	 */
	TConstArrayView<FMwhSecBodyCapsule> GetBodyCapsules() const { return BodyCapsules; }
	/** The trunk's skin as points on the bones that hold them, in the rest shape of the same fit as GetBodyCapsules (for what lies on the body: hair) */
	TConstArrayView<FMwhSecSkinPoint> GetSkinPoints() const { return SkinPoints; }

	/**
	 * What the limb fix needs of the body at hand (MwhSec::FixLimbs, for the body's animation graph: the arms and hands
	 * kept out of the trunk), or none when the asset has no skin proxy. A new object whenever the rest shape changes;
	 * the one handed out stays valid and unchanged, also on another thread.
	 */
	TSharedPtr<const FMwhSecLimbFixData, ESPMode::ThreadSafe> GetLimbFixData() const { return LimbFixData; }
	/** The body's skin proxy and limb points at rest (component space), as the limb fix has them; none without a limb fix */
	TSharedPtr<const FMwhSecContactRest, ESPMode::ThreadSafe> GetLimbContactRest() const { return LimbFixData ? LimbFixData->Rest : nullptr; }
	/**
	 * The worn garment about the limb fix's points: how far it stands off each of the trunk's proxy points and off each limb point
	 * (cm; arrays as long as the rest's points, or empty: bare). The limb fix then keeps the arms out of the garment, not only out of
	 * the skin; a new limb fix data is made. Kept for the next rest shape (a body that changes under the same garment is given new ones)
	 */
	void SetLimbGarment(TArray<float> TrunkStandoff, TArray<float> LimbStandoff);

	/**
	 * A test of what lies against the body (the hair): where points lie against the skin as it is drawn now, the tissue's displacement
	 * included. Points are in the body mesh's component space (cm). Per point: the signed distance to the skin at its nearest vertex,
	 * along that vertex's normal (negative: inside the body), BIG_NUMBER when no vertex is within MaxRange, and the heaviest bone of
	 * that vertex. The skin is posed on the CPU (some milliseconds for a body: for a test run, not for every frame).
	 */
	void ProbeSkin(TConstArrayView<FVector3f> Points, float MaxRange, TArray<float>& OutSigned, TArray<FName>& OutBones);

	/** Changes whenever the body's colliders were fitted anew (GetBodyCapsules: after a change of the rest shape, on the next tick) */
	uint32 GetCapsuleVersion() const { return CapsuleVersion; }

	FMwhSecStats GetStats() const { return LastStats; }
	TArray<FMwhSecRegionState> GetRegionStates();
	/** The solver itself, once no solve is running (for tests and for layers that read the body's state) */
	const FMwhSecFleshSim& GetFlesh();
	USkinnedMeshComponent* GetBody() const { return Body.Get(); }
	bool IsActive() const { return bActive; }

	UPROPERTY(EditAnywhere, Category = "Secondary Motion")
	TObjectPtr<UMwhSecFleshAsset> FleshAsset;

	/** How much faster than real time the clip on the body plays (its play rate, 1 and under: 1): a faster clip's accelerations are no pose that was set (FMwhSecFleshSettings::TimeScale) */
	void SetTimeScale(float InTimeScale) { TimeScale = FMath::Max(InTimeScale, 1.f); }
	/** Whether the hands press the soft tissue in now (mwh.Sec.HandContacts 1): the host says so while a live tracker or a reach test moves them */
	void SetHandContacts(bool bOn) { bHandContacts = bOn; }
	/** The colliders the last garment fitted got, with how much each was made smaller ("name(-cm)"; a test line's) */
	const FString& GetLastClothColliders() const { return LastClothColliders; }
	/** A debug view's: while on, the tissue's solve also gathers its contacts (FMwhSecFleshSim::GetDebugContacts); and what a wearer's cloth was given
	 *  on the last tick (the garment component's space; null: no such wearer) */
	void SetDebug(bool bOn) { bDebug = bOn; }
	const FClothCollisionData* GetClothCollisions(const USkeletalMeshComponent* Garment) const;
	/** A debug view's, once the frame's ticks have run: how far what a wearer's cloth was given on the last tick is from where the body's bones and the tissue's
	 *  finished solve have it now (cm): the largest of the colliders that follow a bone alone, and of those that go with a soft region's tissue too */
	void GetClothLag(const USkeletalMeshComponent* Garment, float& OutBones, float& OutTissue);
	/** The host set a pose no motion led to (a clip started or restarted): for the next few frames a large acceleration is that pose, at any play rate (FMwhSecFleshSettings::bPoseSet) */
	void NotePoseSet() { PoseSetFrames = 6; }

	/** The component moved further than this in a frame: a teleport, not felt (cm) */
	UPROPERTY(EditAnywhere, Category = "Secondary Motion")
	float TeleportDistance = 300.f;

	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

protected:
	virtual void RegisterComponentTickFunctions(bool bRegister) override;

private:
	friend struct FMwhSecEndTickFunction;

	void EndFrame();
	void Detach();
	bool Attach();
	bool BuildRest(FMwhSecFleshRest& Out, FString& OutError);
	/** A rest state just built goes to the solver; what follows from it (the limb fix's data, the colliders' version) is made anew */
	void GiveRest(FMwhSecFleshRest&& Rest);
	void UpdateLimbFixData(const TSharedPtr<const FMwhSecContactRest, ESPMode::ThreadSafe>& Contact);
	void WaitForSolve();

	/** ProbeSkin's tissue binding of the body's own vertices, for the rest shape of ProbeVersion */
	TSharedPtr<MwhSec::FFollowBinding> ProbeBinding;
	uint32 ProbeVersion = MAX_uint32;
	float TimeScale = 1.f;
	int32 PoseSetFrames = 0;
	TArray<FVector3f> LastDisplacements;
	uint32 RestVersion = 0;
	uint32 CapsuleVersion = 0;

	/** A garment whose cloth meets the body, and per body capsule what it is given to it as: smaller radii, its ends moved
	 *  (bone space), whether it is given at all; its bone in the body mesh, the soft region it goes with (none: its bone alone),
	 *  whether it is a hand's (given while the hands press) */
	struct FClothCollider
	{
		float RadiusA = 0.f;
		float RadiusB = 0.f;
		FVector3f Shift = FVector3f::ZeroVector;
		int32 Bone = INDEX_NONE;
		int32 Region = INDEX_NONE;
		bool bGiven = false;
		bool bHand = false;
	};
	struct FClothWearer
	{
		TWeakObjectPtr<USkeletalMeshComponent> Mesh;
		TArray<FClothCollider> Colliders;
		uint32 FittedFor = MAX_uint32;
		bool bDirty = true;
		/** What its cloth was given on the last frame (the garment component's space; kept from frame to frame: no allocation) */
		FClothCollisionData Given;
	};
	TArray<FClothWearer> ClothWearers;
	void FitClothWearer(FClothWearer& Wearer);
	/** A wearer's colliders where the body's bones and the tissue's last finished solve have them, the tissue as it will be Ahead seconds on at its speed (added to Out;
	 *  OutSoft: per sphere, whether it goes with a soft region) */
	void PlaceClothColliders(const FClothWearer& Wearer, float Ahead, FClothCollisionData& Out, TArray<bool>* OutSoft) const;
	/** Gives every wearer's cloth this frame's collisions (bGive false: takes them away) */
	void FeedClothWearers(bool bGive, float DeltaTime);
	bool IsClothCollider(FName Name) const;
	bool IsClothHandCollider(FName Name) const;

	UPROPERTY(Transient)
	TWeakObjectPtr<USkinnedMeshComponent> Body;

	FMwhSecEndTickFunction EndTick;

	/** The state a solve works on, shared with its task */
	struct FShared
	{
		FMwhSecFleshSim Flesh;
		FMwhSecFleshPose Pose;
		FMwhSecFleshSettings Settings;
	};
	TSharedPtr<FShared> Shared;
	UE::Tasks::FTask Task;
	/** A solve was launched and may still run */
	bool bTaskLaunched = false;
	/** A frame's result waits to be given to the body mesh (at the end of the frame, whoever waited for the solve meanwhile) */
	bool bResultPending = false;

	bool bActive = false;
	bool bHandContacts = false;
	bool bDebug = false;
	FString LastClothColliders;
	bool bRestDirty = false;
	bool bBasisDirty = false;
	bool bLoggedFailure = false;
	/** The bones the solver's skin matrices are for (slots), as indices into the mesh's reference skeleton, and their
	 *  inverse reference matrices as the mesh is skinned with now */
	TArray<int32> SlotBones;
	TArray<FMatrix44f> SlotRefInverse;
	TArray<FMwhSecBodyCapsule> BodyCapsules;
	TArray<FMwhSecSkinPoint> SkinPoints;
	TSharedPtr<const FMwhSecLimbFixData, ESPMode::ThreadSafe> LimbFixData;
	/** SetLimbGarment's arrays (empty: bare) */
	TArray<float> LimbTrunkStandoff;
	TArray<float> LimbSleeveStandoff;
	TSharedPtr<FExternalMorphSet> MorphSet;
	int32 MorphSetId = INDEX_NONE;
	int32 NumMorphDeltas = 0;
	FMwhSecStats LastStats;
	float FrameGameMs = 0.f;
	uint64 DebugFrame = 0;
};

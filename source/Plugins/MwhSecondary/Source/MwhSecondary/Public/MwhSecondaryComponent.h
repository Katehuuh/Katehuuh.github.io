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
namespace MwhSec { struct FFollowBinding; class FMeshRead; }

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
	/** ... of several regions at once: the body is made anew once for all of them */
	void SetRegionSoftnesses(TConstArrayView<FMwhSecRegionHold> Holds);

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
	/** A hanging wearer's colliders fitted now, not on the next tick, and its clothing assets made ready for those that ride one bone (GiveClothBodies; mwh.Cloth.Drape.OnBones):
	 *  for a host that makes its simulation right after (RecreateClothingActors), which reads them from the assets */
	void FitDrapedWearer(USkeletalMeshComponent* Garment);
	/**
	 * The same in three parts (cycle 8, mwh.Outfit.Quick: the search takes 5 to 10 ms): ordered on the game thread, with what SetClothWearerDrapes and SetClothWearerSnug are given; made on any
	 * thread (Cloths: by the index of the mesh's clothing asset, its simulation mesh as it is to be; none: as the asset has it); taken on the game thread, after those two have been called and the
	 * assets have their simulation meshes. False: it is not for this mesh or no longer for this body, and FitDrapedWearer is to be called. While one is made the body's reference pose and its
	 * skin weights must stay (AMwhLiveFace::WaitForOutfitCloth)
	 */
	struct FWearerOrder;
	TSharedPtr<FWearerOrder> OrderWearer(const USkeletalMesh* GarmentMesh, TArray<FVector3f> Under, float SeatThinnerCm, float CalfThickerCm, int32 HipRound, float ThighThickerCm, bool bSnug) const;
	void MakeWearer(FWearerOrder& Order, TConstArrayView<const struct FClothPhysicalMeshData*> Cloths) const;
	bool TakeWearer(USkeletalMeshComponent* Garment, FWearerOrder& Order);
	/**
	 * A wearer whose cloth hangs round the legs (a skirt, a dress): it meets the trunk and both legs (chains of capsules, fitted to the skin and to what is worn under
	 * the garment: Under, in the body's reference pose) and the forearms and hands, besides the soft regions' balls. bDrapes false: a wearer as any other. Before
	 * RefreshClothWearer. SeatThinnerCm: how much thinner the thighs' upper quarter may be made where cloth that may hardly move lies inside it (trousers, whose skin is not
	 * drawn there; 0: as thick as the skin). CalfThickerCm: how much further off the lower legs the cloth is held (trousers in deep folds: between two particles in a valley the
	 * drawn cloth lies under both, and the shin came through). HipRound: at how many of the thigh's stations, from the seat down, the circles stay inside the skin's
	 * outline. ThighThickerCm: how much further off the lower half of the thighs the cloth is held (a bent leg's stands further out over the knee) */
	void SetClothWearerDrapes(USkeletalMeshComponent* Garment, bool bDrapes, TArray<FVector3f> Under, float SeatThinnerCm = 0.f, float CalfThickerCm = 0.f, int32 HipRound = 0, float ThighThickerCm = 0.f);
	/** ... and the trunk and the thighs it meets as round as the skin is (FitClothBody), not as wide as its box: for cloth that lies near them. After SetClothWearerDrapes */
	void SetClothWearerSnug(USkeletalMeshComponent* Garment, bool bSnug);
	/** The forearms, palms and middle fingers as they are now, in the space of a garment (not of one with sleeves of its own: none): capsules, two ends each (place, radius) */
	void GetClothArms(const USkeletalMeshComponent* Garment, TArray<FVector4f>& Out) const;
	/** The legs below the knee as a hanging garment meets them (cycle 8, mwh.Cloth.Layers.Shins): capsules, each on one bone of the body (OutBones) with two ends in that bone's space
	 *  (OutInBone: place, radius). First the lower legs, as wide as the skin at its widest (the body's capsules calf_l, calf_r: the cloth's own end where no particle is near at rest), then of each foot
	 *  its cloth has rounds of the rounds that hold it with what is worn on it (FitClothFeet, FootRounds; mwh.Cloth.Drape.FootShape 0: the solver's: the ankle to the heel, the ankle to the
	 *  ball, the ball to the toes). OutCalves: how many of them are lower legs */
	void GetClothLowerLegs(const USkeletalMeshComponent* Garment, TArray<FName>& OutBones, TArray<FVector4f>& OutInBone, int32& OutCalves) const;
	/** For checks: every round a hanging garment's cloth is given this frame (FitClothBody, FitClothFeet, FitClothArms), in the garment's space (place, radius), and the pairs that are capsules */
	void GetClothRounds(const USkeletalMeshComponent* Garment, TArray<FVector4f>& OutSpheres, TArray<FIntPoint>& OutLinks) const;
	/** Whether a garment's cloth hangs from the arms too (wide sleeves) */
	bool ClothHangsFromArms(const USkeletalMeshComponent* Garment) const;
	/** Whether sleeves that hang are simulated as such (mwh.Cloth.Drape.Sleeves) */
	static bool ClothHasSleeves();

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
	/** The trunk's skin as points on the bones that hold them, in the rest shape of the same fit as GetBodyCapsules (for what lies on the body: hair). Their FreeRadius is
	 *  found when they are first asked for after a fit: not on every step of a body drag, in which nothing asks */
	TConstArrayView<FMwhSecSkinPoint> GetSkinPoints();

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
	 * that vertex. The skin is posed on the CPU (some milliseconds for a body: for a test run, not for every frame). OutAside: how far
	 * the point lies beside that vertex, across its normal: the body's mesh is open at the neck, and a point over the opening is measured
	 * against a vertex of its edge, centimetres aside; a point in the body is under its nearest vertex.
	 */
	void ProbeSkin(TConstArrayView<FVector3f> Points, float MaxRange, TArray<float>& OutSigned, TArray<FName>& OutBones, TArray<float>* OutAside = nullptr);

	/** Changes whenever the body's colliders were fitted anew (GetBodyCapsules: after a change of the rest shape, on the next tick) */
	uint32 GetCapsuleVersion() const { return CapsuleVersion; }
	/** Fits them now instead of on the next tick, for what meets a committed body in this frame already (the body's LOD0 must hold the new shape). False: nothing had changed */
	bool FitRestNow();

	FMwhSecStats GetStats() const { return LastStats; }
	TArray<FMwhSecRegionState> GetRegionStates();
	/** The solver itself, once no solve is running (for tests and for layers that read the body's state) */
	const FMwhSecFleshSim& GetFlesh();
	/** How far a soft region's deepest handle is from its skin after the last finished solve, taken on by its speed for Ahead seconds (the body's component space, cm):
	 *  what is worn over the region goes with it. False: no such region, or nothing solved yet */
	bool GetRegionMove(FName Region, float Ahead, FVector& OutMove) const;
	/**
	 * Places on the body's skin (its reference pose, cm: GetSkinPoints' Position) that something else stands on (the hair's skin spheres, cycle 8), as they are on the
	 * body at hand: GetSkinPlaceOffsets follows the tissue under them until others are given. On a body drag they are followed as they were given: nothing is made anew
	 */
	void FollowSkinPlaces(TConstArrayView<FVector3f> Places);
	/**
	 * Per place of FollowSkinPlaces, in that order: how far the soft tissue draws the body's skin from its rest place there, in the body's reference pose (bind space,
	 * cm), where the morph targets move the vertex before it is skinned: what stands for the skin is moved by it the same way. After the last finished solve, taken on
	 * by the handles' speed for Ahead seconds (the speed's part 1.5 cm at most, as GetRegionMove). False: no tissue, no places, nothing solved yet (Out is empty)
	 */
	bool GetSkinPlaceOffsets(float Ahead, TArray<FVector3f>& Out) const;
	/**
	 * This frame's solve, waited for, for what is worn. True: a solve of this frame is in, GetRegionMove answers with it (Ahead 0), and the garments' cloth has its colliders
	 * again, where that solve left the tissue. Without it what is worn follows the solve of the frame before taken on by its speed: an estimate, millimetres off the skin the
	 * frame is drawn with when the tissue turns (Docs/CYCLE7.md, Tissue and clipping). For a component that ticks after this one (a tick prerequisite) and before the cloth's
	 * simulation starts. False: no solve this frame, or mwh.Sec.GarmentSync 0.
	 */
	bool FinishSolveForGarments();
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
	/** ... and of these the ones it is given every frame, while the trunk's and the legs' capsules ride their bones (mwh.Cloth.Drape.OnBones); null when they do not */
	const FClothCollisionData* GetClothOuterCollisions(const USkeletalMeshComponent* Garment) const;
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
	/** The handles' displacements the body was last drawn with, in bind space (ProbeSkin) */
	TArray<FVector3f> LastBindDisplacements;
	/** ... their speed after that solve (bind space, cm/s), and the tissue's hold on the places something stands on (FollowSkinPlaces) */
	TArray<FVector3f> LastBindVelocities;
	TSharedPtr<MwhSec::FFollowBinding> SkinPlaceBinding;
	/** mwh.Sec.Field as the morph basis and the rest state were last made for */
	int32 AppliedField = MIN_int32;
	/** Per region of the flesh asset, its deepest handle's displacement and speed after the last finished solve (GetRegionMove) */
	TArray<TPair<FVector3f, FVector3f>> LastRegionMoves;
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
		/** An arm that a hanging garment's cloth meets: 0 left, 1 right */
		int32 Arm = INDEX_NONE;
		/** An arm's finger (it can be in the garment while the hand is not) */
		bool bFinger = false;
	};
	/** A sphere of the body as a hanging garment's cloth meets it, in its bone's space */
	struct FBodySphere
	{
		int32 Bone = INDEX_NONE;
		FVector3f Place = FVector3f::ZeroVector;
		float Radius = 0.f;
	};
	struct FClothWearer
	{
		TWeakObjectPtr<USkeletalMeshComponent> Mesh;
		TArray<FClothCollider> Colliders;
		/** SetClothWearerDrapes: what hangs round the legs, what is worn under it, and the trunk and legs it meets: spheres, and the pairs of them that are capsules */
		bool bDrapes = false;
		float SeatThinnerCm = 0.f;
		float CalfThickerCm = 0.f;
		int32 HipRound = 0;
		float ThighThickerCm = 0.f;
		/** SetClothWearerSnug */
		bool bSnug = false;
		TArray<FVector3f> Under;
		TArray<FBodySphere> Spheres;
		TArray<FIntPoint> Links;
		/** The feet as the drawn cloth is kept off them (GetClothLowerLegs, FitClothFeet): rounds that hold the whole shoe, two and two the ends of a capsule. Not for the solver, which has the
		 *  three capsules a foot of Links */
		TArray<FBodySphere> FootRounds;
		/** Its cloth has the capsules that ride one bone as bodies of its clothing assets (GiveClothBodies). The others, given anew every frame: the spheres they are of
		 *  (indices into Spheres), the pairs of those, and what the cloth was last given (Given without the bodies) */
		bool bOnBones = false;
		TArray<int32> OuterSpheres;
		TArray<FIntPoint> OuterLinks;
		FClothCollisionData Outer;
		/** A finger alone inside the garment (bArmInside), which is then left out alone */
		bool bFingerInside[2] = { false, false };
		/** An arm that is inside the garment (a clip began with a hand where the skirt hangs): it is not given to the cloth, which it would carry about from within */
		bool bArmInside[2] = { false, false };
		/** When an arm, a finger was last found inside (the world's time, s): FindArmsInside keeps the mark only for a moment after it */
		double ArmInsideAt[2] = { -1.0, -1.0 };
		double FingerInsideAt[2] = { -1.0, -1.0 };
		/** Its cloth hangs from the arms too (wide sleeves): the arms are in it by design, and are given to it as thick as their skin is (FitClothArms) */
		bool bSleeves = false;
		uint32 FittedFor = MAX_uint32;
		bool bDirty = true;
		/** What its cloth was given on the last frame (the garment component's space; kept from frame to frame: no allocation) */
		FClothCollisionData Given;
	};
	TArray<FClothWearer> ClothWearers;
	void FitClothWearer(FClothWearer& Wearer);
	struct FShared;
	/** What a search for a wearer's colliders says of itself: the named ones with how much smaller they are, the cloth's particles, and what its parts took */
	struct FClothSearch
	{
		FString Given;
		int32 Particles = 0;
		double ReadMs = 0.0, BodyMs = 0.0, SkinMs = 0.0, FeetMs = 0.0, ArmsMs = 0.0, NamedMs = 0.0;
	};
	/** FitClothWearer's search, on any thread: Wearer.Colliders, Spheres and Links from the cloth at rest and the body. False: there is no cloth or no body to read */
	bool FindClothColliders(FClothWearer& Wearer, const USkeletalMesh* GarmentMesh, TConstArrayView<const struct FClothPhysicalMeshData*> Cloths, TConstArrayView<FMwhSecBodyCapsule> Capsules,
		const FShared* Flesh, FClothSearch& Found) const;
	/** ... what it found given to the garment's clothing assets, and its line */
	void TakeClothSearch(FClothWearer& Wearer, const FClothSearch& Found);
	/** The garment's clothing assets have a body asset of their own for the colliders that ride a bone (mwh.Cloth.Drape.OnBones), or none */
	static void MakeClothBodies(const USkeletalMesh& GarmentMesh);
	/**
	 * Wearer.Links whose two spheres are on one bone, as bodies of the garment's clothing assets: the solver moves those with their bones through its steps of a frame, with the
	 * speed they have. A collision given from outside is to it a new shape every frame, at the frame's end from the first step on and standing still: a leg in a run
	 * passed 8 to 16 cm of cloth in one step, and the cloth on it was held back instead of taken along
	 */
	void GiveClothBodies(FClothWearer& Wearer) const;
	/** Wearer.bArmInside, from the cloth as it was last simulated */
	void FindArmsInside(FClothWearer& Wearer) const;
	/** Wearer.Spheres and Links: the trunk and the legs from the body's skin and Wearer.Under. Barely: the cloth's particles at rest that may move only a little: the trunk
	 *  is made thinner where one would lie in it (the row below the held cloth pushed out a centimetre is a step round the garment). Swinging: the others: what is far from all of
	 *  them is left out */
	void FitClothBody(FClothWearer& Wearer, const MwhSec::FMeshRead& Read, TConstArrayView<FVector3f> Barely, TConstArrayView<FVector3f> Swinging) const;
	/** ... and, for a garment with hanging sleeves, the arms: from the shoulder to the wrist, a little thinner where a particle at rest (Free: those that may move) lies nearer */
	void FitClothArms(FClothWearer& Wearer, const MwhSec::FMeshRead& Read, TConstArrayView<FVector3f> Free) const;
	/** ... and, for cloth that swings as low as the feet (Swinging: its particles at rest), each foot: ankle, heel, ball and toes (mwh.Cloth.Drape.Feet) */
	void FitClothFeet(FClothWearer& Wearer, const MwhSec::FMeshRead& Read, TConstArrayView<FVector3f> Swinging) const;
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
		/** The regions' softness to take on before the first step (SetRegionSoftnesses) */
		TArray<FMwhSecRegionHold> Softness;

		void Solve()
		{
			if (!Softness.IsEmpty())
			{
				Flesh.SetRegionSoftnesses(Softness);
				Softness.Reset();
			}
			Flesh.Step(Pose, Settings);
		}
	};
	TSharedPtr<FShared> Shared;
	UE::Tasks::FTask Task;
	/** A solve was launched and may still run */
	bool bTaskLaunched = false;
	/** What SetRegionSoftnesses was given since the last solve was launched, in order: the next one takes it on */
	TArray<FMwhSecRegionHold> SoftnessToSet;
	/** A frame's result waits to be given to the body mesh (at the end of the frame, whoever waited for the solve meanwhile) */
	bool bResultPending = false;

	bool bActive = false;
	bool bHandContacts = false;
	bool bDebug = false;
	FString LastClothColliders;
	bool bRestDirty = false;
	bool bBasisDirty = false;
	bool bLoggedFailure = false;
	/** The time step of the tick before (the pose a tick reads is that step's: mwh.Sec.PoseStep) */
	float LastTickDeltaTime = 0.f;
	/** mwh.Sec.Tune as it was last applied to the solver's regions */
	FString AppliedTune;
	/** The bones the solver's skin matrices are for (slots), as indices into the mesh's reference skeleton, and their
	 *  inverse reference matrices as the mesh is skinned with now */
	TArray<int32> SlotBones;
	TArray<FMatrix44f> SlotRefInverse;
	TArray<FMwhSecBodyCapsule> BodyCapsules;
	TArray<FMwhSecSkinPoint> SkinPoints;
	bool bFreeRadiiFound = false;
	TSharedPtr<const FMwhSecLimbFixData, ESPMode::ThreadSafe> LimbFixData;
	/** SetLimbGarment's arrays (empty: bare) */
	TArray<float> LimbTrunkStandoff;
	TArray<float> LimbSleeveStandoff;
	TSharedPtr<FExternalMorphSet> MorphSet;
	int32 MorphSetId = INDEX_NONE;
	/** The set for a committed shape, on its way (mwh.Sec.BasisTask): made by a task from the body's rest shape while the set before it is drawn with, as it is through a slider's drag */
	struct FBasisMade
	{
		TSharedPtr<FExternalMorphSet> Set;
		int32 Deltas = 0;
	};
	UE::Tasks::TTask<FBasisMade> BasisTask;
	void TakeBasis();
	int32 NumMorphDeltas = 0;
	FMwhSecStats LastStats;
	float FrameGameMs = 0.f;
	/** How long FinishSolveForGarments waited for the frame's solve (ms; counted with the end of the frame's wait) */
	float FrameWaitMs = 0.f;
	uint64 DebugFrame = 0;
};

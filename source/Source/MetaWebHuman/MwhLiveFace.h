#pragma once

#include "Engine/TimerHandle.h"
#include "GameFramework/Actor.h"
#include "MwhBodyModel.h"
#include "MwhCharacterFile.h"
#include "MwhFaceModel.h"
#include "MwhOutfitFit.h"
#include "MwhWardrobeTypes.h"
#include "MwhWebPrefetch.h"
#include "Tasks/Task.h"
#include <atomic>
#include "Templates/Function.h"
#include "MwhLiveFace.generated.h"

class FMwhFaceRig;
class FMwhMocapSolver;
struct FMwhLivePose;
class FRigLogic;
class IDNAReader;
class UAnimSequence;
class UDNA;
class UGroomComponent;
class UMwhHairSimComponent;
class UMaterialInstanceDynamic;
class USkeletalMesh;
class USkeletalMeshComponent;
class UMwhAnimInstance;
class UMwhAnimLibrary;
class UMwhBodyAppearance;
class UMwhBodyKit;
class UMwhFaceAppearance;
class UMwhFaceClip;
class UMwhFacePreset;
class UMwhFaceVertexMap;
class UMwhSecFleshAsset;
class UMwhSecondaryComponent;
class UTexture;
class UTexture2D;

/** The secondary motion's cost in the last frame (ms; MwhLiveSecondary.cpp) */
struct FMwhSecondaryFrame
{
	/** The soft tissue's solve on its worker, the game thread's part, the end-of-frame wait for the solve */
	float FleshMs = 0.f;
	float GameMs = 0.f;
	float WaitMs = 0.f;
	/** The tissue's largest displacement at the end of the frame (cm) */
	float MaxDisplacementCm = 0.f;
	/** The limb fix in the body's animation (with RigLogic's second evaluation where it changed an arm) */
	float LimbFixMs = 0.f;
	/** The garments' Chaos cloth (its own measure of its task) and its particles */
	float ClothMs = 0.f;
	int32 ClothParticles = 0;
	bool bActive = false;
};
struct FMwhFaceRigLayout;
struct FMwhLiveFaceMailbox;
/** Runs before the body's and the face's poses of a frame are evaluated (AMwhLiveFace::BeforePose) */
struct FMwhBeforePoseTick : public FTickFunction
{
	class AMwhLiveFace* Target = nullptr;
	virtual void ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent) override;
	virtual FString DiagnosticMessage() override { return TEXT("AMwhLiveFace::BeforePose"); }
	virtual FName DiagnosticContext(bool bDetailed) override { return FName(TEXT("MwhLiveFace_BeforePose")); }
};
struct FMwhRigRequest;
struct FMwhRigResult;
struct FStreamableHandle;

/** Timings of edits, in milliseconds */
struct FMwhEditTimings
{
	TArray<double> Evaluate;   // SetGizmo + Evaluate + EvaluateGizmos (worker task)
	TArray<double> Build;      // vertex map + tangents into the render buffer layout (worker task)
	TArray<double> Upload;     // CPU copy + GPU buffer writes (render thread)
	TArray<double> Latency;    // request issued -> buffers written
	TArray<double> FrameMs;    // game frame times while the edit ran
	void Reset();
	void Append(const FMwhEditTimings& Other);
};

/** A job on the models' task (export, Docs/IMPORT_EXPORT.md): it runs after every request queued before it, on the task that owns the
 *  face and body models (Run), and tells the game thread afterwards (Done) */
struct FMwhModelJob
{
	TFunction<void(FMwhFaceModel& Face, FMwhBodyModel* Body, FMwhFaceRig& Rig)> Run;
	TFunction<void()> Done;
};

/** One queued model request: a face request, a body request (the face then follows the body), a rig, or a job */
struct FMwhLiveRequest
{
	FMwhFaceRequest Face;
	TSharedPtr<FMwhBodyRequest> Body;
	TSharedPtr<FMwhRigRequest> Rig;
	TSharedPtr<FMwhModelJob> Job;
};

/** Per limb of a garment's pose correctives: the body's bones it is read from (the trunk it hangs from, its root and next joints) and the trunk's inverse reference matrix */
struct FMwhOutfitLimbJoints
{
	int32 Trunk = INDEX_NONE;
	int32 Root = INDEX_NONE;
	int32 Next = INDEX_NONE;
	FMatrix TrunkReferenceInverse = FMatrix::Identity;
};

/** What a new fit of a garment would change: nothing (it would be made from what the last one was made from), only how it lies under the garments over it, or its own shape */
enum class EMwhOutfitRefit : uint8 { None, Under, Own };

/**
 * One garment worn (Docs/CYCLE6.md, "Wardrobe and cloth"): the layer it is worn on (MwhWardrobe::LayerTop, LayerBottom, LayerShoes, LayerOuter) with its
 * own component, fetch, size, fit, weights, correctives, trim and cloth. Until cycle 6 these were AMwhLiveFace's own members (one outfit); the
 * code that runs per garment reads them through AMwhLiveFace::OL, the layer being worked on (ForEachOutfitLayer, FScopedOutfitLayer).
 * Its UObjects are kept by AMwhLiveFace::AddReferencedObjects; its component is one of AMwhLiveFace::OutfitComponents.
 */
struct FMwhOutfitLayer
{
	/** The layer's index, and its component (a leader-pose follower of the body) */
	int32 Index = 0;
	USkeletalMeshComponent* OutfitComponent = nullptr;
	/** The outfit being worn: picked, fetched and fitted (its size's mesh OutfitMesh); and the one the component shows (they differ while
	 *  another outfit or size is fitted and waits for its textures: the one shown stays until the new one is fitted) */
	TObjectPtr<UMwhOutfit> WornOutfit;
	/** The outfit picked after it whose asset is in and a size of which is on its way (null: none). Until that size is in (OnOutfitSizeLoaded) WornOutfit, OutfitMesh and all
	 *  that belongs to them stay the garment on screen: it keeps its trim and its pose correctives and is fitted to a changed body */
	TObjectPtr<UMwhOutfit> NextOutfit;
	TObjectPtr<USkeletalMesh> OutfitMesh;
	TObjectPtr<UMwhOutfit> ShownOutfit;
	/** The worn size: its mesh and its RBF; and the size a running fit reads */
	TObjectPtr<UMwhOutfitSizeData> WornSizeData;
	TObjectPtr<UMwhOutfitSizeData> FittingSizeData;
	/** ... and its mesh: the fit's task reads its skin weights and makes the ones it is to have */
	TObjectPtr<USkeletalMesh> FittingMesh;
	/** The size whose mesh is being read on a task (its shape as cooked and its surface, FMwhOutfitRead), before it can be fitted; the mesh stays while it is
	 *  (AddReferencedObjects: the load that brought it can be let go before the task is done) */
	TObjectPtr<USkeletalMesh> ReadingMesh;
	UE::Tasks::TTask<TSharedPtr<struct FMwhOutfitRead>> OutfitReadTask;
	/** The body hidden-face map of the outfit on screen: its size's own (a legacy garment's), else the outfit's. Set when the size is shown */
	TObjectPtr<UTexture2D> ShownBodyHiddenFaces;
	/** The outfit or size load in flight had to fetch (only a fetch shows the loading sign; a size in memory is a refit) */
	bool bOutfitFetching = false;
	TSharedPtr<FStreamableHandle> OutfitLoad;
	/** The outfit (or size) fetched now; the outfit wanted while another fetch runs waits for it (bOutfitPickQueued) */
	FString OutfitLoading;
	bool bOutfitPickQueued = false;
	/** What the layer wore before the pick being fetched, put back if it cannot be loaded */
	FMwhWornItem OutfitBefore;
	int32 OutfitRetries = 0;
	double OutfitRequestedAt = 0.0;
	/** As a groom slot's prefetch, FailuresAtLoad and StalledSince, for the outfit's fetch (its asset, or OutfitSizeLoading's) */
	int32 OutfitPrefetch = 0;
	bool bOutfitPrefetching = false;
	int64 OutfitPrefetchLoaded = 0;
	int64 OutfitPrefetchTotal = 0;
	int32 OutfitFailuresAtLoad = 0;
	double OutfitStalledSince = -1.0;
	/** Since when the fitted outfit waits for its textures (negative: not waiting), and whether a body drag hides it */
	double OutfitTexturesSince = -1.0;
	/** The texture that wait was still waiting for last (the log's line when it ends) */
	FString OutfitTextureLastPending;
	bool bOutfitHeldForDrag = false;
	/** The worn size's last fit is uploaded (its weights wait in PendingOutfitWeights until it is on the component), and a fit of the outfit on
	 *  screen has been shown */
	bool bOutfitFitReady = false;
	bool bOutfitFitShown = false;
	/** Since when a new top waits for the bottom under it (AMwhLiveFace::WaitsForBottom; negative: it does not), whether it waits to go (GoesWithBottom) and not to come on, and whether the
	 *  lift of the fit on screen over that one was stopped */
	double OutfitWaitsSince = -1.0;
	bool bOutfitWaitsToGo = false;
	bool bOutfitLiftCut = false;
	/** Trousers: how far the fit on screen is pressed in at most (cm, MwhOutfitFit::PressUnder) under a dress or a blouse: further than what lies over them asks for (AMwhLiveFace::BottomPressCm), they are not seen */
	float OutfitPressedCm = 0.f;
	/** The hanging garment on screen came on while the garments over it were changed: its cloth was shaped under others (AMwhLiveFace::ShapeDrapedLimits) than its fit was made under, and it is owed
	 *  another fit (OutfitRefitNeed) */
	bool bOutfitClothOther = false;
	TArray<TArray<FSkelMeshSkinWeightInfo>> PendingOutfitWeights;
	/** ... as the component takes them, made by the fit's task (none: made in ApplyOutfitWeights) */
	TSharedPtr<struct FMwhReadyWeights> ReadyOutfitWeights;
	double OutfitFitStartedAt = 0.0;
	/** The outfit's LOD0 skin weights as the GPU skins it (dumps) */
	TArray<FSkelMeshSkinWeightInfo> OutfitWeightsLod0;
	/** Per LOD, per triangle of the fitted size: the pieces mwh.Outfit.HideUv hides (bit 7: always; bit L: while limb L is raised) */
	TArray<TArray<uint8>> OutfitHiddenSides;
	/** The meshes of the garments over this one that part of OutfitHiddenSides was cut for: that part is drawn as soon as one of them is not on screen (IsOutfitCutCovered) */
	TArray<TWeakObjectPtr<USkeletalMesh>> OutfitCutFor;
	TWeakObjectPtr<USkeletalMesh> OutfitTrimMesh;
	uint8 OutfitTrimShown = 0;
	bool bOutfitTrimDirty = false;
	/** The arms raised past the angle the pieces of mwh.Outfit.HideUv that end in @up are hidden from, in the last tick (bit L: limb L, 0 left, 1 right) */
	uint8 OutfitArmsUp = 0;
	/** The pose correctives: the task that makes a fit's (for which mesh; Cancel: it may stop, a newer fit waits), a fit that waits for it, and the ones that are blended in: those of the garment's fit on
	 *  screen, or until they are made those of the fit before it on the same mesh, whose moves suit the new shape nearly as well (none: the garment is plain skinned) */
	TSharedPtr<std::atomic<bool>> OutfitCorrectiveCancel;
	TWeakObjectPtr<USkeletalMesh> OutfitCorrectiveMesh;
	UE::Tasks::TTask<TSharedPtr<struct FMwhOutfitCorrectiveResult>> OutfitCorrectiveTask;
	bool bOutfitCorrectiveRunning = false;
	TSharedPtr<const struct FMwhOutfitFitResult> OutfitCorrectiveWanted;
	TSharedPtr<const TArray<TArray<FSkelMeshSkinWeightInfo>>> OutfitCorrectiveWantedWeights;
	/** The fit whose correctives wait for its weights to be on the mesh (ApplyOutfitWeights: they are made from the weights as the GPU has them) */
	TSharedPtr<const struct FMwhOutfitFitResult> OutfitCorrectiveFit;
	TSharedPtr<const struct FMwhOutfitCorrectiveResult> OutfitCorrectives;
	TArray<FMwhOutfitLimbJoints> OutfitLimbJoints;
	/** [Limb][Pose]: the key poses' weights now (the blend), and per LOD what its position buffer holds: the fitted shape, the blend, or a blend from before */
	TArray<TArray<float>> OutfitCorrectiveWeights;
	/** The shape the correctives are added to: per LOD the positions of the fit on screen (empty: it wants none), and its serial */
	TArray<TArray<FVector3f>> OutfitShownShape;
	int32 OutfitShownSerial = 0;
	/** Since when there are correctives after none (seconds): they come in over mwh.Outfit.CorrectiveFadeMs */
	double OutfitCorrectivesSince = 0.0;
	/** The weights the tick makes (UpdateOutfitCorrectives), in the arrays of the weights before */
	TArray<TArray<float>> OutfitCorrectiveScratch;
	TArray<uint8> OutfitCorrectedLods;
	/** World time the first fit of a pick was shown (its first frame on screen comes after); negative once measured */
	double OutfitShownWorldTime = -1.0;
	double OutfitLoadMs = 0.0;
	double OutfitFirstFrameMs = -1.0;
	int32 OutfitSize = INDEX_NONE;
	int32 OutfitSizeLoading = INDEX_NONE;
	/** What the wardrobe said when OutfitSize was picked (FMwhWornItem::Size; "": the size for the body), said again when another size cannot be loaded */
	FString OutfitSizeAsked;
	/** The outfit mesh's cooked buffers (the fit always starts from them) */
	TSharedPtr<const TArray<FMwhFaceLodLayout>> OutfitRest;
	/** The worn size's surface (welded vertices and neighbours) for relaxing its transferred skin weights; per mesh, built once */
	TSharedPtr<const MwhOutfitFit::FTopology> OutfitTopology;
	/** The LOD0 positions of the garment on screen as fitted (dumps, the hair's and the limb fix's garment standoffs, what the other layers' garments are fitted to), and a count of the
	 *  fits that set them. A fit's shape comes here with it on screen (PublishOutfitShape), not before: a new garment's textures can take seconds longer than its fit */
	TArray<FVector3f> OutfitLod0;
	int32 OutfitLod0Serial = 0;
	/** The body it was fitted to (AMwhLiveFace::BodySurfaceSerial) */
	int32 OutfitLod0Body = INDEX_NONE;
	/** Which of OutfitLod0's vertices swing (the outer layer's garment, bDrapes: AMwhLiveFace::AppendLayerVertices), made at that serial */
	mutable TArray<uint8> OutfitSwings;
	mutable int32 OutfitSwingsSerial = INDEX_NONE;
	/** The lowest point of OutfitLod0 (cm, the body's space) and the serial it was found for (AMwhLiveFace::UpdateFloorLift) */
	float OutfitLod0MinZ = 0.f;
	int32 OutfitLod0MinZSerial = -1;
	/** The same as it is fitted on its own, before it was kept inside the garments over it: what those are lifted over (MwhOutfitFit::LiftOver) */
	TArray<FVector3f> OutfitOwnLod0;
	TArray<MwhOutfitFit::FWeights> OutfitOwnWeights;
	/** The fit in the size mesh's buffers: what it was made from (OutfitRefitNeed; none: as cooked, or another size's), and until it is on screen its shape */
	TSharedPtr<const struct FMwhOutfitFitInputs> OutfitFitInputs;
	TSharedPtr<struct FMwhOutfitFitResult> OutfitToPublish;
	/** The share of the breasts' bones (clavicle_pec_l, _r) in the garment's skin over them, as last fitted (0: it is not over them) */
	float OutfitChestWeight[2] = { 0.f, 0.f };
	/** Whether the body's skin weights were transferred in the last fit, and how many vertices it relaxed */
	bool bOutfitWeightsTransferred = false;
	int32 OutfitRelaxed = 0;
	UE::Tasks::TTask<TSharedPtr<struct FMwhOutfitFitResult>> OutfitFitTask;
	bool bOutfitFitRunning = false;
	bool bOutfitFitWanted = false;
	/** A fit left out because the garment is going, under a frozen picture (SetCharacterHeld): made after the hold if the garment is on screen still */
	bool bOutfitFitAfterHold = false;
	/** The fit wanted, and the one running, change the garment's own shape (EMwhOutfitRefit::Own): the garments over it wait for it (IsOutfitFitHeld) */
	bool bOutfitOwnWanted = false;
	bool bOutfitFittingOwn = false;
	/** An outfit picked before the body was there: its size is chosen once the body is */
	bool bOutfitPickWanted = false;
	int32 OutfitFitSerial = 0;
	TArray<double> OutfitFitMs;
	/** The last fit's simulation meshes (per clothing asset of OutfitMesh: positions and skin weights), not yet applied */
	TSharedPtr<struct FMwhOutfitClothFit> PendingOutfitCloth;
	/** ... as they are to be put on, made by a task before the fit is shown (AMwhLiveFace::IsOutfitClothReady; how often for this fit), and the mesh and the outfit it reads */
	TSharedPtr<struct FMwhClothOrder> ClothOrder;
	UE::Tasks::FTask ClothTask;
	int32 ClothOrders = 0;
	TObjectPtr<USkeletalMesh> ClothMesh;
	TObjectPtr<UMwhOutfit> ClothOutfit;
	/** The mesh came on the component without its cloth's simulation, which is made once the fitted cloth is in its assets */
	bool bClothStartOwed = false;

	/** The outfit a size is picked and fetched for: the one picked last whose asset is in */
	UMwhOutfit* PickedOutfit() const { return NextOutfit ? NextOutfit.Get() : WornOutfit.Get(); }
};

/**
 * A MetaHuman that can be edited live. Owns the Creator face core and, from its first use, the body core (both run on one
 * background task at a time) and writes each evaluation into the cooked meshes' vertex buffers: LOD0 while a handle or
 * slider is dragged, every LOD when it is released. The body rebinds its skeleton (a reference pose override) so
 * animation plays on the new body; the face follows the body's pose (leader pose) on a reference pose that matches it.
 * The mesh assets are written in place: give this actor meshes no other component uses.
 */
UCLASS(Config = Game)
class METAWEBHUMAN_API AMwhLiveFace : public AActor
{
	GENERATED_BODY()

public:
	AMwhLiveFace();

	/** The cooked face mesh (its LODs allow CPU access, so the vertex buffers keep a CPU copy) and its baked vertex map */
	UPROPERTY(Config, EditAnywhere, Category = "Live Face")
	FSoftObjectPath FaceMeshPath;

	UPROPERTY(Config, EditAnywhere, Category = "Live Face")
	FSoftObjectPath VertexMapPath;

	/** Face model data, relative to the engine directory (MwhCore stages these as loose files) */
	UPROPERTY(Config, EditAnywhere, Category = "Live Face")
	FString IdentityTemplateDir;

	UPROPERTY(Config, EditAnywhere, Category = "Live Face")
	FString FaceDnaFile;

	UPROPERTY(Config, EditAnywhere, Category = "Live Face")
	FString BodyDnaFile;

	/** The body: what is loaded on first use (mesh, maps, material, animations) and the body model's data folders */
	UPROPERTY(Config, EditAnywhere, Category = "Live Body")
	FSoftObjectPath BodyKitPath;

	UPROPERTY(Config, EditAnywhere, Category = "Live Body")
	FString BodyTemplateDir;

	UPROPERTY(Config, EditAnywhere, Category = "Live Body")
	FString FixedBodiesDir;

	/** The face-rig model's files (Tools/rig_data.py) and the Creator's body mesh DNA, relative to the project content folder */
	UPROPERTY(Config, EditAnywhere, Category = "Live Rig")
	FString RigModelDir;

	UPROPERTY(Config, EditAnywhere, Category = "Live Rig")
	FString BodyArchetypeDnaFile;

	/** What the face reads of the default body (its joints, head vertices and seam normals: mwh.facebodydump writes it), relative to
	 *  the project content folder: the first face is the one the body gives it, before the body itself is loaded */
	UPROPERTY(Config, EditAnywhere, Category = "Live Face")
	FString DefaultBodyFile;

	/** The animation preview's clips (loaded when the preview is first opened) */
	UPROPERTY(Config, EditAnywhere, Category = "Live Rig")
	FSoftObjectPath AnimLibraryPath;

	/** The Creator's wardrobe: its grooms and its outfits (small lists, loaded at start; every item loads when it is picked) */
	UPROPERTY(Config, EditAnywhere, Category = "Live Wardrobe")
	FSoftObjectPath GroomLibraryPath;

	UPROPERTY(Config, EditAnywhere, Category = "Live Wardrobe")
	FSoftObjectPath OutfitLibraryPath;

	/** One groom component per slot (EMwhGroomSlot), attached to the face and bound to its mesh */
	UPROPERTY(VisibleAnywhere, Category = "Live Wardrobe")
	TArray<TObjectPtr<UGroomComponent>> GroomComponents;

	/** Per groom slot, the CPU simulation of a groom the Creator simulates (the MwhHairSim plugin), where Epic's Niagara groom
	 *  solver cannot run (r.HairStrands.Simulation 0: the browser); made the first time such a groom is worn in the slot */
	UPROPERTY(VisibleAnywhere, Category = "Live Wardrobe")
	TArray<TObjectPtr<UMwhHairSimComponent>> HairSimComponents;

	/** The garments worn: per layer (MwhWardrobe::NumOutfitLayers) the size's mesh, fitted to the body, a leader-pose follower of the body */
	UPROPERTY(VisibleAnywhere, Category = "Live Wardrobe")
	TArray<TObjectPtr<USkeletalMeshComponent>> OutfitComponents;

	/** The pose the garments follow: the body's, with the breasts' bones moved by the tissue's swing (mwh.Outfit.FollowTissue) */
	UPROPERTY(VisibleAnywhere, Category = "Live Face")
	TObjectPtr<class UMwhGarmentPoseComponent> GarmentPose;

	UPROPERTY(VisibleAnywhere, Category = "Live Face")
	TObjectPtr<USkeletalMeshComponent> FaceComponent;

	UPROPERTY(VisibleAnywhere, Category = "Live Body")
	TObjectPtr<USkeletalMeshComponent> BodyComponent;

	/** The Creator's preview materials on the face and their appliers */
	UPROPERTY(VisibleAnywhere, Category = "Live Face")
	TObjectPtr<UMwhFaceAppearance> Appearance;

	/** The Creator's body preview material and its appliers */
	UPROPERTY(VisibleAnywhere, Category = "Live Body")
	TObjectPtr<UMwhBodyAppearance> BodyAppearance;

	/**
	 * Secondary motion, beyond the Creator (the MwhSecondary plugin; MwhLiveSecondary.cpp, Docs/SM_INTEGRATION.md): the
	 * body's soft tissue (its size read from the body's shape), the limb fix in the body's animation, the body's colliders
	 * given to the simulated grooms, and the worn garment's Chaos cloth meeting the body and its tissue
	 */
	UPROPERTY(VisibleAnywhere, Category = "Live Body")
	TObjectPtr<UMwhSecondaryComponent> Secondary;

	/** The body mesh's flesh asset (MwhSecBuild), in the body's folder: fetched with the body */
	UPROPERTY(Config, EditAnywhere, Category = "Live Body")
	FSoftObjectPath FleshAssetPath;

	enum class EStatus : uint8 { Loading, Ready, Failed };
	EStatus GetStatus() const { return Status; }
	const FString& GetStatusText() const { return StatusText; }
	double GetLoadingSeconds() const;

	/** Handle (gizmo) positions in world space, where the character stands now (the turntable's turn, the lift of a sole); empty until ready */
	TArray<FVector> GetGizmoWorldPositions() const;
	/** Where the camera orbits: the middle of the handles once ready, the mesh bounds before */
	FVector GetFaceCenter() const;

	/** Head Sculpt landmarks (the Creator's markers) in world space; empty until ready */
	TArray<FVector> GetLandmarkWorldPositions() const;
	/** The face mesh's transform: the space the model's handles, landmarks and rays are in (a handle's axes are this transform's) */
	FTransform GetFaceTransform() const;
	/** The first point of the face's or the body's LOD0 triangles (as shown: the pose an animation gives the body) that a world ray meets
	 *  (MwhLivePick.cpp); bOutBody says whether it is the body's */
	bool RaycastMeshes(const FVector& Origin, const FVector& Direction, FVector& OutHit, bool* bOutBody = nullptr) const;
	/** The head's vertex a new landmark would take on this world ray, and the skin's normal there (the face model's own choice, SelectFaceVertex: of the
	 *  triangle the ray meets first, the corner nearest the hit); false where the ray meets no skin of the head, or an eyeball, a tooth or the body
	 *  first (the lash cards and the clear shell of the eye stop no ray) */
	bool PickFaceVertex(const FVector& Origin, const FVector& Direction, FVector& OutVertex, FVector& OutNormal) const;
	/** Which of these world points the head itself hides from Eye, each drawn Nearer cm towards it: by the skin, the eyeballs and the teeth in their rest pose.
	 *  Reach: how far round its point (cm) a marker is looked for; one of which a part shows is not hidden. A point at zero counts as hidden. About a millisecond. False (and nothing in the list): the head's triangles are not there */
	bool FindHiddenByHead(const FVector& Eye, TConstArrayView<FVector> Points, float Nearer, float Reach, TArray<bool>& OutHidden) const;
	/** Another number whenever the face on screen has other vertices, a drag's steps included */
	uint32 GetFaceShapeSerial() const { return FaceShapeSerial; }

	/** Editing (game thread). A drag moves one handle by a world-space offset from where the drag began. bLandmark: the handle is a Head Sculpt
	 *  landmark (Gizmo is its index in GetLandmarkWorldPositions). Mode, for a region's handle: the Creator's Move tool modes (0 position
	 *  by the offset, 1 rotation by the turn, 2 scale by the gain) */
	bool BeginDrag(int32 Gizmo, bool bLandmark = false, uint8 Mode = 0);
	/** What stops a drag from starting now (a short reason for the log: face_not_ready, dragging, edit_committing, body_editing; none) */
	FString GetDragBlock() const;
	void UpdateDrag(const FVector& WorldOffset);
	/** A rotation drag's turn since it began (degrees about the face mesh's X, Y, Z, right-handed) and a scale drag's gain, by the same
	 *  speed the position drag has (the Creator's gizmo delta functions) */
	void UpdateDragTurn(const FVector& TurnDegrees);
	void UpdateDragScale(float Gain);
	void EndDrag();
	bool IsDragging() const { return DragGizmo != INDEX_NONE; }
	/** The held drag (not a blend) moves, turns or scales its handle: a press alone does not */
	bool HasDragChange() const { return !LastDragDelta.IsNearlyZero(1.0e-5f) || !LastDragTurn.IsNearlyZero(1.0e-4f) || !FMath::IsNearlyZero(LastDragScale, 1.0e-5f); }
	/** Randomize, ResetFace, AlignNeckToBody and the landmarks' edits start now; false while a drag is held or the last edit is still being committed (they
	 *  would do nothing) */
	bool CanTakeEdit() const { return Status == EStatus::Ready && !IsDragging() && !bTimingEdit; }
	int32 GetDragGizmo() const { return DragGizmo; }
	void Randomize(float Magnitude);
	void ResetFace();
	/** The Creator's Align Neck to Body (its ResetFaceNeck): the neck region reverted to the body's */
	void AlignNeckToBody();
	/** Head Sculpt: Ctrl + click on the face adds a landmark where the world ray meets it; on a landmark removes that one */
	void AddLandmarkAtRay(const FVector& WorldOrigin, const FVector& WorldDirection);
	void RemoveLandmark(int32 Index);

	/** The look (skin, makeup, eyes, teeth, eyelashes, face evaluation): materials at once, geometry through the model */
	const FMwhFaceLook& GetLook() const { return Look; }
	void SetLook(const FMwhFaceLook& NewLook);
	/** The look the skin materials get: the look, with the Sports Set's print when that item of the clothing list is worn
	 *  (MwhUnderwear::SportsSetItem; the look itself keeps the skin's own underwear style) */
	FMwhFaceLook WornLook() const;
	/** The skin materials again, after the worn clothing changed (the Sports Set's print comes or goes) */
	void RefreshUnderwear();
	/** A Creator preset: its face state, its look, and its body once the body is loaded (the show-teeth expression stays); what it wears, its own clothes
	 *  too as the Creator's InitializeFromPreset copies them, unless bOwnOutfit is false (the character a visitor arrives with: the Sports Set alone) */
	void LoadPreset(const UMwhFacePreset& Preset, bool bOwnOutfit = true);
	/** Import and export (Docs/IMPORT_EXPORT.md): a character file's character exactly as it was saved (its face and body states when it
	 *  has them, its look including the underwear, what it wears including the outfit); a state it does not hold leaves that one as it is */
	void LoadDocument(const FMwhCharacterDocument& Document);
	/** What the character is now as a document (look, wardrobe and the faces' and body's states; the body's when it is loaded); the
	 *  name and the light rotation are the caller's */
	void CaptureDocument(FMwhCharacterDocument& OutDocument) const;
	/** The face fitted to a face DNA (the file's bytes), committed at every LOD; OnDone says "" or why the DNA does not fit (plain words).
	 *  Alignment: 0 none, 1 translation, 2 rotation and translation, 3 scaling and translation, 4 all (FMwhFaceRequest::DnaAlignment); bAdaptNeck: as there */
	void ImportFaceDna(const TSharedPtr<const TArray<uint8>>& Bytes, uint8 Alignment, bool bDropHighFrequency, int32 VariantBeforeFit, bool bAdaptNeck, TFunction<void(const FString&)> OnDone);
	/** The face fitted to meshes instead (FMwhFaceRequest::TargetParts: DNA mesh index -> its vertices), as ImportFaceDna */
	void ImportFaceMeshes(const TSharedPtr<const TMap<int32, TArray<FVector3f>>>& Parts, uint8 Alignment, bool bAdaptNeck, TFunction<void(const FString&)> OnDone);
	/** The body fitted to a body DNA or a mesh, or its mesh and joints replaced by the file's (Request: what FitToDna takes), committed; the body must be
	 *  loaded (IsBodyReady) */
	void ImportBody(FMwhBodyRequest&& Request, TFunction<void(const FString&)> OnDone);
	/** The look's geometry (face texture variant, evaluation settings, eyelashes, teeth) pushed to the face model again; bFittedHead: after the head was
	 *  fitted to a file, whose size and shape count as they are (Head Scale and Global Delta go back to 1); bOwnRig: and whose fine shape does too (High
	 *  Frequency Delta goes to 0, as the Creator's import leaves it): the rig it came with is made for these very points */
	void ReapplyLookGeometry(bool bFittedHead = false, bool bOwnRig = false);
	/** Runs Run on the models' task once everything queued before it is done (it may read both models), then Done on the game thread.
	 *  The rig object is the one the animation preview uses (its prediction is kept for the face as it was last rigged) */
	void RunModelJob(TFunction<void(FMwhFaceModel&, FMwhBodyModel*, FMwhFaceRig&)> Run, TFunction<void()> Done);
	/** Asks the models whether a character's serialized states load (a state that is empty is not asked about); OnDone gets "" or what is wrong, in plain words,
	 *  and whether the body is one of its own under a fixed type: it loads with its type set to blendable (its last byte MwhBodyTypes::NumFixed) */
	void ValidateStates(const TArray<uint8>& FaceState, const TArray<uint8>& BodyState, TFunction<void(const FString&, bool)> OnDone);
	/** The model's folder, the body archetype DNA and the rigs the character came with, which a rig request names (export asks the rig for the DNAs with them) */
	void FillRigPaths(FMwhRigRequest& Request) const;
	/** Whether the body model is loaded and no request is in flight (a saved or exported character is the one on screen) */
	bool IsBodyReady() const { return BodyStatus == EBodyStatus::Ready; }
	/** Queues a change of the committed face (requests with the same non-zero key replace each other while queued) */
	void ApplyFaceEdit(const FMwhFaceEdit& Edit, uint32 CoalesceKey = 0, bool bExpressionOnly = false);
	/** The committed face, serialized (FState::Serialize): for saving and for checks */
	TArray<uint8> SerializeFace() const;

	/**
	 * The blend tool: a drag of a region handle (or of every region, Region = INDEX_NONE) towards up to three presets.
	 * States are the presets' serialized face states (null for an empty slot); Option 0 proportions, 1 features, 2 both.
	 */
	bool BeginBlend(int32 Region, const TArray<TSharedPtr<const TArray<uint8>>>& States, uint8 Option, bool bSymmetric);
	void UpdateBlend(const TArray<float>& Weights);
	void EndBlend();
	bool IsBlending() const { return bBlending; }
	UMwhFaceAppearance* GetAppearance() const { return Appearance; }
	UMwhBodyAppearance* GetBodyAppearance() const { return BodyAppearance; }

	// -------------------------------------------------------------------------------------------------------------
	// The body (MwhLiveBody.cpp)

	enum class EBodyStatus : uint8 { None, Loading, Ready, Failed };
	EBodyStatus GetBodyStatus() const { return BodyStatus; }
	const FString& GetBodyStatusText() const { return BodyStatusText; }
	double GetBodyLoadingSeconds() const;
	/** First use: fetches the body kit, then initialises the body model (its files are fetched then) */
	void LoadBody();
	/** After a failed load: tries again (the kit if it did not load, else the body model) */
	void RetryBody();
	/**
	 * The body's first arrival on screen, gated (the controller turns the gate on): once the body model is ready, its first evaluation
	 * (the body appearing, the face attached to it) waits until ReleaseBodyArrival, so the controller can freeze the picture first and
	 * show the body, the face on it and the camera's new place in one frame
	 */
	void SetBodyArrivalGate(bool bOn) { bGateBodyArrival = bOn; }
	bool IsBodyArrivalWaiting() const { return bBodyArrivalWaiting; }
	void ReleaseBodyArrival();
	// -------------------------------------------------------------------------------------------------------------
	// The start's character before the models (MwhLiveEarly.cpp, mwh.Start.Early)

	/** Launches the face model's start (it reads its files from now on); once. BeginPlay leaves it to the controller's first ticks, which know whether a
	 *  character goes on screen before it */
	void StartFaceModel();
	bool IsFaceModelStarted() const { return bFaceModelStarted; }
	/** The caller starts the face model (StartFaceModel); left alone, the actor does it itself after two seconds */
	void LeaveModelStart() { bModelStartLeft = true; }
	/** Puts a preset on screen from the vertices written for it (EarlyFile), without the models: her look, what she wears, the meshes. The face model starts
	 *  once these are in; what the models evaluate until EndEarly is kept, not drawn. Falls back to the ordinary start when the file does not fit */
	void BeginEarly(const UMwhFacePreset& Preset, const FString& File);
	/** Asked for, and not dropped (its download may still be on its way) */
	bool IsEarlyWanted() const { return EarlyStage != EEarly::None; }
	/** On screen, without the models' vertices */
	bool IsEarly() const { return EarlyStage == EEarly::Shown; }
	/** On screen with all she wears and her skin */
	bool IsEarlyWhole() const { return IsEarly() && AreWornPiecesIn(); }
	/** The models' character takes its place, in one frame (what was kept goes on) */
	void EndEarly(const TCHAR* Why);
	/** mwh.earlydump: writes the character on screen, a preset as it comes, for BeginEarly (call while idle) */
	void WriteEarlyFile(const UMwhFacePreset& Preset, const FString& File);
	static FString EarlyFile(const FString& PresetName);

	/** mwh.facebodydump: what the face reads of the body it sits on now, for FMwhFaceModelPaths::DefaultBodyFile (call while idle) */
	void WriteFaceBodyFile(const FString& Path) const;

	/** The parametric body: a slider drag (Begin, any number of Updates, End); Active and Targets per constraint */
	bool BeginBodyConstraints();
	/** A body edit can start now: no drag held, and the last commit uploaded */
	bool CanStartBodyEdit() const;
	/** ... and one of the measurements: their pins and values on screen are the ones of the body it will start from. Not while a request for another body (an Undo,
	 *  Reset Body, a fixed body the first time) waits or is computed: the edit sends every pin as it is shown, and would put the old body's on the new one */
	bool CanStartBodyConstraints() const;
	void UpdateBodyConstraints(const TArray<bool>& Active, const TArray<float>& Targets);
	void EndBodyConstraints();
	/** A one-step change of the constraints (a pin toggled, a typed value) */
	void SetBodyConstraints(const TArray<bool>& Active, const TArray<float>& Targets);
	bool IsBodyEditing() const { return bBodyConstraintDrag || bBodyBlending || bBodyDeltaDrag; }

	/** The body blend tool: a region (INDEX_NONE: every region) towards up to three presets' bodies; Option 0 skeleton, 1 shape, 2 both */
	bool BeginBodyBlend(int32 Region, const TArray<TSharedPtr<const TArray<uint8>>>& States, uint8 Option);
	/** Right after BeginBodyBlend: every step shows the head blended too, all its regions towards these presets' faces by the body's weights (Shift+Ctrl). What is
	 *  committed is the body: the head's own blend (BeginBlend to EndBlend) has to follow it with the same presets and weights */
	void BlendHeadWithBody(const TArray<TSharedPtr<const TArray<uint8>>>& FaceStates, uint8 Option, bool bSymmetric);
	void UpdateBodyBlend(const TArray<float>& Weights);
	void EndBodyBlend();
	bool IsBodyBlending() const { return bBodyBlending; }

	/** A fixed body type (MwhBodyTypes index; Blendable: back to the parametric body), the parametric fit of a fixed one */
	void SetBodyType(int32 Type);
	/** The body asked for last did not load, so the one before it stayed (RevisionBefore: GetBodyRevision before it was asked for): its rig still fits */
	void NoteBodyStayed(int32 RevisionBefore)
	{
		if (RiggedBodyRevision == RevisionBefore)
		{
			RiggedBodyRevision = BodyRevision;
		}
		ImportedBodyRevision = ImportedBodyRevision == RevisionBefore ? BodyRevision : ImportedBodyRevision;
		ImportedWeightsRevision = ImportedWeightsRevision == RevisionBefore ? BodyRevision : ImportedWeightsRevision;
	}
	void ParametricFitBody();
	void ResetBody();
	void SetBodyGlobalDelta(float Delta);
	/** The Global Delta slider: its steps move the body and the face alone (the garment waits as in a measurement's drag), its release commits */
	void BeginBodyDelta();
	void UpdateBodyDelta(float Delta);
	void EndBodyDelta();
	bool IsBodyDeltaHeld() const { return bBodyDeltaDrag; }
	/** Evaluates the body again (e.g. the measurement ranges after bScaleBodyRangesWithHeight changed) */
	void RefreshBody();
	/** The parametric fit of a fixed body is running (the Fit button, or a drag that starts on a fixed body): seconds */
	bool IsFitting() const { return bFitting; }
	double GetFitSeconds() const;
	/** A serialized body state (a preset's) */
	void LoadBodyState(const TArray<uint8>& State);
	TArray<uint8> SerializeBody() const;
	/** Both models' states on the body the app starts with, read as that body came in, before another went on it (a character link's base: every
	 *  visitor has these); taken once, false while they are not there */
	bool TakeStartBodyStates(TArray<uint8>& OutFace, TArray<uint8>& OutBody);
	/** Why a body asked for did not come (a fixed body's file did not load; the body on screen stayed), in plain words; taken once */
	FString TakeBodyProblem();

	/** What the body panel shows (the last committed or live evaluation) */
	const TArray<FMwhBodyConstraint>& GetBodyConstraints() const { return BodyConstraints; }
	int32 GetBodyType() const { return BodyType; }
	float GetBodyGlobalDelta() const { return BodyGlobalDelta; }
	bool bScaleBodyRangesWithHeight = true;
	/** Body region handles in world space */
	TArray<FVector> GetBodyGizmoWorldPositions() const;
	/** The pinned measurements' contours in world space (Show Measurements), one polyline per pinned measurement, in the pose the body shows now:
	 *  a clip that plays on under Body Params takes each ring along with the skin it lies on (mwh.Body.RingsFollowPose) */
	TArray<TArray<FVector>> GetBodyContoursWorld() const;
	/** The model's region name of each body handle ("spine_04", "gluteus", ...); empty until the first evaluation */
	const TArray<FString>& GetBodyGizmoNames() const { return BodyGizmoNames; }
	/** Checks and tools: the body and face LOD0 meshes (positions, UV 0, triangles) written to Saved/MwhP2 */
	void DumpMeshes(const FString& Name) const;
	FVector GetBodyCenter() const;
	/** The viewport toolbar's Clay preview material: the Clay look stays on whatever a body drag does with it */
	void SetClayPreview(bool bOn);
	/** The toolbar's Topology preview material on the face and the body */
	void SetTopologyPreview(bool bOn);
	/** A bone of a skeleton as it is posed now: where it is in the world, the place in the list of the one it hangs from (INDEX_NONE: the list's first), and its
	 *  number in the skeleton */
	struct FDebugBone
	{
		FVector At = FVector::ZeroVector;
		int32 Parent = INDEX_NONE;
		int32 Bone = INDEX_NONE;
	};
	/** The Debug menu's Bones: the body's skeleton, or the face's from the head on */
	void GetDebugBones(TArray<FDebugBone>& Out, bool bBody) const;
	/** The handles' world positions (the face's, then the body's if asked) in the pose the body shows now: an animation frame moves the head's
	 *  with the head bone and each body handle with the skin of the surface it sits on, so a handle stays on the limb it belongs to. With no
	 *  clip playing (or no body yet) these are the rest positions of GetGizmoWorldPositions and GetBodyGizmoWorldPositions. */
	void GetPosedGizmoWorldPositions(bool bWithBody, TArray<FVector>& Out) const;

	/** Animation of the body (the face follows): the kit's animations by name; INDEX_NONE stops (the A pose) */
	TArray<FString> GetAnimationNames() const;
	int32 GetAnimation() const { return AnimationIndex; }
	void PlayAnimation(int32 Index);
	/** Holds the animation at a time (seconds), or lets it play (negative) */
	void SetAnimationTime(float Seconds);
	bool IsAnimationLoading() const { return AnimationLoad.IsValid(); }

	// -------------------------------------------------------------------------------------------------------------
	// The face rig and the animation preview (MwhLiveRig.cpp)

	enum class ERigStatus : uint8 { None, Rigging, Ready, Failed };
	ERigStatus GetRigStatus() const { return RigStatus; }
	/** The face or the body changed since the rig was made (the preview rigs again before it plays) */
	bool IsRigStale() const;
	bool IsRigReady() const { return RigStatus == ERigStatus::Ready && !IsRigStale(); }
	/** The rig on the face has blend shapes (an unedited preset's baked rig); one predicted from the shape has joints only */
	bool HasRigBlendShapes() const { return bMorphActive; }
	/** An edit of the face or the body is in flight (a handle or measurement drag, a blend, a fit, a commit not yet on screen): the revision moves only
	 *  when it ends, yet the body's reference pose is rewritten at every step while RigLogic's neutral joints and the drivers are those of the body before
	 *  it. RigLogic does not drive the face (or the body's correctives) until the edit is over; the rig is then stale, and the preview rigs again */
	bool IsRigHeld() const { return IsDragging() || IsBodyEditing() || bFitting || BodyCommitsInFlight > 0 || IsLookStepOpen(); }
	const FString& GetRigStatusText() const { return RigStatusText; }
	double GetRigSeconds() const;
	/** Rigs the face (and the body's correctives) from the current face and body; loads the body first if needed.
	 *  DumpTag: also writes the model's inputs and predicted values (Saved/MwhP6).
	 *  ReferenceDna (checks only): a cloud rig's DNA file instead of the prediction, its blend shapes shown at held frames or, with bMorph, as
	 *  the face's GPU morph targets weighted by RigLogic (Docs/RIG_ROUND.md) */
	void Rig(const FString& DumpTag = FString(), const FString& ReferenceDna = FString(), bool bMorph = false);
	/** An edit came in, or an undo that waits for the models: the rig being made, if any, stops at its next step (OnRigDone, bCancelled) */
	void CancelRig();

	/** The animation preview: its clips are loaded on first use; playing a clip rigs first when the rig is missing or stale */
	void OpenPreview();
	bool IsPreviewLoading() const;
	const UMwhAnimLibrary* GetAnimLibrary() const { return AnimLibrary; }
	int32 GetPreviewClip() const { return PreviewClip; }
	/** The library row whose face clip plays now, and the one whose body clip plays (INDEX_NONE: none; the body's is PreviewClip unless only a
	 *  face clip plays). The Creator picks them separately (Preview Scene Details' Face Animation and Body Animation) */
	int32 GetPreviewFaceClip() const { return PreviewFaceClip; }
	int32 GetPreviewBodyClip() const { return PlayingAnimation ? PreviewClip : INDEX_NONE; }
	/** The rows picked: the clips that wait for the face's rig, else those that still load, else those that play (INDEX_NONE: none). Under a whole pose
	 *  row, which has no body clip, the body's is Idle's row, whose clip plays there. GetPickedClip: the one row of both, as GetPreviewClip */
	int32 GetPickedFaceClip() const;
	int32 GetPickedBodyClip() const;
	int32 GetPickedClip() const;
	/** A Play button with nothing playing: what was picked starts by itself once it is there (its rig made again if that failed); with nothing picked,
	 *  the library's default clip */
	void PlayPickedClips();
	/** INDEX_NONE stops (the A pose); a row's face and body clips both play */
	void PlayPreviewClip(int32 Index);
	/** A face clip and a body clip, each from its own row (INDEX_NONE: that part does not play; both none stops) */
	void PlayPreviewClips(int32 FaceIndex, int32 BodyIndex);
	/** The visitor's Stop: the A pose, which stays when the preview is opened again (OpenPreview plays its default clip otherwise) until a clip is picked */
	void StopPreview();
	/** What lasts of it: the preview counts as stopped until PlayPreviewClips is given a listed clip */
	void NotePreviewStopped() { bPreviewStopped = true; }
	/**
	 * Whatever poses the body (a preview clip, the hop, a live tracker) calls this when its pose jumps instead of moving there: a clip starts, a tracker
	 * starts or finds the body again after a loss. The soft tissue takes that pose at rest instead of feeling it as a blow, at any play rate, and
	 * with bCloth so does the garment's cloth (the hair finds a jump itself). Otherwise the tissue needs nothing from a driver: it reads the body's
	 * posed bones after the animation every frame, so anything that moves the skeleton moves it, in real time unless a body clip plays faster.
	 */
	void NoteBodyPoseSet(bool bCloth);
	/**
	 * A live driver of the body (a tracker; the webcam's body tracking is the first meant) gives each new sample here: the local transforms of the
	 * bones it drives, by name, taken at SampleTime (seconds, the driver's own clock). The body plays the samples on the driver's clock, a sample and a quarter
	 * behind, blended between the two around that time, as a clip's keys are played: held as they come, a tracker's samples move the skin in steps the soft
	 * tissue feels as blows (Docs/CYCLE3.md, Body and picker: at 15 Hz it took them for poses that were set). bPoseJumped: this sample does not
	 * follow from the last (tracking started, or found the body again after a loss): it is shown at once and the tissue takes it at rest. An empty
	 * sample ends the live drive (the clip, if any, has the bones again).
	 */
	void PushLiveBodyPose(const TArray<FName>& Bones, const TArray<FTransform>& Local, double SampleTime, bool bPoseJumped);
	/** Whether the webcam drives the body now (MwhLiveMocap.cpp) */
	bool IsMocapDriving() const { return bMocapDriving; }
	/** The next clip that starts is held at its face clip's strongest frame (checks: an expression at its height) */
	void HoldPreviewAtPeak() { bHoldAtPeak = true; }
	bool IsPreviewClipLoading() const;
	/** Pauses the clip's clock, or lets it go on from where it stands (a time it is held at is let go too) */
	void SetAnimationPaused(bool bPaused);
	/** Whether the clip stands still: paused, or held at a time (SetAnimationTime: the time bar dragged). Play then has to start it */
	bool IsAnimationPaused() const { return bAnimPaused || AnimationHoldTime >= 0.f; }
	/**
	 * While a tool that reshapes with handles or points is open (Blend, Head Transform, Head Sculpt), the character holds still in its rest pose with a
	 * neutral face: no body clip, no face clip, no webcam, so an edit lands where the pointer is. The Creator does the same by other means: its preview
	 * animation needs a rigged character, and a rigged one has these tools shut (UMetaHumanCharacterEditorMode::OnRiggingStateChanged), so it never
	 * reshapes a moving character. The clip keeps its place and goes on from there when the tool is left; a slider edit elsewhere does not stop it
	 */
	void SetEditPoseHeld(bool bHeld);
	bool IsEditPoseHeld() const { return bEditPoseHeld; }
	/** The character is being put together under a frozen picture (the controller's hold), which stays until nothing is on its way: a rig, seconds of work and the
	 *  first time 125 MB, waits for the hold's end instead of making it longer (Rig, TickAnimation) */
	void SetCharacterHeld(bool bHeld) { bCharacterHeld = bHeld; }
	/**
	 * How far the character stands raised (cm): as far as what it wears goes under its own soles. The legacy shoes were cut with their soles 1.4 to 2.6 cm under
	 * the foot of the body they were made for, whose feet stood on the floor, so a shoe stood in the floor by its sole. The Creator puts the body's lowest point
	 * on the floor (its body state's floor offset) and has no shoes; here the lowest point of the body and what it wears is on the floor (UpdateFloorLift)
	 */
	float GetFloorLift() const { return FloorLiftCm; }
	/** Checks: a legacy garment's own skeletal mesh as Epic made it (its own materials) on the body, posed by it; empty or "off" takes it away */
	void ShowLegacyReference(const FString& MeshPath);
	double GetAnimationTime() const { return AnimTime; }
	/** The preview's play rate (the Creator's Play Rate): 1 is as authored, negative plays backwards */
	void SetAnimationRate(float Rate) { AnimRate = FMath::Clamp(Rate, -10.f, 10.f); }
	float GetAnimationRate() const { return AnimRate; }
	float GetAnimationLength() const;
	/** The number of the clip's last frame, counted from 0 at its own rate (the Creator's animation bar's); 0 without a clip */
	int32 GetAnimationLastFrame() const;
	/** The body's correctives (RigLogic on the body's DNA); off: the helper joints stay as the clip leaves them */
	static bool AreCorrectivesOn();
	/** Turntable: the MetaHuman turns about its vertical axis (degrees per second; 0 stops and faces the front again) */
	/** (a tool with handles holds it, facing front: mwh.Turntable.WaitInTools) */
	void SetTurntable(float DegreesPerSecond);
	float GetTurntable() const { return TurntableSpeed; }
	/** Rig and animation numbers for the test lines */
	void LogRigStats(const FString& Tag) const;
	/** World-space boxes of the head (the face's head mesh as evaluated) and of the whole MetaHuman in its A pose; bFront: as they are with the character
	 *  facing the front, whatever the turntable has turned it by (what a framing takes) */
	FBox GetHeadBounds(bool bFront = false) const;
	FBox GetBodyBounds(bool bFront = false) const;
	/** The middle of the two eyeballs, A pose */
	FVector GetEyesCenter() const;
	/** A LOD0 mesh of the face DNA as committed (A pose), world space; invalid before the face is ready */
	FBox GetDnaMeshBounds(int32 DnaMesh, bool bFront = false) const;
private:
	/** A component's place in the world, without the turntable's turn when bFront */
	FTransform PlaceInWorld(const USceneComponent* Component, bool bFront) const;
	/** GetDnaMeshBounds' last answers (it reads every vertex of the mesh, and the camera asks each frame): good for the same model, the same
	 *  commit of its vertices and the same place of the face in the world */
	struct FDnaMeshBounds
	{
		const void* Model = nullptr;
		int32 Serial = -1;
		FTransform ToWorld;
		FBox Box = FBox(ForceInit);
	};
	mutable TMap<int32, FDnaMeshBounds> DnaMeshBounds;
public:

	// Checks of the face rig (Docs/RIG_ROUND.md): they read, they change nothing
	/** Logs, for every control of a preview clip's face clip whose name has one of the words ("*": all), when it peaks and by how much */
	void ScanClipControls(const FString& ClipName, const TArray<FString>& Words) const;
	/** LOD 0's vertices as the GPU draws them now (the rig's pose, the face's morph targets at their weights): <Tag>_lod0.f32 in Saved/MwhRig,
	 *  float32 x 3 per render vertex in the face component's space; bInfo also writes the rest positions, the strongest bone and the DNA
	 *  vertex of each (<Tag>_lod0_info.json, _rest.f32, _dom.u16, _dna.bin) */
	bool DumpSkinnedFace(const FString& Tag, bool bInfo, FString& OutReport) const;
	/** Offline: a rig pack of a face (Docs/RIG_ROUND.md) from a rig DNA that has blend shapes ("legacy:<file>": a Bridge download's), written to
	 *  OutPath: the DNA without the deltas, the blend shapes as LOD 0's morph buffers */
	bool BuildRigPack(const FString& Name, const FString& SourceDna, const FString& OutPath, FString& OutReport);
	/** Where a face's baked rig is (Content/MwhRig/Packs/<name>.mwhrig); empty when there is none */
	static FString GetRigPackPath(const FString& FaceName);
	/** The preset the face is of (until its face is edited): rigging it uses the preset's baked rig, if it has one */
	void SetPresetKey(const FString& Key)
	{
		if (RigStatus == ERigStatus::Ready && RiggedFaceRevision == PresetFaceRevision && !PresetKey.IsEmpty() && !PresetFaceVertices.IsEmpty())
		{
			// (the rig on the face is this preset's: an Undo that brings its face back brings its number back too, NoteFaceCommitted)
			RiggedPresetKey = PresetKey;
			RiggedPresetVertices = MoveTemp(PresetFaceVertices);
		}
		PresetKey = Key;
		PresetFaceRevision = OwnFaceRevision;
		PresetFaceVertices.Reset();
	}
	/** The preset the face is of now; empty once it was edited (an undo gives it back: MwhSculptHistory.cpp). (The Teeth tool's shown expression is no edit:
	 *  OwnFaceRevision) */
	FString GetPresetKey() const { return OwnFaceRevision == PresetFaceRevision ? PresetKey : FString(); }
	/** The rigs the head and the body came with (From DNA, Import Whole Rig), as their DNA files' bytes; null: the rig is made here. Said once the shapes that
	 *  belong to them are on their way to the models, as a preset's key is; an edit of the head's shape, or of the body's, ends its own */
	void SetImportedRigs(const TSharedPtr<const TArray<uint8>>& Head, const TSharedPtr<const TArray<uint8>>& Body)
	{
		// (another rig for the same shape: the one on the mesh does not count as this character's any more)
		RiggedFaceRevision = RiggedFaceRevision == OwnFaceRevision && GetImportedHeadRig() != Head ? -1 : RiggedFaceRevision;
		RiggedBodyRevision = RiggedBodyRevision == BodyRevision && GetImportedBodyRig() != Body ? -1 : RiggedBodyRevision;
		ImportedHeadRig = Head;
		ImportedHeadRevision = OwnFaceRevision;
		ImportedBodyRig = Body;
		ImportedBodyRevision = BodyRevision;
	}
	TSharedPtr<const TArray<uint8>> GetImportedHeadRig() const { return ImportedHeadRevision == OwnFaceRevision ? ImportedHeadRig : nullptr; }
	TSharedPtr<const TArray<uint8>> GetImportedBodyRig() const { return ImportedBodyRevision == BodyRevision ? ImportedBodyRig : nullptr; }
	/** Looks a head's and a body's rig over before anything changes (null: none): OnDone gets "" or what is wrong, in plain words. bSamePlace: the head must
	 *  stand on that body, or with none on the one on screen (an import; a character's file has its own body beside it) */
	void CheckRigs(const TSharedPtr<const TArray<uint8>>& Head, const TSharedPtr<const TArray<uint8>>& Body, bool bSamePlace, TFunction<void(const FString&)> OnDone);
	/** Counts what changes the body for good (a commit, a state loaded, a reset): a body that arrives late asks whether a newer one was chosen */
	int32 GetBodyRevision() const { return BodyRevision; }
	/** The same count for the face's shape */
	int32 GetFaceRevision() const { return OwnFaceRevision; }

	// -------------------------------------------------------------------------------------------------------------
	// Hair and wardrobe (MwhLiveWardrobe.cpp)

	const UMwhGroomLibrary* GetGroomLibrary() const { return GroomLibrary; }
	const UMwhOutfitLibrary* GetOutfitLibrary() const { return OutfitLibrary; }
	/** What the MetaHuman wears and the instance values the panels changed */
	const FMwhWardrobeSettings& GetWardrobe() const { return Wardrobe; }
	/** A whole wardrobe (a preset's): every slot and the outfit, their values. bWholeCharacter: with a new face (a preset, a file, their undo), which does not wear the hair of the one
	 *  before while its own loads; else (a wardrobe step undone) what is on stays until the other is in */
	void SetWardrobe(const FMwhWardrobeSettings& Settings, bool bWholeCharacter = true);
	/** Puts a groom on (an empty name takes the slot's groom off); it is fetched the first time it is worn */
	void SetGroom(EMwhGroomSlot Slot, const FString& Item);
	/** Puts an outfit item on by the wardrobe's rules (MwhWardrobe::Wear: its layer's garment is replaced, the others stay; bToggle: a worn one is
	 *  taken off); empty: every garment and the Sports Set off. Its size for this body is fetched the first time it is worn */
	void SetOutfit(const FString& Item, bool bToggle = false);
	/** One page line each time what is worn or what is drawn changes, and whether the two are the same (what a test of quick switches reads); bAlways: one now */
	void LogOnScreen(bool bAlways = false);
	/** Takes one outfit item off (nothing if it is not worn) */
	void TakeOffOutfit(const FString& Item);
	/** A legacy preset's outfit (UMwhOutfitLibrary::PresetOutfits): its garments put on, each on its layer with its values, in place of every garment worn
	 *  (the Sports Set stays under them); bTakeOff: its garments taken off */
	void WearOutfitParts(TConstArrayView<FMwhWornItem> Parts, bool bTakeOff);
	/** The Creator's Prepare and Unprepare (its Accessory toolbar): an item's assets fetched and held in memory without wearing it (Slot: EMwhGroomSlot, INDEX_NONE for the
	 *  outfits), and let go again; whether an item is held so */
	void PrepareItem(int32 Slot, const FString& Item);
	void UnprepareItem(int32 Slot, const FString& Item);
	bool IsItemPrepared(int32 Slot, const FString& Item) const;
	/** A garment's size (empty: the size the Creator picks for the body; Item empty: the top's layer, as before cycle 6) */
	void SetOutfitSize(const FString& Size, const FString& Item = FString());
	/** The Creator's "Always Use Hair Cards" */
	void SetAlwaysUseHairCards(bool bCards);
	/** A worn item's instance value (Slot: EMwhGroomSlot, or MwhLiveOutfitSlot(Layer) for a garment: INDEX_NONE is the top's layer) */
	void SetWornParam(int32 Slot, const FMwhParamValue& Value);
	/** The value a worn item shows (its instance value, else its material's); false if the item has no such parameter */
	bool GetWornParam(int32 Slot, FName Name, FMwhParamValue& Out) const;
	/** The item's own value of a parameter, whatever is set on it (what its row's reset arrow goes back to); false as above */
	bool GetWornDefault(int32 Slot, FName Name, FMwhParamValue& Out) const;
	/** The values set on these parameters go: the item has its own again */
	void ResetWornParams(int32 Slot, TConstArrayView<FName> Names);
	/** The worn item's parameter table (null: nothing worn there, or not loaded yet) */
	const FMwhParamTable* GetWornParamTable(int32 Slot) const;
	/** A layer's garment asked for (its asset once loaded), for its colour looks (null: none worn, or not loaded yet) */
	const UMwhOutfit* GetWornOutfit(int32 Layer = MwhWardrobe::LayerTop) const
	{
		const UMwhOutfit* Outfit = Layer >= 0 && Layer < MwhWardrobe::NumOutfitLayers ? OutfitLayers[Layer].PickedOutfit() : nullptr;
		return Outfit && Outfit->Name.Equals(GetLayerItem(Layer), ESearchCase::IgnoreCase) ? Outfit : nullptr;   // (the garment before it is no answer)
	}
	/** The item worn on a layer ("" if none) */
	FString GetLayerItem(int32 Layer) const { const FMwhWornItem* W = MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, Layer); return W ? W->Item : FString(); }
	/** The worn param slot of a garment layer (SetWornParam's Slot), and back (INDEX_NONE: a groom slot) */
	static int32 MwhLiveOutfitSlot(int32 Layer) { return -1 - Layer; }
	static int32 LayerOfWornSlot(int32 Slot) { return Slot < 0 && Slot >= -MwhWardrobe::NumOutfitLayers ? -1 - Slot : INDEX_NONE; }
	/** Something of the wardrobe is being fetched (an item, its textures, or the body an outfit needs): what, and for how
	 *  long this fetch has taken */
	bool IsWardrobeLoading() const;
	FString GetWardrobeLoadingText(bool bWithBytes = true) const;
	/** The bytes in and the bytes wanted of every fetch on its way (what the text's "x of y MB" sums; 0, 0 outside the browser) */
	void GetWardrobeBytes(int64& OutLoaded, int64& OutTotal) const;
	double GetWardrobeLoadingSeconds() const;
	/** The bytes in so far of every fetch on its way (the sum GetWardrobeLoadingText shows; 0 outside the browser) */
	int64 GetWardrobeLoadedBytes() const;
	/** The last item that could not be loaded, as a sentence for the panels and the viewport ("" once it is old or retried) */
	FString GetWardrobeError() const;
	/** The failed item can be fetched again (S0: the Retry where the loading sign is) */
	bool CanRetryWardrobe() const { return !WardrobeFailures.IsEmpty() && !GetWardrobeError().IsEmpty(); }
	void RetryWardrobe();
	/** Another character, or the failures are done with: every message and Retry of an earlier failure goes */
	void ClearWardrobeFailure();
	/** A preset picked over before it was complete: the fetches of its grooms and outfit that are still on their way are let go (their
	 *  downloads stop; what is shown stays). The next preset's wardrobe then starts on a free link. Returns how many were let go */
	int32 LetGoWardrobeFetches();
	/** The preset the fetches were let go for could not be loaded: what is worn is asked for again */
	void ResumeWardrobeFetches() { bWardrobeLetGo = false; }
	/**
	 * S0, the web: fetches the body's files in the background (the lowest priority, nothing loaded or shown), so the first preset or
	 * outfit after the start does not wait for its 100 MB. Once the first view is complete; natively nothing
	 */
	void WarmBody();
	/** A layer's garment size worn now ("" without a garment, or while the first size of a new one is on its way) and the sizes its outfit has */
	FString GetOutfitSizeName(int32 Layer = MwhWardrobe::LayerTop) const;
	TArray<FString> GetOutfitSizeNames(int32 Layer = MwhWardrobe::LayerTop) const;
	/** A garment's fit is running (after a body or face commit), and for how long (the longest) */
	bool IsOutfitFitting() const;
	/** A garment is on its way to the screen: fetched, read, fitted, or waiting for its textures (the script's settle) */
	bool IsOutfitPending() const;
	double GetOutfitFitSeconds() const;
	/** Counts changes of what is worn (an item put on, taken off or loaded): the panels rebuild on a change */
	int32 GetWardrobeRevision() const { return WardrobeRevision; }
	/** The Creator's preview visibility switches (Grooms Visible/Hidden, Outfit Clothing Visible/Hidden): hidden grooms take
	 *  their baked face textures along; a hidden outfit leaves the skin under it uncovered. Not part of the wardrobe */
	void SetGroomsHidden(bool bHide);
	bool AreGroomsHidden() const { return bGroomsHidden; }
	void SetOutfitHidden(bool bHide);
	bool IsOutfitHidden() const { return bOutfitHidden; }
	/** A wardrobe item's state for its tile (Slot: EMwhGroomSlot, or INDEX_NONE for an outfit): worn, being fetched, fetched in
	 *  this visit, or its last fetch failed */
	enum class EItemState : uint8 { None, Fetched, Loading, Worn, Failed };
	EItemState GetItemState(int32 Slot, const FString& Item) const;
	/** With Always Use Hair Cards: what the worn grooms without cards show instead, as a sentence ("" when nothing to say) */
	FString GetCardModeNote() const;
	/** Test lines: what each slot wears (strands drawn, LOD, binding, timings), the outfit's size and fit */
	void LogWardrobe(const FString& Tag) const;
	/** Whether the grooms the Creator simulates are simulated here by the MwhHairSim plugin's CPU solver (Epic's Niagara solver
	 *  cannot run: r.HairStrands.Simulation 0, the browser) rather than by Epic's solver (natively) */
	static bool UsesHairSimPlugin();
	/** Whether a slot's groom is simulated as the Creator simulates it now (true when it needs no simulation): natively its Niagara
	 *  components are active (an editor build compiles them on demand first), in the browser its MwhHairSim component feeds it */
	bool IsGroomSimulationRunning(int32 Slot) const;
	/** Test lines (UE_RUN MWH_HAIRSIM): per worn groom, its solver and whether it runs, the CPU solver's last frame and quality
	 *  level. bWaitForCompile: natively in an editor build, first block until Epic's solver has compiled (its systems'
	 *  UNiagaraSystem::WaitForCompilationComplete) */
	void LogHairSim(const FString& Tag, bool bWaitForCompile);
	/** The CPU solvers' last frame (the browser): the largest and the summed wall time of a groom's solve on the workers, the game
	 *  thread's time, the quality level (0: the grooms' own settings), the grooms simulated */
	void GetHairSimFrame(float& OutSolveMaxMs, float& OutSolveSumMs, float& OutGameMs, int32& OutQuality, int32& OutFeeding,
		float* OutRenderWaitMs = nullptr) const;
	/** How long a simulated groom's solver is waited for before the groom is shown without it (an editor build compiles Epic's) */
	static constexpr double SimStartTimeoutSeconds = 180.0;

	// Secondary motion (MwhLiveSecondary.cpp)
	/** The secondary motion's last frame (its cost; all zero while it is off or has no body) */
	FMwhSecondaryFrame GetSecondaryFrame() const;
	/**
	 * A test of the limb fix (mwh.reach, as the MwhSecondary lab's): the palm of one arm (Side 0 left, 1 right) brought by a
	 * two-bone solve to the place of a soft region where its tissue is deepest, turned to face the skin, Press cm into it,
	 * over In seconds, held Hold seconds, taken away over Out seconds. The limb fix and the tissue then do what they do
	 */
	void StartReach(int32 Side, FName Region, float Press, float In, float Hold, float Out);
	/** Test lines (UE_RUN MWH_SEC, in every configuration): the soft regions on the body at hand, the colliders given to the
	 *  hair and the cloth, the limb fix's last frame */
	void LogSecondary(const FString& Tag);
	/** A recording has just started a preview clip (mwh.record with a clip that is the one playing): with mwh.Trace.Solvers on, the solvers restart
	 *  from rest once the body shows it, and the trace counts its frames from there */
	void StartSolverTrace();
	/**
	 * A test of vertical body motion (mwh.hop; the preview's clips carry little of it): the pelvis (Bone 1) or the root (0) goes down
	 * CrouchCm, pushes off, rises HeightCm in a ballistic flight of AirSeconds, lands in a crouch and stands again. Whatever the clip
	 * plays goes on under it
	 */
	void StartHop(float HeightCm, float AirSeconds, int32 Bone, float CrouchCm);
	/**
	 * Tests of the hair's motion (MwhLiveHairDyn.cpp). mwh.headturn: the head alone turned by these angles (degrees: the yaw, the nod with the chin going
	 * down, the tilt), 0.3 of it at each neck joint and 0.4 at the head, eased over Seconds, held for Hold and, with bBack, turned back the same way.
	 * mwh.hairrestart: every simulated groom starts again from its groomed shape, as after a change of groom
	 */
	void StartHeadTurn(float Yaw, float Pitch, float Roll, float Seconds, float Hold, bool bBack);
	void RestartHairSims();
	/** The fitted outfit's LOD0 (Saved/MwhDumps/<name>.bin: positions; <name>_weights.bin: the skin weights the GPU skins
	 *  it with, bones as int32 and weights as uint8 per influence; <name>_posed.bin: the positions skinned on the CPU with the
	 *  body's current pose) and the body's LOD0 positions (<name>_body.bin) */
	void DumpOutfit(const FString& Name, int32 Layer = 0, bool bPosedOnly = false) const;
	/** The body skeleton's bones in the reference pose the body is bound in (component space) and their skinning matrices in the pose shown now */
	bool BodySkinMatrices(TArray<FMatrix44f>& OutRef, TArray<FMatrix44f>& OutSkin) const;
	/** The bake of the poses a legacy garment's weights are fitted to (mwh.outfitposes add <name> in each pose, then save): the body's bones as they are posed now, their
	 *  correctives in, added to the set; SaveOutfitPoses writes the set to Content/MwhRig/OutfitPoses.bin (MwhOutfitFit::FBakedPoses) */
	void AddOutfitPose(const FString& Name);
	bool SaveOutfitPoses();
	static FString OutfitPosesFile();
	/** Test lines: the outfit and the body skinned on the CPU in the pose shown now (both as the GPU skins them), and how the
	 *  outfit sits on the body: its LOD0 vertices more than 0.5 / 1 / 2 cm inside the body, the deepest, and its edges
	 *  stretched past 1.5 and 2 times their length in the fitted A pose, the most stretched. Layer: the garment of that layer (0 top, 1 bottom, 2 shoes) */
	void CheckOutfit(const FString& Tag, int32 Layer = 0) const;

	/** True while an edit is queued, running, or its buffers are not written yet */
	bool IsBusy() const;
	/** The face was drawn on screen in the last frames (the renderer skips a mesh whose shaders are not ready yet: a first view or a
	 *  frozen frame taken before then shows no face) */
	bool IsFaceOnScreen() const;
	/** Counts the edits that came to nothing: a handle pressed and let go where it was, a landmark click beside the face (the undo step their press took is
	 *  not one) */
	int32 GetEmptyEdits() const { return EmptyEdits; }
	/** True while a request is queued or running or an upload is not done (a held drag can be settled) */
	bool HasWorkInFlight() const
	{
		return bTaskRunning || HeldResults > 0 || !Pending.IsEmpty() || UploadsInFlight > 0 || IsLookStepOpen() || (HeldWeights.IsValid() && !IsEarly());
	}
	/** The body is being edited, or a change of it is still on its way: queued, or running (its skin weights come last) */
	bool IsBodyChanging() const
	{
		return IsBodyEditing() || bBodyTaskRunning || bBodyHeld || Pending.ContainsByPredicate([](const FMwhLiveRequest& Request) { return Request.Body.IsValid(); });
	}
	/** Seconds the current run of work has taken (the HUD shows a busy sign past a short wait) */
	double BusySeconds() const;

	/** Test helpers (call while not busy): checksum of the committed state, raw dump, timing summary */
	void LogChecksum(const FString& Tag) const;
	void DumpVertices(const FString& Name) const;
	void LogStats(const FString& Tag) const;
	/** The body: checksum, dump, the neck seam (face boundary to body surface, cm) */
	void DumpBodyVertices(const FString& Name) const;
	void LogSeam(const FString& Tag) const;
	void LogBones(const FString& Tag) const;
	/** How far the body model's LOD0 skin weights are from the cooked mesh's (per vertex: half the summed differences) */
	void LogSkinWeights(const FString& Tag) const;

protected:
	virtual void BeginPlay() override;
public:
	/** The garment layers' objects (FMwhOutfitLayer is not reflected) */
	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);
protected:
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;
	virtual void Tick(float DeltaSeconds) override;

private:
	friend struct FMwhBeforePoseTick;
	void Fail(const FString& Why);
	/** Gives the models' results that bring new joints to the meshes, ahead of the frame's poses (see ApplyResults) */
	void BeforePose();
	/**
	 * What the models' task has made since the last look, applied in the order it came. The actor's tick runs after the body's pose of the frame is
	 * evaluated: a body with other joints given to the meshes there was drawn with the pose of the joints before it for one frame (skin, clothes and hair
	 * torn by as much as the joints moved). Such a result waits, with all that came after it, for the next frame's BeforePose.
	 */
	void ApplyResults(bool bBeforePose);
	void ApplyUploads();
	void LogPoseCheck() const;
	void Enqueue(FMwhLiveRequest&& Request);
	void Enqueue(FMwhFaceRequest&& Request);
	void EnqueueBody(FMwhBodyRequest&& Request);
	void LaunchNext();
	void ApplyUpdate(const TSharedPtr<FMwhFaceUpdate>& Update, const TSharedPtr<FMwhBodyUpdate>& BodyUpdate, EMwhFaceOp Op);
	/** Starts timing an edit on Gizmo (a drag, a blend, or a one-shot edit's INDEX_NONE) */
	void StartEditTiming(int32 Gizmo);
	/** The LOD the face and the body are held at outside an edit, as SetForcedLOD takes it (mwh.View.Lod0) */
	static int32 RestingLod();
	/** Starts timing a one-shot face edit (randomize, reset, landmarks, neck); false, nothing started, while the face is not ready, a
	 *  drag runs or another timed edit is under way */
	bool BeginTimedEdit();
	void FinishEdit(EMwhFaceOp Op);
	/** The timed edit is over: LOD0 is no longer held on screen for it, and the next one may start */
	void EndEditTiming();
	int32 EmptyEdits = 0;
	/** A drag or a blend that came to nothing (a press without a move, weights back at zero): no commit, so the rig, the hair and the garments stay as
	 *  they are; bRestore: steps of it were shown, the committed face takes their place */
	void CancelDrag(bool bRestore);

	// the start's character before the models (MwhLiveEarly.cpp)
	void TickEarly();
	void PutOnEarly();
	/** The blank character's look and wardrobe again, and the ordinary start */
	void DropEarly(const TCHAR* Why);
	/** Every groom worn and the skin are in, with their textures (whatever the body's model does) */
	bool AreWornPiecesIn() const;
	/** Keeps a result of the models instead of drawing it (what it takes is taken out of the arguments); true when there is nothing else to do with it */
	bool HoldEarlyResult(bool bBody, bool bSkinWeights, EMwhBodyOp BodyOp, TSharedPtr<FMwhFaceUpdate>& Update, TSharedPtr<FMwhBodyUpdate>& BodyUpdate);

	// the body (MwhLiveBody.cpp)
	/** The body model's files fetched ahead while the kit is in and the face model still starts */
	void WarmBodyModel();
	/** The body kit's package load (after the browser's prefetch of the body's files and kit, if any) */
	void StartBodyKitLoad();
	/** The body's prefetch: its progress, its end (the kit loads then) or its failure (the body fails, with a retry on the next use) */
	void TickBodyPrefetch();
	void OnBodyKitLoaded();
	void StartBodyModel();
	void OnBodyModelReady(const TArray<FString>& Report, bool bOk, const FString& Error);
	void ApplyBodyState(const FMwhBodyUpdate& Update);
	void ApplyBodySkinWeights(const FMwhBodyUpdate& Update);
	/** (any thread) Update's weights made fit for the body mesh's LODs, as buffers ready for its component: 15 ms of the frame a slider's release ends in (mwh.Outfit.Quick) */
	static void MakeBodyOverride(const USkeletalMesh& Mesh, FMwhBodyUpdate& Update);
	void FitBodyBounds(const TArray<FVector3f>& Lod0);
	void AttachFaceToBody();
	/** What a body slider or blend drag starts with (false: the body is not ready, or another edit runs) */
	bool StartBodyEdit();
	void FinishBodyEdit();

	// the rig and the preview (MwhLiveRig.cpp)
	void LaunchRig(const TSharedPtr<FMwhRigRequest>& Request);
	void OnRigDone(FMwhRigResult& Result);
	void StartRigRequest();
	void TickAnimation(float DeltaSeconds);
	/** The face's reference pose: the body's bones as the body has them, the facial bones as the rig (or the cooked mesh) */
	void UpdateFaceRefPose();
	UMwhAnimInstance* FaceAnim() const;
	UMwhAnimInstance* BodyAnim() const;
	/** Edits change the face or the body: a rig made before shows its expressions no longer (the preview stops) */
	/** bExpressionOnly: a face edit that changed nothing but the Teeth tool's shown expression */
	void OnModelCommitted(bool bBody, bool bExpressionOnly = false);
	/** After a commit's vertices are in FaceLods: keeps an unedited preset's, and finds a face that is the preset's again */
	void NoteFaceCommitted();
	/** The clips asked for while the rig was not there */
	void PlayWantedPreview();
	/** The preview was opened and its clips are on their way: the default one plays when they are in, unless a body animation or the A pose was picked meanwhile */
	bool bPreviewOpening = false;
	/** StopPreview, and no clip picked since */
	bool bPreviewStopped = false;
	/** OpenPreview with the library there and no clip on: the default clip, which makes the rig first; stopped, only the rig */
	void PlayDefaultPreview();
	/** A clip still on its way (PreviewClipLoad, AnimationLoad) that is not wanted any more: it does not play when it is in */
	static void CancelClipLoad(TSharedPtr<FStreamableHandle>& Load);
	/** The turntable's yaw back to 0 in this frame */
	void FaceFront();

	// hair and wardrobe (MwhLiveWardrobe.cpp)
	void InitWardrobe();
	void TickWardrobe();
	/** TickWardrobe's part for one garment (OL), and TickWebPrefetch's */
	void TickOutfitLayer();
	void TickOutfitPrefetch(double Now);
	void LoadGroom(int32 Slot);
	/** In the browser: the item's bytes fetched ahead of its package load (MwhWebPrefetch); false when there is nothing to
	 *  prefetch (natively, the stock data worker): the package load starts at once */
	bool StartGroomPrefetch(int32 Slot, const FMwhGroomItem& Def);
	/** What a groom's prefetch fetches, and what its package load loads (a pick's and Prepare's) */
	MwhWebPrefetch::FSpec GroomPrefetchSpec(const FMwhGroomItem& Def) const;
	static TArray<FSoftObjectPath> GroomLoadPaths(const FMwhGroomItem& Def);
	/** Prepare's steps for an item (its key in PreparedItems): its bytes fetched ahead (the browser), its load, and its end; a garment goes through them twice, its asset and then the
	 *  size for the body (TickPrepared, once there is a body to pick it for) */
	void FetchPrepared(const FString& Key, MwhWebPrefetch::FSpec&& Spec, TArray<FSoftObjectPath>&& Paths);
	void LoadPrepared(const FString& Key);
	void OnPreparedLoaded(const FString& Key);
	void OnPrepareFailed(const FString& Key, const TCHAR* Why);
	void TickPrepared();
	/** A garment's size that Prepare brought in is read as cooked too (ReadOutfitSize), so a wear of it begins with its fit; TakePreparedReads keeps what was read */
	void ReadPreparedSize(const FString& Item, int32 Size);
	void TakePreparedReads();
	/** The slot's item's package load (after its prefetch, if any) */
	void StartGroomLoad(int32 Slot);
	void DropGroomPrefetch(int32 Slot, bool bCancel);
	/** The slot's fetch let go: its package load (the engine finishes reading it, it is not shown) and its prefetch's downloads */
	void StopGroomFetch(int32 Slot);
	/** GetWardrobeLoadingText's line into OutLine, and whether there is one (OutLine null: only whether, no text made) */
	bool WardrobeLoadingLine(FString* OutLine, bool bWithBytes) const;
	/** The prefetches' progress, their ends and failures, and failed downloads of a fetched item's files while its package loads */
	void TickWebPrefetch();
	void ApplyGroom(int32 Slot);
	/** A garment or a scalp hairstyle on screen is replaced or taken off: after a few of them what nothing holds any more is collected (mwh.Wardrobe.CollectAfter) */
	void CollectReplacedLater();
	void CollectReplaced();
	int32 ReplacedToCollect = 0;
	double LastReplacedAt = 0.0;
	FTimerHandle CollectReplacedTimer;
	/** The slot's item is in and comes on as cards: whether its atlases are still streaming in (asked for here; mwh.Hair.CardsWaitForAtlas) */
	bool WaitsForCardAtlases(int32 Slot);
	/** The slot's item is in and will be simulated: whether its guides are still being read (asked for here; mwh.Hair.GuidesAhead) */
	bool WaitsForGuides(int32 Slot);
	void ApplyGroomValues(int32 Slot);
	/** The worn groom's card atlases at full resolution while its cards are drawn (the texture streamer does not see them) */
	void KeepCardTexturesResident(int32 Slot, bool bForCardsComing = false);
	/** The face's card eyelashes: hidden while groom eyelashes are on (the Creator's opacity 0), shown with cards; and every
	 *  groom component shown or hidden (worn, not hidden by the preview switch, the eyelash groom not replaced by the cards) */
	void UpdateEyelashCards();
	/** Each slot's baked groom texture and colours on the face material, as the Creator's groom pipeline sets them for the face
	 *  LOD the viewport draws (its baked texture fetched first when it shows) */
	void ApplyBakedGrooms();
	/** The Creator's Clay preview material while the body is reshaped with an outfit worn (the outfit is hidden meanwhile) */
	void SetClayForDrag(bool bClay);
	/** On a committed face or body: the grooms are bound again, the outfit fitted again, the simulated grooms restarted on it. A face edit that left the
	 *  head's skin where it was (teeth, eyelashes, a landmark) does none of it (mwh.Wardrobe.FollowMovesOnly) */
	void OnWardrobeCommit(bool bBody);
	/** The face's LOD0 as the last OnWardrobeCommit found it; empty: everything follows the next one */
	TArray<FVector3f> WardrobeFace;
	/** OwnFaceRevision at the last OnWardrobeCommit with nothing more on its way behind it: the face, without the Teeth panel's smile, that the clothes follow */
	int32 OutfitFaceRevision = 0;
	/** Whether the head's skin (the LOD0's largest section: the others are the eyes, the teeth, the lashes) is the same in both */
	bool IsSameHeadSkin(const TArray<FVector3f>& A, const TArray<FVector3f>& B) const;
	/** The largest way a root triangle of a simulated groom has come since the last OnWardrobeCommit, in cm */
	float RootsMovedCm(const class UMwhHairSimAsset& Asset) const;
	/** A slot's groom just put on, replaced or taken off: its CPU simulation follows (where the MwhHairSim plugin simulates) */
	void UpdateHairSim(int32 Slot);
	/** The face as the CPU simulations skin it: its rest shape (bShape: the face's LOD0 as last written) and its reference pose
	 *  (bPose: the face component's reference pose override); bReset restarts them from the kinematic pose */
	void RefreshHairSims(bool bShape, bool bPose, bool bReset);
	void RebindGrooms();
	/** The committed face shape the grooms' bindings hold the normals of (MwhGroomBinding: what the Creator's bindings, built
	 *  again on its preview face after each edit, hold); counts up on every commit */
	uint32 GroomBindShape = 0;
	/** A groom slot's or the outfit's item could not be loaded: one retry, then what was worn before is put back */
	void OnGroomFailed(int32 Slot, const FString& Item, const FString& Why);
	void LoadOutfit();
	/** OL's garment has a new shape (or none): the garments on the layers under it are fitted again inside it (mwh.Outfit.Tuck) */
	void RefitInnerLayers();
	/** The garments over OL's fitted again when what they are lifted over changed (OL's own fit, or OL taken off) */
	void RefitOuterLayers();
	/** Marks OL's garment for a fit, for a change of the garments over it (bOver) or under it, unless the one it has was made from the same */
	void WantOutfitRefit(bool bOver);
	/** What a new fit of OL's garment would change against the one in its mesh's buffers */
	EMwhOutfitRefit OutfitRefitNeed() const;
	/** The settings a fit and its cloth are made with, as one number */
	uint32 OutfitFitSettings() const;
	/** A fit of OL's garment waits: for the garments under it whose own shape is on its way (it lies on them), and, when only its place under the garments over it changes, for theirs. So
	 *  a change of the body fits each garment from the skin out, then the ones under another once more, and no garment twice against a shape that is about to go. Nor while the body is changing
	 *  (IsBodyChanging): in a slider's drag the garments are hidden, and each fit that came in found the others' made for the body of some frames before, for as long as the drag went on */
	bool IsOutfitFitHeld(bool bOwn) const;
	/** The garments under a layer as fitted on their own */
	// (OutNormals: their surfaces, outwards; zero where a vertex faces the garment's middle, an inner sheet or a leg's inside, or where its triangles are not known)
	void GatherInnerLayers(int32 Layer, TArray<FVector3f>& Out, TArray<MwhOutfitFit::FWeights>& OutWeights, TArray<FVector3f>* OutNormals = nullptr) const;
	/** The garments over (bOver) or under OL's that its fit takes into account, as far as they lie near Box: one number */
	uint32 OtherGarmentsNear(const FBox3f& Box, bool bOver) const;
	/** OL's last fit is on screen now: its shape becomes the garment's for everything that asks, and the garments over and under it are fitted to it */
	void PublishOutfitShape();
	/** The garments over a layer as they are drawn: all of their vertices (what a fit is compared with, OtherGarmentsNear), those the layer's garment is kept inside of (Out: not a coat's
	 *  that swing open), those that cover it (OutStill: hold still; a skirt's or a dress' that hang free swing up and show what is under them), and their meshes */
	void GatherOuterLayers(int32 Layer, TArray<FVector3f>& OutAll, TArray<FVector3f>& Out, TArray<FVector3f>& OutStill, TArray<TWeakObjectPtr<USkeletalMesh>>& OutMeshes) const;
	/** Every garment that OL's is cut for is on screen */
	bool IsOutfitCutCovered() const;
	/** The garments a body drag hid come back together, in the frame in which the last of them has its first fit to the body as it is now */
	void EndOutfitDragHold();
	/** OL's garment Failed could not be loaded: it is taken off and what the layer wore before it put back (OutfitBefore) */
	void RestoreLayerBefore(const FString& Failed);
	/** As the groom's: the outfit asset's, or a size's (its fit data, mesh, materials and textures), bytes fetched ahead */
	bool StartOutfitPrefetch(const MwhWebPrefetch::FSpec& Spec);
	void StartOutfitAssetLoad();
	void StartOutfitSizeLoad(int32 Size);
	void DropOutfitPrefetch(bool bCancel);
	/** "Always Use Hair Cards" waits for every worn groom's card atlases (fetched, then streamed in at full resolution) and
	 *  then switches every slot in one frame: the strands stay until then */
	void TickCardMode();
	void SwitchCards(bool bCards);
	void OnOutfitAssetLoaded();
	/** The body is there and no change of it is on its way: the outfit's size can be picked for it */
	bool CanPickOutfitSize() const;
	void PickOutfitSize();
	/** The size of an outfit for the body as it is: the one named (Wanted), else the one the Creator picks */
	int32 OutfitSizeFor(const UMwhOutfit& Outfit, const FString& Wanted) const;
	/** The same for a body that changed: while the size picked for it is fetched, the garment on screen is fitted to it in the size it has (mwh.Outfit.FitWhileFetching) */
	void PickOutfitSizeForBody();
	void OnOutfitSizeLoaded(int32 Size);
	/** A size's data is in: its mesh is read on a task the first time (20 to 40 ms on the game thread, the dropped frame of every garment's first wear), then OnOutfitSizeLoaded */
	void ReadOutfitSize(int32 Size);
	/** What a wear makes the game thread do after the garment is on (the other layers fitted again, the tissue's hold, the hair's and the arms' colliders) goes one step to a frame:
	 *  true when none has run in this frame yet, and this one may. All in one frame they took 27 to 48 ms in the browser */
	bool TakeWearTurn();
	uint64 WearTurnFrame = 0;
	/** The task is done: its result is kept, and the size that is wanted now goes on */
	void TakeOutfitRead();
	void OnOutfitFailed(const FString& Why);
	void ApplyOutfitValues();
	void ApplyHiddenFaces();
	void LaunchOutfitFit();
	void OnOutfitFitted(TSharedPtr<struct FMwhOutfitFitResult> Result);
	/** Triangles of the worn garment that are not drawn (mwh.Outfit.HideUv; Docs/CONTENT_ROUND.md, section 13): the index buffers' degenerate triangles, written in place.
	 *  Wanted: the bits of OutfitHiddenSides that count now (bit 7 always; bit L while limb L's arm is up); shown: what the size mesh's buffers hold */
	void UpdateOutfitTrim();
	void ApplyOutfitTrim(USkeletalMesh* Mesh, const TArray<TArray<uint8>>* Sides, uint8 Mask);
	/** The worn legacy garment's shape corrected per pose (mwh.Outfit.PoseCorrectives; MwhOutfitFit::MakePoseCorrectives; Docs/CYCLE1.md, "Armholes and gates"): made on a task
	 *  once a fit's weights are on the mesh (one at a time: a fit that comes while one runs waits), then, each tick, blended by where each upper arm points and
	 *  written into the position buffer of the size mesh's LOD on screen when the blend changes */
	void LaunchOutfitCorrectives(TSharedPtr<const struct FMwhOutfitFitResult> Fit, TSharedPtr<const TArray<TArray<FSkelMeshSkinWeightInfo>>> Weights);
	void OnOutfitCorrectives(TSharedPtr<struct FMwhOutfitCorrectiveResult> Result);
	/** The joints OL's correctives follow, on the body as it is now */
	void MakeOutfitLimbJoints(TConstArrayView<MwhOutfitFit::FPoseSet::FLimb> Limbs);
	void UpdateOutfitCorrectives();
	/** A LOD of the fitted outfit with the blend of now added (the fitted shape alone without correctives; empty for a LOD it has no fit of) */
	void CorrectedOutfitLod(int32 Lod, TArray<FVector3f>& Out) const;
	/** The fitted size on the outfit component (mesh, reference pose, materials) when it is not the one shown yet */
	void ShowFittedOutfitMesh();
	/** The outfit shown or hidden: hidden while the body is dragged and until its textures are in */
	void UpdateOutfitVisibility();
	/** OL's fit is in, a new top's whose lift over the hanging garment under it was stopped (mwh.Outfit.LiftRoundsMm), or one that takes the place of a dress under which trousers are pressed in
	 *  (OutfitPressedCm): it comes on with that one's next fit (asked for here) */
	bool WaitsForBottom();
	/** ... and such a top, or the dress, that is taken off goes with that one's next fit, out from behind its hem (until then it is drawn in under the belly) */
	bool GoesWithBottom();
	/** Whether the hanging bottom under OL, the top, has a fit to come: asks for one when what lies over it is something else than in its last (BottomWaitSeconds at most) */
	bool IsBottomComing();
	/** OL, the top, waits for the bottom no longer, because something else is picked: a top that was to come does not, one that was to go stays, and the bottom's fit that is being made for
	 *  either is dropped when it is in */
	void EndBottomWait();
	/** OL's garment was taken off before it came on, and the one on screen before it waits to go (GoesWithBottom, IsReplacementComing): it does not come on for that while, unless the body changes under
	 *  the one on screen */
	bool IsTakenOffUnseen() const;
	/** How far trousers are pressed in (cm, MwhOutfitFit::PressUnder) under what lies over them now: a dress, which has the skin drawn in under it too (Drape's SkinIn), a blouse that hangs less, any other
	 *  top 0. Not under one that a body drag hides and that another top has taken the place of: it does not come back, and the trousers may stand alone until that top's textures are in */
	float BottomPressCm() const;
	/** The trousers on screen are pressed in further than that: they are not seen so, their next fit comes first */
	bool IsBottomPressedTooFar() const;
	/** A fit of trousers that is pressed in further than that, for a dress that is gone by now: it is not put on, the next one is */
	bool IsPressedForAnother(const struct FMwhOutfitFitResult* Made) const;
	/** A fit made for the body before a change (Made: what it was made from), of a garment nobody sees now: it was never on screen, or a body drag hides it. It is not put on, the next one is */
	bool IsPastFitUnseen(const struct FMwhOutfitFitInputs* Made) const;
	/** OL's fit that is in and not on the garment yet is let go: OL's garment is owed one (OutfitRefitNeed) */
	void DropReadyFit();
	/** The body's skin weights transferred onto the fitted outfit (per LOD, body mesh bones) as the outfit's override */
	void ApplyOutfitWeights(const TArray<TArray<FSkelMeshSkinWeightInfo>>& Weights);
	/** The body's measurements by the Creator's names (the size choice) */
	TMap<FString, float> BodyMeasurements() const;
	/** How thin the body is for the pose correctives' coherence rule (0 to 1): a fixed body by its weight class (the name ends _unw: 1, otherwise 0), a parametric one by its Fat
	 *  measurement (1 from -1.8 down, 0 from -0.6 up). The rule that leaves a thin arm's armpit whole takes the skin through the cloth of a heavy body's */
	float OutfitBodyThinness() const;
	/** The outfit follows the body's rebound skeleton (its reference pose by bone name) */
	void UpdateOutfitRefPose();
	/** The surface the outfit's skin weights come from: the body's LOD0 and the face's LOD the Creator merges with it */
	TSharedPtr<MwhOutfitFit::FBodySurface> MakeBodySurface();
	/** ... ordered: copies of the plain arrays it is made from, for the first fit's task that needs it; the fits of one body share it (kept while one runs or is wanted) */
	TSharedPtr<struct FMwhBodySurfaceOrder> OrderBodySurface();
	TSharedPtr<struct FMwhBodySurfaceOrder> BodySurfaceOrder;
	/** The baked poses on the body as it is now (read once from Content/MwhRig/OutfitPoses.bin), with the arms as the limbs; none without the file */
	TSharedPtr<const MwhOutfitFit::FPoseSet> MakeOutfitPoseSet();
	/** Per LOD of the outfit mesh being fitted: the bones each vertex's render section skins with, as the body's bones */
	TSharedPtr<const TArray<struct FMwhOutfitSectionBones>> MakeOutfitSectionBones() const;
	/** The outfit's LOD0 and the body's LOD0 as the GPU skins them in the pose shown now (empty if either is missing) */
	bool SkinOutfitAndBodyLod0(TArray<FVector3f>& OutOutfit, TArray<FVector3f>& OutBody) const;
	/** An item that could not be loaded, as it was wanted (its values, its size): the Retry puts it on again */
	struct FWardrobeFailure
	{
		/** The groom slot, or MwhLiveOutfitSlot(Layer) */
		int32 Slot = INDEX_NONE;
		FMwhWornItem Wanted;
		/** Only a size of the garment that is worn: it is still on, in the size before */
		bool bSize = false;
		/** The item in the message ("the hair \"Bob\"", "the outfit \"Jeans\""), and the message where it is the only one */
		FString Label;
		FString Text;
	};
	/** What could not be loaded since the last pick, one per slot, and the message the panels and the viewport show: Text for one item, all of them by name for several */
	void AddWardrobeFailure(FWardrobeFailure&& Failure, const FString& Text);
	/** The message made from what is listed now (none: no message) */
	void WriteWardrobeError();
	/** OL's garment has this size on: a failure that was about this size of it goes, with its message (a body change asks for the size again by itself, without a pick) */
	void DropSizeFailure(const UMwhOutfit& Outfit, int32 Size);
	/** A new pick: the message and Retry go for what it takes the place of, the groom slot's or the garments' on the item's layers (mwh.Wardrobe.PickKeepsFailures) */
	void ClearGroomFailure(int32 Slot);
	void ClearOutfitFailures(const FString& Item);
	void ClearFailuresIf(TFunctionRef<bool(const FWardrobeFailure&)> TakenPlaceOf);
	TArray<FWardrobeFailure> WardrobeFailures;
	/** While a whole wardrobe is set, or what failed is tried again, each item is no new pick: what failed among them stays listed (ClearWardrobeFailure) */
	bool bKeepWardrobeFailures = false;

	// secondary motion (MwhLiveSecondary.cpp)
	/** The body's first evaluation: the secondary motion takes the body (its tissue starts on the next frame) */
	void AttachSecondary();
	/** The body's LOD0 was written (positions, reference pose or skin weights); bCommitted: the shape is final for now */
	void OnBodyRestChanged(bool bCommitted);
	/** Each frame: the hair's colliders after a committed body shape or a worn garment's new fit, a reach's progress */
	void TickSecondary(float DeltaSeconds);
	/** The body's colliders to every simulated groom: those the hair meets, grown where the worn garment covers them */
	void UpdateHairCapsules();
	/** The hair that starts again on a committed body meets that body's colliders in the same frame */
	void MeetCommittedBody();
	/** Each frame: how far the body's soft tissue has the hair's skin spheres and its balls on the breasts from where the bones put them (mwh.Hair.SkinFollowsTissue) */
	void GiveHairTissueOffsets(float DeltaSeconds);
	/** How far the worn garment, as fitted, stands off each body collider it covers (cm by collider, into GarmentGrowth: the hair lies on it), and as its answer off the skin at each of the Chosen points (none: no garment) */
	TArray<float> UpdateGarmentGrowth(TConstArrayView<struct FMwhSecSkinPoint> SkinPoints, TConstArrayView<int32> Chosen);
	/** The places of the worn garments' outer side about the neck that none of the trunk's skin spheres among Capsules holds the hair off (mwh.Hair.CollarSpheres), into HairCollar */
	void ChooseHairCollar(TConstArrayView<struct FMwhHairSimBoneCapsule> Capsules);
	/** A test: how deep points (the body's component space) are under those places as posed now, 0 for a point over them or beside them (cm) */
	void ProbeHairCollar(TConstArrayView<FVector3f> Points, TArray<float>& OutDepth) const;
	/** The limb fix kept out of the worn garment too (mwh.Body.LimbGarment): how far it stands off the trunk's and the arms' points, once per body and fit */
	void UpdateLimbGarment();
	struct FLimbGarmentKey
	{
		const void* Rest = nullptr;
		bool bWorn = false;
		int32 FitSerial = 0;
		bool operator==(const FLimbGarmentKey& Other) const { return Rest == Other.Rest && bWorn == Other.bWorn && FitSerial == Other.FitSerial; }
	};
	FLimbGarmentKey LimbGarmentKey;
	/** The soft regions a worn legacy garment covers move less (mwh.Outfit.TissueHold): the tissue's morph moves the skin, not the cloth */
	void UpdateGarmentTissue();
	/** What the tissue does to the bones the garments follow, this frame (GarmentPose's GetMoves) */
	void GetGarmentMoves(float DeltaSeconds, TArray<struct FMwhGarmentBoneMove>& Out);
	/** What the regions' hold was last set for: the worn garment's slot, the hold (thousandths) and the colliders' version (bGarmentTissueSet: for anything yet) */
	FString GarmentTissueSlot;
	int32 GarmentTissueHold = 0;
	uint32 GarmentTissueVersion = 0;
	bool bGarmentTissueSet = false;
	/** What the last MWH_SEC_TISSUE_HOLD line said (the line is written when the garment or the setting changes, not for every new body of a drag) */
	FString GarmentTissueLogged;
	/** The worn garment's cloth: its simulation meshes fitted to the body as its render mesh was (PendingOutfitCloth), its
	 *  simulation started again on them; and the body's colliders and tissue given to it */
	void ApplyOutfitCloth();
	/**
	 * mwh.Outfit.Quick (cycle 8): ApplyOutfitCloth's work done before the frame that shows the fit. IsOutfitClothReady: the cloth of this fit is made, for the body and the garments beside it as they are
	 * now (true too when there is none to make, or with the variable at 0); otherwise it is ordered (OrderOutfitCloth, game thread) and made by a task (MakeOutfitCloth). One at a time per layer. Whoever
	 * changes the body's reference pose or skin weights calls WaitForOutfitCloth first: for the cloths that hang, whose tasks alone read the body (FMwhClothOrder::Wearer); bAll: for every one
	 */
	static bool IsOutfitQuick();
	bool IsOutfitClothReady(const TSharedPtr<struct FMwhOutfitClothFit>& Fit);
	TSharedPtr<struct FMwhClothOrder> OrderOutfitCloth(const TSharedPtr<struct FMwhOutfitClothFit>& Fit, USkeletalMesh* Shown);
	static void MakeOutfitCloth(struct FMwhClothOrder& Order);
	void DropOutfitCloth();
	void WaitForOutfitCloth(bool bAll = false);
	/** What the current layer's cloth is made for beside its fit: the body and the garments of the other layers, as one number (cloth that does not hang: nothing) */
	uint32 OutfitClothKey() const;
	/** How a hanging garment meets the body (UMwhSecondaryComponent::SetClothWearerDrapes, SetClothWearerSnug): its own settings, else the shared ones */
	struct FClothWearing
	{
		float SeatThinnerCm = 0.f, CalfThickerCm = 0.f, ThighThickerCm = 0.f;
		int32 HipRound = 0;
		bool bSnug = false;
	};
	FClothWearing OutfitClothWearing() const;
	/** The worn garment's cloth held closer to its skinned pose (mwh.Cloth.*): its max distances shaped from the built ones (any thread), its animation drive */
	static void ShapeClothLimits(const UMwhOutfit* Outfit, TConstArrayView<float> Built, struct FClothPhysicalMeshData& Physical, TConstArrayView<float> ArmShare, TConstArrayView<uint8> UnderString);
	static void SetClothConfigs(const UMwhOutfit* Outfit, class UClothingAssetCommon& Asset);
	/** The playback's secondary part: the limb fix's data and a reach's goal (TickAnimation) */
	void FillSecondaryPlayback(struct FMwhPlayback& Playback);

	UPROPERTY(Transient)
	TObjectPtr<UMwhSecFleshAsset> FleshAsset;
	/** The collider version given to the grooms (UMwhSecondaryComponent::GetCapsuleVersion), and whether they are to be given again */
	uint32 HairCapsuleVersion = MAX_uint32;
	bool bHairCapsulesDirty = true;
	bool bHairCapsulesGiven = false;
	/** This frame's offsets of the hair's bodies on the soft tissue: the two breasts' first, then one per skin sphere (GiveHairTissueOffsets) */
	TArray<FVector3f> HairTissueOffsets;
	/** Frames for which a hanging garment's cloth is still started again after a pose was set (NoteBodyPoseSet) */
	int32 DrapeResetFrames = 0;
	bool bDrapeResetSteps = false;
	/** The knees' places in the frame before (the body component's space) */
	FVector DrapeKnees[2] = { FVector::ZeroVector, FVector::ZeroVector };
	/** How much faster than authored the body moved in the frame before (mwh.Cloth.Drape.FollowRate) */
	double DrapeRate = 1.0;
	/** Test lines' counts (MWH_SEC_FOLLOW): the frames in which hanging cloth was started again, and how often the hair's face spheres were chosen */
	int32 DrapeResetCount = 0;
	int32 HairFaceChosenCount = 0;
	// ---- How a garment's cloth starts again after a pose that no motion led to, and the cloth's test lines (MwhLiveClothRestart.cpp; mwh.Cloth.Restart, mwh.Cloth.Lines)
	struct FClothRestart
	{
		/** Seconds of its own time the layer's cloth is still owed after it started again: given as more updates in the frames that follow, within a budget */
		float SettleLeft = 0.f;
		/** Its next update starts it from its shape at rest carried by the pelvis (mwh.Cloth.Restart 3) */
		bool bHangFirst = false;
		/** The cloth is led to the pose (mwh.Cloth.Restart 4, 5): how far it has come (0 to 1; 1: it is there), whether it begins in its shape at rest, else the bones of its last
		 *  update (the component's space), and the share of the way an update goes (0: not found yet) */
		float LeadAt = 1.f;
		float LeadStep = 0.f;
		bool bLeadFromRest = false;
		TArray<FTransform> LeadFrom;
		/** For the test line: frames since it started again (-1: it never did), and the more updates of this frame, of all since the last line, and their time */
		int32 FramesSince = -1;
		int32 UpdatesNow = 0;
		int32 Updates = 0;
		float UpdateMs = 0.f;
		/** For the test line: each free particle's offset from its skinned place in the frame before, the largest change of one and the longest frame since the last line */
		TArray<FVector3f> Offsets;
		/** ... and the box each one's offset stayed in since the last line: its diagonal is how far the particle swung */
		TArray<FVector3f> Low;
		/** How far each particle was drawn from where it was solved, for the line's drawn_jump */
		TArray<FVector3f> Went;
		TArray<FVector3f> High;
		float StepMost = 0.f;
		float FrameMsMost = 0.f;
		int32 Frames = 0;
		/** For the test line: per clothing asset of the garment, the drawn LOD 0 vertex nearest to each particle as fitted (found for the fit NearSerial counts) */
		TMap<int32, TArray<int32>> NearVertex;
		int32 NearSerial = -1;
	};
	FClothRestart ClothRestarts[MwhWardrobe::NumOutfitLayers];
	/** The key bones' places against the pelvis and the knees' in the body component's space, in the frame before (PlanClothRestart) */
	TArray<FVector> ClothKeyPlaces;
	/** ... and how far the one of them that went furthest against the pelvis went in that frame (cm) */
	double ClothKeyWent = 0.0;
	/** Whether a frame of those after a set pose, or one in which a knee jumped, starts the cloth again (true) or only carries it along with the body (false). Call once a frame */
	bool PlanClothRestart(double Jump);
	/** A shown layer's cloth in such a frame: started again as mwh.Cloth.Restart says, or carried along */
	void RestartLayerCloth(const FMwhOutfitLayer& Layer, bool bAgain);
	/** Whether mwh.Cloth.Restart is one of the new ways (not 0) */
	static bool ClothRestartSettles();
	/** A garment was fitted and its cloth made anew: it is owed its time to settle as one that started again */
	void NoteClothMade(const FMwhOutfitLayer& Layer);
	/** Whether a layer's cloth is led to a pose that was set (mwh.Cloth.Restart 4, 5: a hanging garment's whose colliders ride their bones) */
	bool LeadsCloth(const FMwhOutfitLayer& Layer) const;
	/** The updates that lead a layer's cloth to the pose it stands in now, until it is there or they took this long (ms). False when there was nothing to lead */
	bool LeadCloth(class UMwhGarmentComponent& Garment, FClothRestart& State, float Step, double MostMs);
	/** After the frame's ticks: the updates a cloth that started again is owed, and the cloth's test lines */
	void SettleClothAfterTick(UWorld* World, ELevelTick TickType, float DeltaSeconds);
	void TraceClothFrame(const FMwhOutfitLayer& Layer, FClothRestart& State, bool bLine);
	FDelegateHandle ClothSettleHandle;
	/** The cloth's clock (mwh.Cloth.Clock; MwhLiveSecondary.cpp): steps of one length at any frame rate. Called once a frame, after everything else that sets a cloth's steps.
	 *  bReset: a frame in which the cloth starts again; Rate: how much faster than authored the clip plays (mwh.Cloth.Drape.FollowRate) */
	void UpdateClothClock(float DeltaSeconds, bool bReset, double Rate);
	/** The steps of one update of a layer's cloth: by the clock while it is on, else the settings' (a hanging garment's; 1 for a fitted one) */
	int32 ClothStepsOf(const FMwhOutfitLayer& L, bool bReset, double Rate) const;
	bool bClothClockOn = false;
	/** The cloth's time step as the engine smooths it (s), and the steps of a frame that go into it */
	float ClothClockDt = 1.f / 60.f;
	int32 ClothClockSteps = 0;
	/** The cloth of a garment that hangs (UMwhOutfit::bDrapes): it swings as far as its simulation mesh says, less where a garment over it covers it, with no pull
	 *  back to its skinned pose. Its limits (any thread; Over: the garments over it, the first NumHeld of those vertices hang still), and its config */
	static void ShapeDrapedLimits(const UMwhOutfit* Outfit, TConstArrayView<float> Built, TConstArrayView<FVector3f> Over, int32 NumHeld, struct FClothPhysicalMeshData& Physical);
	static void SetDrapedConfigs(const UMwhOutfit* Outfit, class UClothingAssetCommon& Asset);
	/** The fitted vertices of the garments worn over (bOver) or under the current layer's */
	TArray<FVector3f> OtherLayersVertices(bool bOver, bool bSwinging = false) const;
	/** A layer's vertices: what lies still, or what swings (a coat's hanging part; every other garment lies still) */
	void AppendLayerVertices(const FMwhOutfitLayer& L, bool bSwinging, TArray<FVector3f>& Out) const;
	/** The shape of a garment that lies over others, as they are fitted to it: on screen, or in and waiting for the one under it (WaitsForBottom) */
	const TArray<FVector3f>& ShapeOver(const FMwhOutfitLayer& L) const;
	/** The wind of a run that plays in place (the clips the Creator does not have: Run) as the simulated grooms feel it, 0..1 of mwh.Hair.RunWind */
	void UpdateHairWind(float DeltaSeconds);
	float HairWindAmount = 0.f;
	/** ... and as strong as the clip is fast (mwh.Hair.RunWindFollows), eased as the wind is */
	float HairWindRate = 1.f;
	/** How fast the body moves against its clip as authored: the play rate, 1 as far as the webcam poses it or with no body clip */
	float GetBodyRate() const;
	/** The worn garment's cloth blended to its skinned result while the arms are raised (mwh.Cloth.SkinnedArmsUp) */
	void UpdateClothBlend();
	/** The arms' places for the drawn pleats of the garment on a layer (UMwhGarmentComponent::SetClothArms), each tick */
	void UpdatePleatArms();
	/** The skin beside a pleated skirt's upper rows, found when it is fitted, and where it is in this frame (MwhLivePleatFloor.cpp; mwh.Cloth.PleatFloor) */
	static void MakePleatFloor(TConstArrayView<FVector3f> Body, TConstArrayView<uint32> BodyIndices, TConstArrayView<FSkelMeshSkinWeightInfo> BodyWeights, TConstArrayView<FMatrix44f> Reference,
		const MwhOutfitFit::FPleats* Pleats, TConstArrayView<FVector3f> Particles, MwhOutfitFit::FPleatSkin& Skin);
	void UpdatePleatFloor(class UMwhGarmentComponent& Garment);
	/** Which garments' clothes are put in order with each other this frame: what is worn under a coat stays under it (mwh.Cloth.Layers, MwhClothLayers) */
	void UpdateClothOrder();
	/** An upper arm that is raised opens the armhole of a legacy garment. HiddenFacesOpen: 1 past 82 degrees from straight down (the garment's inner sheets are drawn then); HiddenFacesRaise: how far an arm is overhead,
	 *  0..1 from 110 to 150 degrees (the covered skin is drawn in further then, and the head mesh's hidden: HeadUnderTopMap) */
	void UpdateHiddenFaceCull();
	/** The underwear's top is not drawn while a garment that asks for it is on screen (UMwhOutfit::bHidesTopUnderwear): after every step that shows or hides a garment, so that both change in one frame */
	void UpdateCoveredUnderwear();
	float HiddenFacesOpen = 0.f;
	/** How long an arm has been up past the angle that opens it (s; mwh.Outfit.ArmsUpHoldS) */
	float HiddenArmsUpS = 0.f;
	float HiddenFacesRaise = 0.f;
	/**
	 * An upper arm's direction now, from the shoulder to the elbow (world space; Side 0 the left, 1 the right): measured once a frame for all that ask
	 * (the cloth's blend, the hidden-face cull, the outfit's trim). False: the body has no such arm
	 */
	bool GetUpperArm(int32 Side, FVector& OutDirection);
	uint64 UpperArmFrame = MAX_uint64;
	const void* UpperArmBody = nullptr;
	FVector UpperArmNow[2] = { FVector::ZeroVector, FVector::ZeroVector };
	bool bUpperArmFound[2] = { false, false };
public:
	/** How far the Run clip is on, 0..1 (it eases in and out over 0.6 s): the look that belongs to the Run only follows it */
	float GetRunAmount() const { return HairWindAmount; }
private:
	/** The switches they were given with (mwh.Hair.*): a change gives them again. Now: the switches as they are, made again when a console variable of
	 *  theirs changed (HairCapsuleCVarSerial: what it was made for). HairCapsuleFaceSerial: the face the hair was given its spheres on (FaceSkinSerial) */
	FString HairCapsuleSettings;
	FString HairCapsuleSettingsNow;
	uint32 HairCapsuleCVarSerial = 0;
	uint32 HairCapsuleFaceSerial = MAX_uint32;
	/**
	 * The face's skin as the scalp hair meets it (mwh.Hair.FaceSpheres): spheres on the head's skin where the physics asset's bodies do not follow it (the
	 * vertices the face's own joints move: cheeks, nose, lips, jaw, chin, brows), each skinned like its vertex, clear of the hair's roots. Made again when the
	 * face's shape or rig or the worn hair changes (FaceSkinSerial counts the first two).
	 */
	void BuildHairFaceSpheres(const class UMwhHairSimAsset* HairAsset, TArray<struct FMwhHairSimBoneCapsule>& Out);
	/** One of them as it was chosen: its vertex, the skin's outward normal there then, how large it is, and the bones it is skinned by */
	struct FHairFaceSphere
	{
		int32 Vertex = INDEX_NONE;
		FVector3f Normal = FVector3f::ZeroVector;
		float Radius = 0.f;
		FName Bone;
		int32 Bones[4] = { INDEX_NONE, INDEX_NONE, INDEX_NONE, INDEX_NONE };
		float Weights[4] = { 0.f, 0.f, 0.f, 0.f };
	};
	/** The spheres chosen last (ChooseHairFaceSpheres), and what for: the hair and its setting, and the face (FaceSkinSerial). Kept while those stay the same (a garment
	 *  put on does not change the face), and through an edit of the face, whose vertices they go along with until it is committed (IsHairFaceHeld) */
	TArray<FHairFaceSphere> HairFaceSpheres;
	FString HairFaceKey;
	uint32 HairFaceSerial = MAX_uint32;
	void ChooseHairFaceSpheres(const class UMwhHairSimAsset* HairAsset);
	bool IsHairFaceHeld() const;
	/** The centre of a kept sphere on the face as it is now */
	FVector3f HairFaceCentre(const FHairFaceSphere& Sphere) const;
	/** The face's LOD0 vertices whose skin the hair meets, with their outward normals at rest (BuildHairFaceSpheres, the hair-in-face probe) */
	bool GetFaceZone(const class UMwhHairSimAsset* HairAsset, float RootClearance, TArray<int32>& OutVertices, TArray<FVector3f>& OutNormals) const;
	/** The face's LOD0 skin weights of the last rig (the face's bones; empty before the first rig) */
	TArray<FSkelMeshSkinWeightInfo> FaceWeightsLod0;
	uint32 FaceSkinSerial = 0;
	/** Tests: the scalp hair's motion against its kinematic pose (mwh.Trace.HairSwing) and its points inside the face's skin as drawn (mwh.Trace.HairFace) */
	void TraceHairSwing(const FString& Clip);
	void TraceHairFace(const FString& Clip);
	TWeakObjectPtr<const class UMwhHairSimAsset> SwingAsset;
	TArray<TArray<FVector3f>> SwingLast;
	TArray<TArray<uint8>> SwingBand;
	double SwingTime = 0.0;
	/** The face zone the probe tests (GetFaceZone), for the face's skin and the hair it was made for */
	FString FaceProbeKey;
	TArray<int32> FaceProbeVertices;
	TArray<FVector3f> FaceProbeNormals;
	/** Per body collider, how much it is grown for the hair under the worn garment (cm) */
	TMap<FName, float> GarmentGrowth;
	/** A place on a worn garment's outer side about the neck and the way out of it, in the body's reference pose, by its four strongest bones (the body's) */
	struct FHairCollarPlace
	{
		FVector3f At = FVector3f::ZeroVector;
		FVector3f Normal = FVector3f::ZeroVector;
		int32 Bones[4] = { INDEX_NONE, INDEX_NONE, INDEX_NONE, INDEX_NONE };
		float Weights[4] = { 0.f, 0.f, 0.f, 0.f };
		float Radius = 0.f;
		/** The least mwh.Hair.CollarSpheres it has a sphere at: 1 a collar's, 2 a hood's; 3 one of the large ones that fill a hood (at 3 only) */
		int32 Mode = 1;
		/** One of those holds the hair off this place: no sphere of its own at 3 */
		bool bFilled = false;
		/** (3) the garment's layer */
		int32 Layer = INDEX_NONE;
	};
	TArray<FHairCollarPlace> HairCollar;
	/** Where neck_01 was (the body's reference pose) when they were chosen */
	FVector3f HairCollarBase = FVector3f::ZeroVector;
	struct FMwhReach
	{
		bool bActive = false;
		int32 Handle = INDEX_NONE;
		float Press = 2.f, In = 0.6f, Hold = 1.f, Out = 0.5f, Time = 0.f;
	};
	FMwhReach Reaches[2];
	/** The hop (StartHop): its start in world time (negative: none), size and the lift of this frame */
	double HopStart = -1.0;
	/** The live driver's last samples (PushLiveBodyPose), oldest first: its time (the driver's clock) and the bones' local transforms */
	struct FLiveSample
	{
		double Time = 0.0;
		TArray<FTransform> Local;
	};
	TArray<FName> LiveBones;
	TArray<FLiveSample> LiveSamples;
	/** Game time less the driver's clock, and the time between its samples (both smoothed: a sample's own lateness is not followed) */
	double LiveClockOffset = 0.0;
	double LiveInterval = 0.0;
	/** The pair of samples the body plays between now (LiveSamples' index of the first), and that pair */
	int32 LiveBracket = INDEX_NONE;
	TSharedPtr<FMwhLivePose, ESPMode::ThreadSafe> LivePose;
	/** The webcam's body (MwhLiveMocap.cpp): its newest sample solved into the bones and given to PushLiveBodyPose; true while it has the whole body
	 *  (the body clip stops meanwhile; while it comes in or goes, the clip plays under it). Game thread, once per tick */
	bool TickMocap();
	/** A test line per frame with the limbs' directions (mwh.Trace.Bones) */
	void TraceBones() const;
	TSharedPtr<FMwhMocapSolver> Mocap;
	bool bMocapDriving = false;
	/** How much of the body the webcam's pose has over the clip (it comes in over 0.35 s and goes over 0.5 s; 1 while it drives) */
	float LiveWeight = 0.f;
	/** The webcam's controls last taken, and how much of the face they have over the clip's (mwh.Webcam.FaceBlend) */
	TWeakObjectPtr<const UMwhFaceClip> LiveFace;
	float LiveFaceWeight = 0.f;
	/** The hop sent through PushLiveBodyPose (mwh.Hop.ThroughLive): its last key sent */
	int64 HopLiveKey = -1;
	float HopHeight = 0.f, HopAir = 0.5f, HopCrouch = 0.f, HopLiftNow = 0.f;
	int32 HopBone = 1;
	float EvaluateHop(double Seconds) const;
	/** Tests of the hair's motion (MwhLiveHairDyn.cpp): the body's playback gets this frame's turn of the head (StartHeadTurn), and mwh.Trace.HairWave's
	 *  lines are kept coming once the frame's ticks have run (TraceHairWaveAfterTick) */
	void UpdateHairDynTests(struct FMwhPlayback& Playback);
	void TraceHairWaveAfterTick(UWorld* World, ELevelTick TickType, float DeltaSeconds);
	TSharedPtr<struct FMwhHairDynTests> HairDynTests;
	/**
	 * Per-frame test lines while mwh.Trace.Motion or one of the hair's traces is on: the tissue's displacement over the clip (TraceMotion, in the actor's
	 * tick), and the hair's points against the body's skin, the face's skin and their kinematic pose (TraceHairAfterTick). The hair's lines are written
	 * once every tick of the frame has run, from the frame's own solve and the pose that solve followed: read in the actor's tick, the hair was
	 * the frame before's and the skin this frame's, so a moving body's skin stood a frame's motion into the hair
	 */
	void TraceMotion();
	void TraceHairAfterTick(UWorld* World, ELevelTick TickType, float DeltaSeconds);
	void TraceHair(const FString& Clip);
	FDelegateHandle HairTraceHandle;
	int32 TraceFrame = 0;
	/**
	 * A test of the solvers' output (mwh.Trace.Solvers): a line per traced frame with a checksum of what each solver gave the frame before, and those
	 * numbers themselves to a file (mwh.Trace.SolversFile). A recording that starts a clip while it is on (StartSolverTrace) restarts the solvers from
	 * rest a frame after the body shows the clip: the limb fix first (SolverTraceLimbReset: with the playback that starts the clip), then the hair, the
	 * tissue and the cloth on a pose that follows from the clip alone (SolverTraceCountdown)
	 */
	void TraceSolvers();
	/** The trace's place in a frame: before anything ticks, when every solve of the frame before has ended whatever order the frame's ticks take */
	void TraceSolversBeforeTick(UWorld* World, ELevelTick TickType, float DeltaSeconds);
	FDelegateHandle SolverTraceHandle;
	int32 SolverTraceFrame = 0;
	int32 SolverTraceCountdown = 0;
	bool bSolverTraceLimbReset = false;
	/** What TickSecondary took of the game thread in the last frame, its test lines not counted (ms) */
	float SecondaryTickMs = 0.f;
	/**
	 * The solvers' debug views (MwhLiveSolverDebug.cpp; mwh.Debug.Hair, mwh.Debug.Tissue, mwh.Debug.Cloth, off by default): what each solver met this
	 * frame, as lines over the picture, drawn once every tick of the frame has run (DrawSolverDebug, bound while a view is on)
	 */
	static bool WantsSolverDebug();
	void DrawSolverDebug(UWorld* World, ELevelTick TickType, float DeltaSeconds);
	/** Per groom slot and collision body of its solver: its kind, in how many frames of the view it was some node's nearest body and pushed a node, and its largest lag (cm) */
	struct FSolverDebugBody
	{
		FName Name;
		int32 Kind = 0;
		int32 Frames = 0;
		int32 Nearest = 0;
		int32 Hit = 0;
		float Lag = 0.f;
	};
	void LogSolverDebugBodies();
	TArray<TArray<FSolverDebugBody>> SolverDebugBodies;
	UPROPERTY(Transient)
	TObjectPtr<class ULineBatchComponent> SolverDebugLines;
	FDelegateHandle SolverDebugHandle;
	int32 SolverDebugFrame = 0;
	/** The cloth view's: each free particle's offset from its skinned place a frame ago (the outfit component's space), and since the last line of numbers the
	 *  largest change of one in a frame (cm) and the most particles that went back on their way in a frame, the largest lag of the colliders the cloth was given (those on a bone alone, those that go with the tissue) */
	TArray<FVector3f> SolverDebugClothOffsets;
	TArray<FVector3f> SolverDebugClothSteps;
	float SolverDebugClothStep = 0.f;
	int32 SolverDebugClothFlips = 0;
	/** ... per free particle its place and its skinned place (the outfit component's space) a frame ago, two frames ago, and the last bend of its path ([0] the
	 *  particle, [1] its skinned place; then [0] last, [1] before, [2] bend), and the most whose path bent back on its last bend in a frame */
	TArray<FVector3f> SolverDebugClothPlaces[2][3];
	int32 SolverDebugClothWayFlips[2] = { 0, 0 };
	float SolverDebugClothLag[2] = { 0.f, 0.f };
	/** Per clothing asset of a worn size, its simulation mesh as cooked (the fit writes the asset's own) */
	TMap<TWeakObjectPtr<class UClothingAssetCommon>, TSharedPtr<const TArray<FVector3f>>> ClothRestCache;
	/** ... and its particles' own skin weights as cooked (the body mesh's bones by name): a legacy garment's cloth skins with the blend of
	 *  them and the transferred ones, as its render mesh does (ApplyOutfitCloth overwrites the asset's, from the fit) */
	TMap<TWeakObjectPtr<class UClothingAssetCommon>, TSharedPtr<const TArray<MwhOutfitFit::FWeights>>> ClothOwnCache;
	/** ... and its triangles (the pieces of a garment that hang: MwhOutfitFit::HangParticles) */
	TMap<TWeakObjectPtr<class UClothingAssetCommon>, TSharedPtr<const TArray<uint32>>> ClothIndexCache;
	/** Per size mesh worn, its LODs' cloth mapping as cooked (which particles draw a render vertex: each fit makes the mesh's own from it, MwhOutfitFit::RefitClothMapping) */
	TMap<TWeakObjectPtr<USkeletalMesh>, TSharedPtr<const TArray<FMwhOutfitClothFit::FCookedMap>>> ClothMapCache;
	/** Per clothing asset of a worn size, its max distances as cooked (ApplyOutfitCloth shapes the asset's own, from these, each time) */
	TMap<TWeakObjectPtr<class UClothingAssetCommon>, TArray<float>> ClothMaxDistanceCache;

	UPROPERTY(Transient)
	TObjectPtr<USkeletalMesh> FaceMesh;

	UPROPERTY(Transient)
	TObjectPtr<UMwhFaceVertexMap> VertexMap;

	UPROPERTY(Transient)
	TObjectPtr<UMwhBodyKit> BodyKit;

	UPROPERTY(Transient)
	TObjectPtr<UAnimSequence> PlayingAnimation;

	TSharedPtr<FMwhFaceModel> Model;
	TSharedPtr<FMwhBodyModel> BodyModel;
	TSharedPtr<FMwhLiveFaceMailbox> Mailbox;
	UE::Tasks::FTask RunningTask;
	UE::Tasks::FTask BodyInitTask;
	bool bFaceModelStarted = false;
	bool bModelStartLeft = false;
	int32 TicksWithoutModel = 0;
	/** The cooked buffers the models start from, read before anything else is written into the meshes */
	TArray<FMwhFaceLodLayout> FaceLayouts, BodyLayouts;
	/** The start's character before the models: none, asked for (its file and the body's meshes are on their way), on screen */
	enum class EEarly : uint8 { None, Wanted, Shown };
	EEarly EarlyStage = EEarly::None;
	double EarlySince = 0.0;
	/** What has come of her so far, as one number, and when it last changed */
	uint64 EarlyArrived = 0;
	double EarlyArrivedAt = 0.0;
	uint32 EarlyStateWanted = 0;
	TSharedPtr<struct FMwhEarlyCharacter> EarlyRead;
	UE::Tasks::FTask EarlyReadTask;
	FMwhFaceLook EarlyBlankLook;
	FMwhWardrobeSettings EarlyBlankWardrobe;
	/** GetDnaMeshBounds while she is on screen and the model is not hers, in the face component's space */
	TMap<int32, FBox> EarlyBounds;
	/** What the models evaluated meanwhile, the last of each buffer */
	TSharedPtr<FMwhFaceUpdate> HeldFace;
	TSharedPtr<FMwhBodyUpdate> HeldBody, HeldWeights;
	EMwhBodyOp HeldBodyOp = EMwhBodyOp::Refresh;
	/** The commit EndEarly puts on has the shape that was shown (OnWardrobeCommit) */
	bool bEarlyShapeStays = false;
	EStatus Status = EStatus::Loading;
	FString StatusText;
	double LoadStart = 0.0;

	// One task at a time; consecutive drag updates collapse into the newest
	TArray<FMwhLiveRequest> Pending;
	bool bTaskRunning = false;
	/** ... and it is a body request's */
	bool bBodyTaskRunning = false;
	/** ... whose body is not in yet (after a commit's body its skin weights are still computed, which change no measurement) */
	bool bBodyAnswerWaits = false;
	/** Results that wait for BeforePose, and whether a body is among them */
	int32 HeldResults = 0;
	bool bBodyHeld = false;
	/** The frame the body's joints last changed in */
	uint64 BodyJointsFrame = 0;
	FMwhBeforePoseTick BeforePoseTick;
	int32 UploadsInFlight = 0;
	double BusySince = 0.0;
	int32 NextSerial = 1;

	int32 DragGizmo = INDEX_NONE;
	bool bDragLandmark = false;
	uint8 DragMode = 0;
	bool bBlending = false;
	TArray<float> LastBlendWeights;
	FVector3f LastDragDelta = FVector3f::ZeroVector;
	/** A rotation drag's turn and a scale drag's gain as last sent (the model's drag update carries both, whichever mode it is in) */
	FVector3f LastDragTurn = FVector3f::ZeroVector;
	float LastDragScale = 0.f;
	/** Sends a DragUpdate or DragEnd with the last position, turn and gain (every one of them a step, bDragStepSent) */
	void SendDrag(EMwhFaceOp Op);
	/** Whether a step of the drag has been sent */
	bool bDragStepSent = false;
	FMwhFaceLook Look;
	/** The geometry part of the look the model has (what SetLook compares against) */
	FMwhFaceLook ModelLook;
	bool bModelLookApplied = false;
	void ApplyLookGeometry(bool bAll);
	/** A slider or a diagram of the look still held (mwh.Face.LiveLook): what its steps changed since the last commit, the CoalesceKey of that, and when
	 *  the last step came (< 0: none is open). The steps show at LOD0; the whole is committed on release, before any other request reaches the models */
	FMwhFaceEdit LookStep;
	uint32 LookStepKey = 0;
	/** Its steps changed nothing but the Teeth tool's shown expression (OnModelCommitted) */
	bool bLookStepExpressionOnly = false;
	double LookStepAt = -1.0;
	bool IsLookStepOpen() const { return LookStepAt >= 0.0; }
	void CommitLookStep();
	void TickLookStep();
	/** The handles and landmarks in the face component's space (what the turntable and the floor lift move with the character); zero: hidden */
	TArray<FVector> GizmoLocal;
	TArray<FVector> LandmarkLocal;
	/** Such points in world space; a hidden one stays zero */
	static TArray<FVector> PointsToWorld(const TArray<FVector>& Local, const FTransform& ToWorld);
	/** The LOD0 triangles RaycastMeshes tests, read from the meshes' index buffers the first time */
	mutable TArray<uint32> PickFaceIndices;
	mutable TArray<uint32> PickBodyIndices;
	/** Those of them PickFaceVertex tests: the head's skin, the eyeballs and the teeth */
	mutable TArray<uint32> PickSolidIndices;
	/** Fills it the first time; false: the face is not there yet, or its triangles are on the GPU alone */
	bool ReadSolidIndices() const;

	// The edit being timed (a drag from its first update to its committed upload, or one randomize/reset)
	bool bTimingEdit = false;
	int32 TimedGizmo = INDEX_NONE;
	FMwhEditTimings Current;
	FMwhEditTimings AllDragUpdates;
	TArray<double> CommitMs;
	int32 DragCount = 0;
	TArray<double> LoadingFrameMs;

	// The body
	EBodyStatus BodyStatus = EBodyStatus::None;
	FString BodyStatusText;
	double BodyLoadStart = 0.0;
	TSharedPtr<FStreamableHandle> BodyKitLoad;
	TSharedPtr<FStreamableHandle> AnimationLoad;
	bool bBodyModelStarted = false;
	bool bFaceAttached = false;
	bool bGateBodyArrival = false;
	bool bBodyArrivalWaiting = false;
	/** TakeStartBodyStates, TakeBodyProblem */
	struct FStartBodyStates
	{
		TArray<uint8> Face;
		TArray<uint8> Body;
	};
	TSharedPtr<FStartBodyStates> StartBodyStates;
	FString BodyProblem;
	TArray<FMwhBodyConstraint> BodyConstraints;
	int32 BodyType = INDEX_NONE;
	float BodyGlobalDelta = 1.f;
	/** The body's handles and the pinned measurements' contours in the body component's space, at rest */
	TArray<FVector> BodyGizmoLocal;
	TArray<TArray<FVector>> BodyContoursLocal;
	/** Whether the body on screen has a pose to take points along (GetPosedGizmoWorldPositions, GetBodyContoursWorld) */
	bool HasPosedBody() const;
	TArray<FString> BodyGizmoNames;
	bool bBodyConstraintDrag = false;
	bool bBodyBlending = false;
	bool bBodyDeltaDrag = false;
	/** The Global Delta slider's value since it was pressed (unset: not moved yet) */
	TOptional<float> BodyDeltaWanted;
	TArray<float> LastBodyBlendWeights;
	/** What BlendHeadWithBody was given, until the drag ends */
	TArray<TSharedPtr<const TArray<uint8>>> HeadBlendStates;
	uint8 HeadBlendOption = 2;
	bool bHeadBlendSymmetric = true;
	TArray<float> LastBodyTargets;
	TArray<bool> LastBodyActive;
	/** The face's bones that are body bones: face bone -> body bone (the rest keep the face's cooked local pose) */
	TArray<int32> FaceToBodyBone;
	TArray<FTransform> BodyRefPose;
	/** The body vertex each body handle sits on (the nearest to it in the body's own space), looked for again when a handle has moved:
	 *  GetPosedGizmoWorldPositions moves the handle with that vertex's skin weights */
	mutable TArray<int32> BodyGizmoVertex;
	mutable TArray<FVector> BodyGizmoVertexAt;
	/** By measurement: the body vertex next to each point of its contour. A contour's points lie at the same places of the skin whatever the body's
	 *  shape, so they are looked for once (again when the contour has another number of points) */
	mutable TMap<int32, TArray<int32>> BodyContourVertex;
	int32 AnimationIndex = INDEX_NONE;
	float AnimationHoldTime = -1.f;
	FMwhEditTimings BodyCurrent;
	FMwhEditTimings AllBodyUpdates;
	TArray<double> BodyFaceMs;
	/** Live body steps: the evaluation's parts (solve, mesh, controls, pose) */
	TArray<double> BodyPartMs[4];
	/** The skin weights last given to the body's LOD0, fitted to its sections and its vertex buffer's influence count (what the
	 *  GPU skins it with: LogSkinWeights, the CPU skinning of the outfit checks) */
	TArray<FSkelMeshSkinWeightInfo> BodyWeightsLod0;
	/** The skin model's LOD0 weights before that fit (the 12 strongest, every bone of the skeleton): the outfit's weights come
	 *  from these, as the Creator's resize graph reads the body mesh's own weights; the fitted ones depend on the platform (the
	 *  cooked LOD0 holds 12 influences natively and 8 in the browser) */
	TArray<FSkelMeshSkinWeightInfo> BodyModelWeightsLod0;
	TArray<double> BodyCommitMs;
	bool bFitting = false;
	bool bRigHeldLogged = false;
	double FitStart = 0.0;
	/** The evaluated body's box (A pose, mesh space), without the margin the culling bounds add for the clips */
	FBox3f BodyBox = FBox3f(ForceInit);
	int32 BodyEditCount = 0;
	EMwhBodyOp LastBodyCommitOp = EMwhBodyOp::Refresh;
	int32 BodyCommitsInFlight = 0;
	TArray<double> BodyLoadingFrameMs;
	/** A preset's body state picked before the body was loaded (applied once it is) */
	TArray<uint8> PendingBodyState;
	/** Import: who is told when the face's or the body's DNA fit has been committed (or has failed, with a reason) */
	TFunction<void(const FString&)> FaceImportDone;
	TFunction<void(const FString&)> BodyImportDone;
	/** What a preset and a document share: the look, the wardrobe, the face edit and the body (bPreset: the preset's rules for the underwear and the outfit;
	 *  bOwnOutfit: a preset's own clothes are worn) */
	void ApplyCharacter(const FMwhFaceLook& InLook, const FMwhWardrobeSettings& Worn, bool bWardrobeValid, const TArray<uint8>& FaceState,
		const TArray<uint8>& BodyState, bool bPreset, bool bOwnOutfit = true);

	// The rig
	UPROPERTY(Transient)
	TObjectPtr<UDNA> FaceDna;

	UPROPERTY(Transient)
	TObjectPtr<UDNA> BodyDna;

	/** The DNAs of the rig being made (filled on the task, shown when it is done) */
	UPROPERTY(Transient)
	TObjectPtr<UDNA> PendingFaceDna;

	UPROPERTY(Transient)
	TObjectPtr<UDNA> PendingBodyDna;

	TSharedPtr<FMwhFaceRig> FaceRig;
	TSharedPtr<FMwhFaceRigLayout> FaceRigLayout;
	ERigStatus RigStatus = ERigStatus::None;
	FString RigStatusText;
	double RigStart = 0.0;
	/** When the last edit was committed or was last in flight: a clip playing through it is rigged again mwh.Rig.AfterEdit seconds later */
	double RigQuietSince = 0.0;
	/** A rig was asked for before the body was there: it starts once the body is ready */
	bool bRigWanted = false;
	FString RigDumpTag;
	FString RigReferenceDna;
	bool bRigMorph = false;
	FString PresetKey;
	int32 PresetFaceRevision = -1;
	/** The unedited preset's LOD 0 as last committed (NoteFaceCommitted) */
	TArray<FVector3f> PresetFaceVertices;
	/** The preset whose own face has the number RiggedFaceRevision, and that face, once the key was set again (SetPresetKey) */
	FString RiggedPresetKey;
	TArray<FVector3f> RiggedPresetVertices;
	/** SetImportedRigs: the files, the numbers of the face and the body they belong to, and the body whose mesh has its own rig's skin weights */
	TSharedPtr<const TArray<uint8>> ImportedHeadRig;
	TSharedPtr<const TArray<uint8>> ImportedBodyRig;
	int32 ImportedHeadRevision = -1;
	int32 ImportedBodyRevision = -1;
	int32 ImportedWeightsRevision = -1;
	/** The face mesh has the morph targets of a baked rig (the held-frame offsets of a reference rig are not used then) */
	bool bMorphActive = false;
	/** The face's morph deltas, kept for the dump (mwh.Morph.KeepCpu 1) */
	TSharedPtr<struct FMwhFaceMorphBuild> MorphKept;
	/** A reference rig's DNA and RigLogic (its blend shapes), and the held frame whose blend shapes the face shows */
	TSharedPtr<IDNAReader> ReferenceRig;
	TSharedPtr<FRigLogic> ReferenceRigLogic;
	int32 ReferenceShownClip = INDEX_NONE;
	float ReferenceShownTime = -1.f;
	void UpdateReferenceFrame();
	/** Commits of face and body (a rig remembers the ones it was made from). The face's number comes back when the face does: OwnFaceRevision is the
	 *  face without the Teeth tool's shown expression, LastFaceRevision the last number given */
	int32 FaceRevision = 0;
	int32 OwnFaceRevision = 0;
	int32 LastFaceRevision = 0;
	int32 BodyRevision = 0;
	int32 RiggedFaceRevision = -1;
	int32 RiggedBodyRevision = -1;
	int32 RiggedFaceRevisionPending = -1;
	int32 RiggedBodyRevisionPending = -1;
	/** The rig being made can be stopped by this; one that was is asked for again once the edits are quiet */
	TSharedPtr<std::atomic<bool>> RigCancel;
	double RigCancelTime = 0.0;
	bool bRigAgain = false;
	TArray<FTransform> FaceRigPose;
	TArray<FName> FaceControlCurves;
	TArray<double> RigMs;

	// The animation preview
	UPROPERTY(Transient)
	TObjectPtr<UMwhAnimLibrary> AnimLibrary;

	UPROPERTY(Transient)
	TObjectPtr<UMwhFaceClip> PlayingFaceClip;

	TSharedPtr<FStreamableHandle> AnimLibraryLoad;
	TSharedPtr<FStreamableHandle> PreviewClipLoad;
	int32 PreviewClip = INDEX_NONE;
	/** The library row whose face clip plays (INDEX_NONE: none): the Creator's separate Face Animation and Body Animation pickers */
	int32 PreviewFaceClip = INDEX_NONE;
	int32 WantedPreviewFaceClip = INDEX_NONE;
	/** The clip that plays once the rig is made */
	int32 WantedPreviewClip = INDEX_NONE;
	/** The rows PreviewClipLoad is fetching */
	int32 LoadingPreviewClip = INDEX_NONE;
	int32 LoadingPreviewFaceClip = INDEX_NONE;
	double AnimTime = 0.0;
	bool bAnimPaused = false;
	/** SetEditPoseHeld: a shape tool is open, the rest pose shows and the clip's clock waits */
	bool bEditPoseHeld = false;
	bool bCharacterHeld = false;
	/** Whether a rig asked for now is left for the hold's end (SetCharacterHeld); TickAnimation then makes it (bRigAgain) */
	bool LeaveRigForLater();
	/** GetFloorLift: the raise now, where the actor was placed, and the body's lowest point (cm, its space) as BodyLod0 holds it */
	float FloorLiftCm = 0.f;
	FVector BaseActorLocation = FVector::ZeroVector;
	float BodyLod0MinZ = 0.f;
	void UpdateFloorLift();
	/** The soles for the body's animation (mwh.Anim.Soles), found again when the body, its reference pose or the raise for its shoes changes; none: the feet as the clip has them */
	TSharedPtr<const struct FMwhSoles, ESPMode::ThreadSafe> GetSoles();
	TSharedPtr<const struct FMwhSoles, ESPMode::ThreadSafe> Soles;
	FMatrix44f SolesInverse[4];
	float SolesLiftCm = 0.f;
	int32 SolesSerial = -1;
	UPROPERTY(Transient)
	TObjectPtr<USkeletalMeshComponent> LegacyReference;
	float AnimRate = 1.f;
	bool bHoldAtPeak = false;
	float TurntableSpeed = 0.f;
	float TurntableYaw = 0.f;
	/** Switched off: the yaw it turns back from (0: not turning back), and for how long it has */
	float TurntableBackFrom = 0.f;
	float TurntableBackTime = 0.f;
	TArray<double> AnimFrameMs;

	// Hair and wardrobe
	UPROPERTY(Transient)
	TObjectPtr<UMwhGroomLibrary> GroomLibrary;

	UPROPERTY(Transient)
	TObjectPtr<UMwhOutfitLibrary> OutfitLibrary;

	/** The garments worn, one per layer (MwhWardrobe::NumOutfitLayers), and the layer the per-garment code works on now (OL: the top's unless a
	 *  ForEachOutfitLayer or an FScopedOutfitLayer sets another). Not reflected: AddReferencedObjects keeps their objects */
	FMwhOutfitLayer OutfitLayers[MwhWardrobe::NumOutfitLayers];
	FMwhOutfitLayer* OL = &OutfitLayers[0];
	/** Sets OL for a scope */
	struct FScopedOutfitLayer
	{
		FScopedOutfitLayer(AMwhLiveFace& InFace, int32 Layer) : Face(InFace), Before(InFace.OL) { Face.OL = &Face.OutfitLayers[Layer]; }
		~FScopedOutfitLayer() { Face.OL = Before; }
		AMwhLiveFace& Face;
		FMwhOutfitLayer* Before;
	};
	/** Runs Fn(Layer) with OL set to each layer in turn */
	template <typename FnType>
	void ForEachOutfitLayer(FnType&& Fn)
	{
		for (int32 Layer = 0; Layer < MwhWardrobe::NumOutfitLayers; ++Layer)
		{
			FScopedOutfitLayer Scope(*this, Layer);
			Fn(Layer);
		}
	}
	/** The worn entry of OL's layer (null: nothing on it), and its item ("" if none) */
	FMwhWornItem* LayerWorn() { return MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, OL->Index); }
	const FMwhWornItem* LayerWorn() const { return MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, OL->Index); }
	FString LayerItem() const { const FMwhWornItem* W = LayerWorn(); return W ? W->Item : FString(); }
	/** The layers whose garment is on screen */
	bool IsLayerShown(const FMwhOutfitLayer& Layer) const;
	/** ... or that a body slider hides only until the new body's fit is in: the hair lies on it all the while, or it would fall into the hood's place and be thrown out over it again */
	bool IsLayerUnderHair(const FMwhOutfitLayer& Layer) const;
	/** Puts the wardrobe's Outfits on the layers: each layer whose item changed is fetched and fitted (its OutfitBefore: what it wore) */
	void LoadOutfitLayers(const FMwhWardrobeSettings& Before);
	/** The outfit OL's sizes are picked for is the garment the wardrobe names for the layer (its asset is in). Not so while another's asset is fetched */
	bool IsLayerItemWorn() const { const UMwhOutfit* Picked = OL->PickedOutfit(); return Picked && Picked->Name.Equals(LayerItem(), ESearchCase::IgnoreCase); }
	/** The name of the size OL's garment is fitted in (OutfitMesh's; "" without one) */
	FString FittedSizeName() const;
	/** The garment the wardrobe names for OL's layer (its asset or a size) is on its way, or is looked at again when the package load running now is in */
	bool IsLayerItemComing() const;
	/** OL's layer wears nothing any more because an item of another layer takes its place (a full outfit picked over trousers), and that item is not on screen yet */
	bool IsReplacementComing() const;
	/** Each tick: what the wardrobe names is worn, on its way, or asked for again here, whatever let its fetch go (Docs/CYCLE7A.md, "Bugs") */
	void TickOutfitWanted();
	void TickGroomsWanted();
	uint32 OnScreenHash = 0;
	/** The fetches were let go for a preset picked over them (LetGoWardrobeFetches): nothing is asked for again until that preset's wardrobe is set, another
	 *  pick is made, or the preset fails */
	bool bWardrobeLetGo = false;
	/**
	 * The skin's hidden-face maps of the garments on screen in one (a render target the maps are multiplied into: the Creator merges the maps of several
	 * outfits, TryCombineHiddenFaceMaps); the map itself for one garment, null for none. Drawn again until the draw is sure to be in: the web RHI leaves a draw out while its pipeline compiles
	 * (MwhPage::DrawsLeftOut), and the one draw of cycle 6's merge was left out in every visit: with two garments on, no skin was culled.
	 */
	UTexture* CombineHiddenFaceMaps(const TArray<UTexture*>& Maps, int32 Which);
	/** The head mesh's skin deep under the worn top, hidden while an arm is overhead, and always under a top of the game's own (the head's UV space, 0: hidden; mwh.Outfit.HeadUnderTop): the head's mesh goes down over the shoulders, and only the Creator's own
	 *  garments bring a map for it. Made again when the top is fitted again. Null: nothing lies that deep, or the head or the top is not there */
	UTexture2D* HeadUnderTopMap();
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> HeadUnderTopTexture;
	int32 HeadUnderTopSerial = -1;
	bool bHeadUnderTop = false;

	/** The worn outfits' hidden-face maps, held while worn (a map the skin let go of while the outfit was hidden for a drag
	 *  was collected, and the next size brought it back as a new texture the skin was never given) */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UTexture2D>> HeldHiddenFaceMaps;

	/** The combined maps (body, head) and what they were made of */
	UPROPERTY(Transient)
	TArray<TObjectPtr<class UTextureRenderTarget2D>> CombinedHiddenFaces;
	struct FCombinedHiddenFaces
	{
		TArray<TWeakObjectPtr<UTexture>> Of;
		int32 Mips = 0;
		/** When it last changed and was last drawn (seconds), the web RHI's count of draws left out then, and the draws since that count moved */
		double ChangedAt = -1.0;
		double DrawnAt = -1.0;
		int32 LeftOut = 0;
		int32 Still = 0;
		bool bSettled = false;
	};
	FCombinedHiddenFaces CombinedHiddenFacesNow[2];

	/** The size's own body map, else the outfit's */
	static UTexture2D* BodyHiddenMapOf(const UMwhOutfit* Outfit, const UMwhOutfitSizeData* Size);

	FMwhWardrobeSettings Wardrobe;
	int32 WardrobeRevision = 0;
	/** A wardrobe pick that sets the eyelash type (and a type that picks the eyelash groom) does not echo back */
	bool bSyncingEyelashes = false;
	/** Per groom slot: what is being fetched, since when, and the item its component shows */
	struct FGroomSlotState
	{
		TSharedPtr<FStreamableHandle> Load;
		/** The item fetched now (its handle Load), and the item wanted (the sign names it): a pick made while another is fetched
		 *  waits for that fetch to end (a package load cannot be stopped; one fetch at a time per slot) */
		FString InFlight;
		FString Loading;
		FString Shown;
		/** What the slot wore before the pick being fetched, put back if it cannot be loaded */
		FMwhWornItem Before;
		int32 Retries = 0;
		double RequestedAt = 0.0;
		/** World time the groom was set on its component (its first frame on screen comes after) */
		double AppliedWorldTime = -1.0;
		double LoadMs = 0.0;
		double FirstFrameMs = -1.0;
		/** Its textures are being streamed in (the sign stays up): since when */
		double TexturesSince = -1.0;
		/** The card atlases kept at full resolution for it */
		TArray<TWeakObjectPtr<UTexture2D>> ForcedTextures;
		/** The load in flight had to fetch (the item was not in memory): only a fetch shows the loading sign; the sign's clock
		 *  (the fetch's start, which its textures' wait continues; or the start of a texture wait of its own: card mode) */
		bool bFetching = false;
		double SignSince = 0.0;
		/** The browser's prefetch of the item's bytes (MwhWebPrefetch; 0: none), whether it is still running, its bytes so far
		 *  and in all; the failed downloads of its files counted when the package load started, and since when the package load
		 *  waits after one (a stalled fetch) */
		int32 Prefetch = 0;
		bool bPrefetching = false;
		int64 PrefetchLoaded = 0;
		int64 PrefetchTotal = 0;
		int32 FailuresAtLoad = 0;
		double StalledSince = -1.0;
		/** A preset changed the item: the one it wore before is hidden until the new one is on (shown again if that fails) */
		bool bHiddenForPreset = false;
		/** The baked face texture being loaded (for the item named), and the one the face shows */
		TSharedPtr<FStreamableHandle> BakedLoad;
		FString BakedLoading;
		/** The loads of that texture that failed one after the other (a second try, then none until the cards are switched or another groom is worn) */
		int32 BakedFailures = 0;
		FString BakedShown;
		/** The baked texture kept at full resolution while the face shows it, and since when it is waited for (negative: in) */
		TWeakObjectPtr<UTexture2D> BakedForced;
		double BakedWaitSince = -1.0;
		/** Hair cards on: since when the item in flight, its package in, waits for its card atlases before it takes the place of the one worn (negative: it does not) */
		double AtlasesSince = -1.0;
		/** The guides of the item in flight being read before it comes on (WaitsForGuides) */
		TSharedPtr<struct FMwhGuidesRead> GuidesRead;
		/** The same of items picked over, kept until each has ended: letting go of one that still runs waits for it on the game thread */
		TArray<TSharedPtr<struct FMwhGuidesRead>> GuidesOver;
		/** Since when the shown groom's simulation is waited for (negative: running, or none needed): the sign stays up
		 *  meanwhile (natively in an editor build Epic's solver compiles first; until then the hair does not follow the face) */
		double SimWaitSince = -1.0;
	};
	TArray<FGroomSlotState> GroomSlots;
	/** Items loaded in this visit, and items whose last load failed (the tiles' badges): per groom slot, then the outfits', by name whatever its case */
	TSet<FString> FetchedItems[MwhWardrobe::NumGroomSlots + 1];
	/** An item Prepare fetches and holds */
	struct FPreparedItem
	{
		/** EMwhGroomSlot, INDEX_NONE for the outfits */
		int32 Slot = INDEX_NONE;
		FString Item;
		/** What is loaded now (the item itself first), its prefetch while that runs (the browser; 0: none), and the loads that hold it */
		TArray<FSoftObjectPath> Paths;
		int32 Prefetch = 0;
		TArray<TSharedPtr<FStreamableHandle>> Loads;
		/** A garment: its asset is in and a size of it is not asked for yet, or the body has changed since; and the size fetched (INDEX_NONE: none yet) */
		bool bSizeWanted = false;
		int32 Size = INDEX_NONE;
		bool bIn = false;
	};
	/** The items Prepare holds ("<slot>|<item>") */
	TMap<FString, FPreparedItem> PreparedItems;
	/** Their meshes that a task reads now (ReadPreparedSize); a mesh stays while it is read (AddReferencedObjects) */
	struct FPreparedRead
	{
		TObjectPtr<USkeletalMesh> Mesh;
		UE::Tasks::TTask<TSharedPtr<FMwhOutfitRead>> Task;
	};
	TArray<FPreparedRead> PreparedReads;
	TSet<FString> FailedItems[MwhWardrobe::NumGroomSlots + 1];
	/** The preview visibility switches, and the Clay material shown for a body drag */
	bool bGroomsHidden = false;
	bool bOutfitHidden = false;
	bool bClayForDrag = false;
	bool bClayPreview = false;
	bool bTopologyPreview = false;
	/** The body's first fetch, prefetched in the browser (its files and its kit) */
	int32 BodyPrefetch = 0;
	int64 BodyPrefetchLoaded = 0;
	int64 BodyPrefetchTotal = 0;
	/** "Always Use Hair Cards" asked for and waiting for the atlases (since when; negative: not waiting), their prefetch; and
	 *  whether the cards are drawn now (the wardrobe's setting is what was asked for) */
	double CardsWaitSince = -1.0;
	bool bCardsShown = false;
	int32 CardsPrefetch = 0;
	/** The last tick (frame gaps are logged) */
	double LastTickAt = 0.0;
	/** The hidden-face maps the skin has now (set again only on a change) */
	bool bHiddenFacesApplied = false;
	bool bTopUnderwearCovered = false;
	TWeakObjectPtr<UMwhOutfit> HiddenFacesOutfit;
	/** The skin's shrink distance as given with them (cm; mwh.Outfit.SkinShrinkMm sets another) */
	float HiddenFacesShrink = -1.f;
	/** The maps the skin was given (set again when the outfit's maps are other objects than these) */
	TWeakObjectPtr<UTexture> HiddenFacesBodyMap;
	TWeakObjectPtr<UTexture> HiddenFacesHeadMap;
	FString WardrobeError;
	double WardrobeErrorAt = 0.0;
	/** The body's background fetch (WarmBody; 0: none) */
	int32 BodyWarm = 0;
	/** The surface the outfit's skin weights come from, read once: the body's LOD0 triangles, the face's merged LOD (its
	 *  triangles and weights in the body's bones) */
	TArray<uint32> BodyIndicesLod0;
	int32 FaceMergedLod = INDEX_NONE;
	TArray<uint32> FaceIndicesMerged;
	TArray<MwhOutfitFit::FWeights> FaceWeightsMerged;
	using FOutfitLimbJoints = FMwhOutfitLimbJoints;
	/** What a garment's position buffer holds per LOD (FMwhOutfitLayer::OutfitCorrectedLods) */
	enum : uint8 { LodHoldsFit = 0, LodHoldsBlend = 1, LodHoldsOldBlend = 2 };
	/** Each outfit size mesh's cooked buffers, read the first time it is worn: a fit writes the mesh's own buffers (its CPU
	 *  copy too, which re-creates the GPU ones), so a size worn again must not read its rest shape from them */
	TMap<TWeakObjectPtr<USkeletalMesh>, TSharedPtr<const TArray<FMwhFaceLodLayout>>> OutfitRestCache;
	/** The baked poses (MakeOutfitPoseSet), and a bake in progress (AddOutfitPose) */
	TSharedPtr<const MwhOutfitFit::FBakedPoses> OutfitPoses;
	bool bOutfitPosesRead = false;
	/** ... read on a task from the first legacy garment on (ReadOutfitPoses; again with a later size or fit where that failed): on the game thread the file took two
	 *  frames of the first one's wear. TakeOutfitPoses takes what the task read */
	UE::Tasks::TTask<TSharedPtr<const MwhOutfitFit::FBakedPoses>> OutfitPosesTask;
	void ReadOutfitPoses();
	void TakeOutfitPoses();
	MwhOutfitFit::FBakedPoses OutfitPoseBake;
	TMap<TWeakObjectPtr<USkeletalMesh>, TSharedPtr<const MwhOutfitFit::FTopology>> OutfitTopologyCache;
	/** Each outfit size mesh's own authored skin weights (per LOD, per vertex, the body mesh's bones by name), read the first time it is
	 *  fitted (null: the mesh keeps no CPU copy of them): the fit blends them with the transferred ones (MwhOutfitFit::BlendWeights) */
	TMap<TWeakObjectPtr<USkeletalMesh>, TSharedPtr<const TArray<TArray<MwhOutfitFit::FWeights>>>> OutfitOwnWeightsCache;
	/** OutToRead: not read yet, and to be filled by the fit's task (ReadOutfitOwnWeights) */
	TSharedPtr<const TArray<TArray<MwhOutfitFit::FWeights>>> GetOutfitOwnWeights(TSharedPtr<TArray<TArray<MwhOutfitFit::FWeights>>>* OutToRead = nullptr);
	/** The face's render positions per LOD and the body's LOD0 as last written (where the RBF samples are read) */
	TArray<TArray<FVector3f>> FaceLods;
	uint32 FaceShapeSerial = 0;
	TArray<FVector3f> BodyLod0;
	/** Counts the changes of the body a garment is fitted to: its shape, its reference pose, its skin weights */
	int32 BodySurfaceSerial = 0;
	TArray<double> RebindMs;
};

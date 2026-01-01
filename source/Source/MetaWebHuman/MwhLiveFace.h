#pragma once

#include "GameFramework/Actor.h"
#include "MwhBodyModel.h"
#include "MwhCharacterFile.h"
#include "MwhFaceModel.h"
#include "MwhOutfitFit.h"
#include "MwhWardrobeTypes.h"
#include "MwhWebPrefetch.h"
#include "Tasks/Task.h"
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

	/** The outfit: the size's mesh, fitted to the body, a leader-pose follower of the body */
	UPROPERTY(VisibleAnywhere, Category = "Live Wardrobe")
	TObjectPtr<USkeletalMeshComponent> OutfitComponent;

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

	/** Handle (gizmo) positions in world space; empty until ready */
	const TArray<FVector>& GetGizmoWorldPositions() const { return GizmoWorld; }
	/** Where the camera orbits: the middle of the handles once ready, the mesh bounds before */
	FVector GetFaceCenter() const;

	/** Head Sculpt landmarks (the Creator's markers) in world space; empty until ready */
	const TArray<FVector>& GetLandmarkWorldPositions() const { return LandmarkWorld; }
	/** The face mesh's transform: the space the model's handles, landmarks and rays are in (a handle's axes are this transform's) */
	FTransform GetFaceTransform() const;
	/** The first point of the face's or the body's LOD0 triangles (as shown: the pose an animation gives the body) that a world ray meets
	 *  (MwhLivePick.cpp); bOutBody says whether it is the body's */
	bool RaycastMeshes(const FVector& Origin, const FVector& Direction, FVector& OutHit, bool* bOutBody = nullptr) const;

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
	/** A Creator preset: its face state, its look, and its body once the body is loaded (the show-teeth expression stays) */
	void LoadPreset(const UMwhFacePreset& Preset);
	/** Import and export (Docs/IMPORT_EXPORT.md): a character file's character exactly as it was saved (its face and body states when it
	 *  has them, its look including the underwear, what it wears including the outfit); a state it does not hold leaves that one as it is */
	void LoadDocument(const FMwhCharacterDocument& Document);
	/** What the character is now as a document (look, wardrobe and the faces' and body's states; the body's when it is loaded); the
	 *  name and the light rotation are the caller's */
	void CaptureDocument(FMwhCharacterDocument& OutDocument) const;
	/** The face fitted to a face DNA (the file's bytes), committed at every LOD; OnDone says "" or why the DNA does not fit (plain words).
	 *  Alignment: 0 none, 1 translation, 2 rotation and translation, 3 scaling and translation, 4 all (FMwhFaceRequest::DnaAlignment) */
	void ImportFaceDna(const TSharedPtr<const TArray<uint8>>& Bytes, uint8 Alignment, bool bDropHighFrequency, int32 VariantBeforeFit, TFunction<void(const FString&)> OnDone);
	/** The body fitted to a body DNA, committed; the body must be loaded (IsBodyReady) */
	void ImportBodyDna(const TSharedPtr<const TArray<uint8>>& Bytes, TFunction<void(const FString&)> OnDone);
	/** The look's geometry (face texture variant, evaluation settings, eyelashes, teeth) pushed to the face model again */
	void ReapplyLookGeometry();
	/** Runs Run on the models' task once everything queued before it is done (it may read both models), then Done on the game thread.
	 *  The rig object is the one the animation preview uses (its prediction is kept for the face as it was last rigged) */
	void RunModelJob(TFunction<void(FMwhFaceModel&, FMwhBodyModel*, FMwhFaceRig&)> Run, TFunction<void()> Done);
	/** Asks the models whether a character's serialized states load (a state that is empty is not asked about); OnDone gets "" or what is wrong, in plain words */
	void ValidateStates(const TArray<uint8>& FaceState, const TArray<uint8>& BodyState, TFunction<void(const FString&)> OnDone);
	/** The model's folder and the body archetype DNA a rig request names (export asks the rig for the DNAs with them) */
	void FillRigPaths(FMwhRigRequest& Request) const;
	/** Whether the body model is loaded and no request is in flight (a saved or exported character is the one on screen) */
	bool IsBodyReady() const { return BodyStatus == EBodyStatus::Ready; }
	/** Queues a change of the committed face (requests with the same non-zero key replace each other while queued) */
	void ApplyFaceEdit(const FMwhFaceEdit& Edit, uint32 CoalesceKey = 0);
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
	/** mwh.facebodydump: what the face reads of the body it sits on now, for FMwhFaceModelPaths::DefaultBodyFile (call while idle) */
	void WriteFaceBodyFile(const FString& Path) const;

	/** The parametric body: a slider drag (Begin, any number of Updates, End); Active and Targets per constraint */
	bool BeginBodyConstraints();
	void UpdateBodyConstraints(const TArray<bool>& Active, const TArray<float>& Targets);
	void EndBodyConstraints();
	/** A one-step change of the constraints (a pin toggled, a typed value) */
	void SetBodyConstraints(const TArray<bool>& Active, const TArray<float>& Targets);
	bool IsBodyEditing() const { return bBodyConstraintDrag || bBodyBlending; }

	/** The body blend tool: a region (INDEX_NONE: every region) towards up to three presets' bodies; Option 0 skeleton, 1 shape, 2 both */
	bool BeginBodyBlend(int32 Region, const TArray<TSharedPtr<const TArray<uint8>>>& States, uint8 Option);
	void UpdateBodyBlend(const TArray<float>& Weights);
	void EndBodyBlend();
	bool IsBodyBlending() const { return bBodyBlending; }

	/** A fixed body type (MwhBodyTypes index; Blendable: back to the parametric body), the parametric fit of a fixed one */
	void SetBodyType(int32 Type);
	void ParametricFitBody();
	void ResetBody();
	void SetBodyGlobalDelta(float Delta);
	/** Evaluates the body again (e.g. the measurement ranges after bScaleBodyRangesWithHeight changed) */
	void RefreshBody();
	/** The parametric fit of a fixed body is running (the Fit button, or a drag that starts on a fixed body): seconds */
	bool IsFitting() const { return bFitting; }
	double GetFitSeconds() const;
	/** A serialized body state (a preset's) */
	void LoadBodyState(const TArray<uint8>& State);
	TArray<uint8> SerializeBody() const;

	/** What the body panel shows (the last committed or live evaluation) */
	const TArray<FMwhBodyConstraint>& GetBodyConstraints() const { return BodyConstraints; }
	int32 GetBodyType() const { return BodyType; }
	float GetBodyGlobalDelta() const { return BodyGlobalDelta; }
	bool bScaleBodyRangesWithHeight = true;
	/** Body region handles in world space */
	const TArray<FVector>& GetBodyGizmoWorldPositions() const { return BodyGizmoWorld; }
	/** The pinned measurements' contours in world space (Show Measurements), one polyline per pinned measurement */
	const TArray<TArray<FVector>>& GetBodyContoursWorld() const { return BodyContoursWorld; }
	/** The model's region name of each body handle ("spine_04", "gluteus", ...); empty until the first evaluation */
	const TArray<FString>& GetBodyGizmoNames() const { return BodyGizmoNames; }
	/** Checks and tools: the body and face LOD0 meshes (positions, UV 0, triangles) written to Saved/MwhP2 */
	void DumpMeshes(const FString& Name) const;
	FVector GetBodyCenter() const;
	/** The viewport toolbar's Clay preview material: the Clay look stays on whatever a body drag does with it */
	void SetClayPreview(bool bOn);
	/** The toolbar's Topology preview material on the face and the body */
	void SetTopologyPreview(bool bOn);
	/** The skeletons' bones as world-space segments (the Debug menu's Bones): the body's, then the face's; each only if asked for */
	void GetBoneSegments(TArray<TPair<FVector, FVector>>& Out, bool bBody = true, bool bFace = true) const;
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
	/** An edit of the face or the body is in flight (a handle or measurement drag, a blend, a fit, a commit not yet on screen): the revision moves only
	 *  when it ends, yet the body's reference pose is rewritten at every step while RigLogic's neutral joints and the drivers are those of the body before
	 *  it. RigLogic does not drive the face (or the body's correctives) until the edit is over; the rig is then stale, and the preview rigs again */
	bool IsRigHeld() const { return IsDragging() || IsBodyEditing() || bFitting || BodyCommitsInFlight > 0; }
	const FString& GetRigStatusText() const { return RigStatusText; }
	double GetRigSeconds() const;
	/** Rigs the face (and the body's correctives) from the current face and body; loads the body first if needed.
	 *  DumpTag: also writes the model's inputs and predicted values (Saved/MwhP6).
	 *  ReferenceDna (checks only): a cloud rig's DNA file instead of the prediction, its blend shapes shown at held frames or, with bMorph, as
	 *  the face's GPU morph targets weighted by RigLogic (Docs/RIG_ROUND.md) */
	void Rig(const FString& DumpTag = FString(), const FString& ReferenceDna = FString(), bool bMorph = false);

	/** The animation preview: its clips are loaded on first use; playing a clip rigs first when the rig is missing or stale */
	void OpenPreview();
	bool IsPreviewLoading() const;
	const UMwhAnimLibrary* GetAnimLibrary() const { return AnimLibrary; }
	int32 GetPreviewClip() const { return PreviewClip; }
	/** The library row whose face clip plays now, and the one whose body clip plays (INDEX_NONE: none; the body's is PreviewClip unless only a
	 *  face clip plays). The Creator picks them separately (Preview Scene Details' Face Animation and Body Animation) */
	int32 GetPreviewFaceClip() const { return PreviewFaceClip; }
	int32 GetPreviewBodyClip() const { return PlayingAnimation ? PreviewClip : INDEX_NONE; }
	/** INDEX_NONE stops (the A pose); a row's face and body clips both play */
	void PlayPreviewClip(int32 Index);
	/** A face clip and a body clip, each from its own row (INDEX_NONE: that part does not play; both none stops) */
	void PlayPreviewClips(int32 FaceIndex, int32 BodyIndex);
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
	void SetAnimationPaused(bool bPaused);
	bool IsAnimationPaused() const { return bAnimPaused; }
	double GetAnimationTime() const { return AnimTime; }
	/** The preview's play rate (the Creator's Play Rate): 1 is as authored, negative plays backwards */
	void SetAnimationRate(float Rate) { AnimRate = FMath::Clamp(Rate, -10.f, 10.f); }
	float GetAnimationRate() const { return AnimRate; }
	float GetAnimationLength() const;
	/** The body's correctives (RigLogic on the body's DNA); off: the helper joints stay as the clip leaves them */
	static bool AreCorrectivesOn();
	/** Turntable: the MetaHuman turns about its vertical axis (degrees per second; 0 stops and faces the front again) */
	void SetTurntable(float DegreesPerSecond);
	float GetTurntable() const { return TurntableSpeed; }
	/** Rig and animation numbers for the test lines */
	void LogRigStats(const FString& Tag) const;
	/** World-space boxes of the head (the face's head mesh as evaluated) and of the whole MetaHuman in its A pose */
	FBox GetHeadBounds() const;
	FBox GetBodyBounds() const;
	/** The middle of the two eyeballs, A pose */
	FVector GetEyesCenter() const;
	/** A LOD0 mesh of the face DNA as committed (A pose), world space; invalid before the face is ready */
	FBox GetDnaMeshBounds(int32 DnaMesh) const;
private:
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
		PresetKey = Key;
		PresetFaceRevision = FaceRevision;
	}

	// -------------------------------------------------------------------------------------------------------------
	// Hair and wardrobe (MwhLiveWardrobe.cpp)

	const UMwhGroomLibrary* GetGroomLibrary() const { return GroomLibrary; }
	const UMwhOutfitLibrary* GetOutfitLibrary() const { return OutfitLibrary; }
	/** What the MetaHuman wears and the instance values the panels changed */
	const FMwhWardrobeSettings& GetWardrobe() const { return Wardrobe; }
	/** A whole wardrobe (a preset's): every slot and the outfit, their values */
	void SetWardrobe(const FMwhWardrobeSettings& Settings);
	/** Puts a groom on (an empty name takes the slot's groom off); it is fetched the first time it is worn */
	void SetGroom(EMwhGroomSlot Slot, const FString& Item);
	/** Puts an outfit on (empty: none); its size for this body is fetched the first time it is worn */
	void SetOutfit(const FString& Item);
	/** The outfit size to wear (empty: the size the Creator picks for the body) */
	void SetOutfitSize(const FString& Size);
	/** The Creator's "Always Use Hair Cards" */
	void SetAlwaysUseHairCards(bool bCards);
	/** A worn item's instance value (Slot: EMwhGroomSlot, or INDEX_NONE for the outfit) */
	void SetWornParam(int32 Slot, const FMwhParamValue& Value);
	/** The value a worn item shows (its instance value, else its material's); false if the item has no such parameter */
	bool GetWornParam(int32 Slot, FName Name, FMwhParamValue& Out) const;
	/** The worn item's parameter table (null: nothing worn there, or not loaded yet) */
	const FMwhParamTable* GetWornParamTable(int32 Slot) const;
	/** The outfit asked for (its asset once loaded), for its colour looks (null: none worn, or not loaded yet) */
	const UMwhOutfit* GetWornOutfit() const { return WornOutfit; }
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
	bool CanRetryWardrobe() const { return !!WardrobeRetry && !GetWardrobeError().IsEmpty(); }
	void RetryWardrobe();
	/** A new pick: the message and Retry of an earlier failure go */
	void ClearWardrobeFailure();
	/** A preset picked over before it was complete: the fetches of its grooms and outfit that are still on their way are let go (their
	 *  downloads stop; what is shown stays). The next preset's wardrobe then starts on a free link. Returns how many were let go */
	int32 LetGoWardrobeFetches();
	/**
	 * S0, the web: fetches the body's files in the background (the lowest priority, nothing loaded or shown), so the first preset or
	 * outfit after the start does not wait for its 100 MB. Once the first view is complete; natively nothing
	 */
	void WarmBody();
	/** The outfit size worn now ("" without an outfit) and the sizes the worn outfit has */
	FString GetOutfitSizeName() const;
	TArray<FString> GetOutfitSizeNames() const;
	/** The outfit fit is running (after a body or face commit), and for how long */
	bool IsOutfitFitting() const { return bOutfitFitRunning || bOutfitFitWanted; }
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
	/** The fitted outfit's LOD0 (Saved/MwhDumps/<name>.bin: positions; <name>_weights.bin: the skin weights the GPU skins
	 *  it with, bones as int32 and weights as uint8 per influence; <name>_posed.bin: the positions skinned on the CPU with the
	 *  body's current pose) and the body's LOD0 positions (<name>_body.bin) */
	void DumpOutfit(const FString& Name) const;
	/** The body skeleton's bones in the reference pose the body is bound in (component space) and their skinning matrices in the pose shown now */
	bool BodySkinMatrices(TArray<FMatrix44f>& OutRef, TArray<FMatrix44f>& OutSkin) const;
	/** The bake of the poses a legacy garment's weights are fitted to (mwh.outfitposes add <name> in each pose, then save): the body's bones as they are posed now, their
	 *  correctives in, added to the set; SaveOutfitPoses writes the set to Content/MwhRig/OutfitPoses.bin (MwhOutfitFit::FBakedPoses) */
	void AddOutfitPose(const FString& Name);
	bool SaveOutfitPoses();
	static FString OutfitPosesFile();
	/** Test lines: the outfit and the body skinned on the CPU in the pose shown now (both as the GPU skins them), and how the
	 *  outfit sits on the body: its LOD0 vertices more than 0.5 / 1 / 2 cm inside the body, the deepest, and its edges
	 *  stretched past 1.5 and 2 times their length in the fitted A pose, the most stretched */
	void CheckOutfit(const FString& Tag) const;

	/** True while an edit is queued, running, or its buffers are not written yet */
	bool IsBusy() const;
	/** The face was drawn on screen in the last frames (the renderer skips a mesh whose shaders are not ready yet: a first view or a
	 *  frozen frame taken before then shows no face) */
	bool IsFaceOnScreen() const;
	/** True while a request is queued or running or an upload is not done (a held drag can be settled) */
	bool HasWorkInFlight() const { return bTaskRunning || !Pending.IsEmpty() || UploadsInFlight > 0; }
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
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;
	virtual void Tick(float DeltaSeconds) override;

private:
	void Fail(const FString& Why);
	void Enqueue(FMwhLiveRequest&& Request);
	void Enqueue(FMwhFaceRequest&& Request);
	void EnqueueBody(FMwhBodyRequest&& Request);
	void LaunchNext();
	void ApplyUpdate(const TSharedPtr<FMwhFaceUpdate>& Update, const TSharedPtr<FMwhBodyUpdate>& BodyUpdate, EMwhFaceOp Op);
	/** Starts timing an edit on Gizmo (a drag, a blend, or a one-shot edit's INDEX_NONE) */
	void StartEditTiming(int32 Gizmo);
	/** Starts timing a one-shot face edit (randomize, reset, landmarks, neck); false, nothing started, while the face is not ready, a
	 *  drag runs or another timed edit is under way */
	bool BeginTimedEdit();
	void FinishEdit(EMwhFaceOp Op);

	// the body (MwhLiveBody.cpp)
	/** The body kit's package load (after the browser's prefetch of the body's files and kit, if any) */
	void StartBodyKitLoad();
	/** The body's prefetch: its progress, its end (the kit loads then) or its failure (the body fails, with a retry on the next use) */
	void TickBodyPrefetch();
	void OnBodyKitLoaded();
	void StartBodyModel();
	void OnBodyModelReady(const TArray<FString>& Report, bool bOk, const FString& Error);
	void ApplyBodyState(const FMwhBodyUpdate& Update);
	void ApplyBodySkinWeights(const FMwhBodyUpdate& Update);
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
	void OnModelCommitted(bool bBody);

	// hair and wardrobe (MwhLiveWardrobe.cpp)
	void InitWardrobe();
	void TickWardrobe();
	void LoadGroom(int32 Slot);
	/** In the browser: the item's bytes fetched ahead of its package load (MwhWebPrefetch); false when there is nothing to
	 *  prefetch (natively, the stock data worker, or the item is in memory): the package load starts at once */
	bool StartGroomPrefetch(int32 Slot, const FMwhGroomItem& Def);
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
	/** On a committed face or body: the grooms are bound again, the outfit fitted again, the simulated grooms restarted on it */
	void OnWardrobeCommit(bool bBody);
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
	void OnOutfitSizeLoaded(int32 Size);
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
	void UpdateOutfitCorrectives();
	/** A LOD of the fitted outfit with the blend of now added (the fitted shape alone without correctives; empty for a LOD it has no fit of) */
	void CorrectedOutfitLod(int32 Lod, TArray<FVector3f>& Out) const;
	/** The fitted size on the outfit component (mesh, reference pose, materials) when it is not the one shown yet */
	void ShowFittedOutfitMesh();
	/** The outfit shown or hidden: hidden while the body is dragged and until its textures are in */
	void UpdateOutfitVisibility();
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
	/** The baked poses on the body as it is now (read once from Content/MwhRig/OutfitPoses.bin), with the arms as the limbs; none without the file */
	TSharedPtr<const MwhOutfitFit::FPoseSet> MakeOutfitPoseSet();
	/** Per LOD of the outfit mesh being fitted: the bones each vertex's render section skins with, as the body's bones */
	TSharedPtr<const TArray<struct FMwhOutfitSectionBones>> MakeOutfitSectionBones() const;
	/** The outfit's LOD0 and the body's LOD0 as the GPU skins them in the pose shown now (empty if either is missing) */
	bool SkinOutfitAndBodyLod0(TArray<FVector3f>& OutOutfit, TArray<FVector3f>& OutBody) const;
	void SetWardrobeError(const FString& Text, TFunction<void()> Retry = nullptr);

	// secondary motion (MwhLiveSecondary.cpp)
	/** The body's first evaluation: the secondary motion takes the body (its tissue starts on the next frame) */
	void AttachSecondary();
	/** The body's LOD0 was written (positions, reference pose or skin weights); bCommitted: the shape is final for now */
	void OnBodyRestChanged(bool bCommitted);
	/** Each frame: the hair's colliders after a committed body shape or a worn garment's new fit, a reach's progress */
	void TickSecondary(float DeltaSeconds);
	/** The body's colliders to every simulated groom: those the hair meets, grown where the worn garment covers them */
	void UpdateHairCapsules();
	/** How far the worn garment, as fitted, stands off each body collider it covers (cm by collider: the hair lies on it) */
	void UpdateGarmentGrowth();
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
	/** The worn garment's cloth held closer to its skinned pose (mwh.Cloth.*): its max distances shaped from the built ones, its animation drive */
	void ShapeClothAsset(class UClothingAssetCommon& Asset, struct FClothPhysicalMeshData& Physical);
	/** The playback's secondary part: the limb fix's data and a reach's goal (TickAnimation) */
	void FillSecondaryPlayback(struct FMwhPlayback& Playback);

	UPROPERTY(Transient)
	TObjectPtr<UMwhSecFleshAsset> FleshAsset;
	/** The collider version given to the grooms (UMwhSecondaryComponent::GetCapsuleVersion), and whether they are to be given again */
	uint32 HairCapsuleVersion = MAX_uint32;
	bool bHairCapsulesDirty = true;
	bool bHairCapsulesGiven = false;
	/** The wind of a run that plays in place (the clips the Creator does not have: Run) as the simulated grooms feel it, 0..1 of mwh.Hair.RunWind */
	void UpdateHairWind(float DeltaSeconds);
	float HairWindAmount = 0.f;
	/** The worn garment's cloth blended to its skinned result while the arms are raised (mwh.Cloth.SkinnedArmsUp) */
	void UpdateClothBlend();
	/** The body's hidden-face cull opened while an upper arm is raised (from 60 to 100 degrees from straight down): the armhole of a legacy garment opens with the arm, and
	 *  the skin the map culled under the sleeve would show the page behind it. HiddenFaceCullShown: the cull value the skin has now (-1: not set) */
	void UpdateHiddenFaceCull();
	float HiddenFaceCullShown = -1.f;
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
	 *  theirs or the face's skin changed (HairCapsuleCVarSerial, HairCapsuleFaceSerial: what it was made for) */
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
	/** The same per skin point the hair meets as spheres (Secondary->GetSkinPoints, mwh.Hair.SkinSpheres): how far the worn garment stands off the skin there (cm) */
	TArray<float> HairSkinGrowth;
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
	/** The hop sent through PushLiveBodyPose (mwh.Hop.ThroughLive): its last key sent */
	int64 HopLiveKey = -1;
	float HopHeight = 0.f, HopAir = 0.5f, HopCrouch = 0.f, HopLiftNow = 0.f;
	int32 HopBone = 1;
	float EvaluateHop(double Seconds) const;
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
	/** Per clothing asset of a worn size, its max distances as cooked (ApplyOutfitCloth shapes the asset's own, from these, each time) */
	TMap<TWeakObjectPtr<class UClothingAssetCommon>, TArray<float>> ClothMaxDistanceCache;
	/** The last fit's simulation meshes (per clothing asset of OutfitMesh: positions and skin weights), not yet applied */
	TSharedPtr<struct FMwhOutfitClothFit> PendingOutfitCloth;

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
	EStatus Status = EStatus::Loading;
	FString StatusText;
	double LoadStart = 0.0;

	// One task at a time; consecutive drag updates collapse into the newest
	TArray<FMwhLiveRequest> Pending;
	bool bTaskRunning = false;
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
	/** Sends a DragUpdate or DragEnd with the last position, turn and gain */
	void SendDrag(EMwhFaceOp Op);
	FMwhFaceLook Look;
	/** The geometry part of the look the model has (what SetLook compares against) */
	FMwhFaceLook ModelLook;
	bool bModelLookApplied = false;
	void ApplyLookGeometry(bool bAll);
	TArray<FVector> GizmoWorld;
	TArray<FVector> LandmarkWorld;
	/** The LOD0 triangles RaycastMeshes tests, read from the meshes' index buffers the first time */
	mutable TArray<uint32> PickFaceIndices;
	mutable TArray<uint32> PickBodyIndices;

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
	TArray<FMwhBodyConstraint> BodyConstraints;
	int32 BodyType = INDEX_NONE;
	float BodyGlobalDelta = 1.f;
	TArray<FVector> BodyGizmoWorld;
	TArray<TArray<FVector>> BodyContoursWorld;
	TArray<FString> BodyGizmoNames;
	bool bBodyConstraintDrag = false;
	bool bBodyBlending = false;
	TArray<float> LastBodyBlendWeights;
	TArray<float> LastBodyTargets;
	TArray<bool> LastBodyActive;
	/** The face's bones that are body bones: face bone -> body bone (the rest keep the face's cooked local pose) */
	TArray<int32> FaceToBodyBone;
	TArray<FTransform> BodyRefPose;
	/** The body vertex each body handle sits on (the nearest to it in the body's own space), looked for again when a handle has moved:
	 *  GetPosedGizmoWorldPositions moves the handle with that vertex's skin weights */
	mutable TArray<int32> BodyGizmoVertex;
	mutable TArray<FVector> BodyGizmoVertexAt;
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
	/** What a preset and a document share: the look, the wardrobe, the face edit and the body (bPreset: the preset's rules for the underwear and the outfit) */
	void ApplyCharacter(const FMwhFaceLook& InLook, const FMwhWardrobeSettings& Worn, bool bWardrobeValid, const TArray<uint8>& FaceState,
		const TArray<uint8>& BodyState, bool bPreset);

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
	/** A rig was asked for before the body was there: it starts once the body is ready */
	bool bRigWanted = false;
	FString RigDumpTag;
	FString RigReferenceDna;
	bool bRigMorph = false;
	FString PresetKey;
	int32 PresetFaceRevision = -1;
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
	/** Commits of face and body (a rig remembers the ones it was made from) */
	int32 FaceRevision = 0;
	int32 BodyRevision = 0;
	int32 RiggedFaceRevision = -1;
	int32 RiggedBodyRevision = -1;
	int32 RiggedFaceRevisionPending = -1;
	int32 RiggedBodyRevisionPending = -1;
	int32 PredictedFaceRevision = -1;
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
	double AnimTime = 0.0;
	bool bAnimPaused = false;
	float AnimRate = 1.f;
	bool bHoldAtPeak = false;
	float TurntableSpeed = 0.f;
	float TurntableYaw = 0.f;
	TArray<double> AnimFrameMs;

	// Hair and wardrobe
	UPROPERTY(Transient)
	TObjectPtr<UMwhGroomLibrary> GroomLibrary;

	UPROPERTY(Transient)
	TObjectPtr<UMwhOutfitLibrary> OutfitLibrary;

	/** The outfit being worn: picked, fetched and fitted (its size's mesh OutfitMesh); and the one the component shows (they
	 *  differ while another outfit or size is fetched and fitted: the one shown stays until the new one is fitted) */
	UPROPERTY(Transient)
	TObjectPtr<UMwhOutfit> WornOutfit;

	UPROPERTY(Transient)
	TObjectPtr<USkeletalMesh> OutfitMesh;

	UPROPERTY(Transient)
	TObjectPtr<UMwhOutfit> ShownOutfit;

	/** The worn size: its mesh and its RBF; and the size a running fit reads */
	UPROPERTY(Transient)
	TObjectPtr<UMwhOutfitSizeData> WornSizeData;

	UPROPERTY(Transient)
	TObjectPtr<UMwhOutfitSizeData> FittingSizeData;

	/** The worn outfit's hidden-face maps, held while it is worn (a map the skin let go of while the outfit was hidden for a drag
	 *  was collected, and the next size brought it back as a new texture the skin was never given) */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UTexture2D>> HeldHiddenFaceMaps;

	/** The body hidden-face map of the outfit on screen: its size's own (a legacy garment's), else the outfit's. Set when the size is shown */
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> ShownBodyHiddenFaces;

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
		FString BakedShown;
		/** The baked texture kept at full resolution while the face shows it, and since when it is waited for (negative: in) */
		TWeakObjectPtr<UTexture2D> BakedForced;
		double BakedWaitSince = -1.0;
		/** Since when the shown groom's simulation is waited for (negative: running, or none needed): the sign stays up
		 *  meanwhile (natively in an editor build Epic's solver compiles first; until then the hair does not follow the face) */
		double SimWaitSince = -1.0;
	};
	TArray<FGroomSlotState> GroomSlots;
	/** Items loaded in this visit, and items whose last load failed (the tiles' badges): per groom slot, then the outfits', by name whatever its case */
	TSet<FString> FetchedItems[MwhWardrobe::NumGroomSlots + 1];
	TSet<FString> FailedItems[MwhWardrobe::NumGroomSlots + 1];
	/** The preview visibility switches, and the Clay material shown for a body drag */
	bool bGroomsHidden = false;
	bool bOutfitHidden = false;
	bool bClayForDrag = false;
	bool bClayPreview = false;
	bool bTopologyPreview = false;
	/** The outfit or size load in flight had to fetch (only a fetch shows the loading sign; a size in memory is a refit) */
	bool bOutfitFetching = false;
	TSharedPtr<FStreamableHandle> OutfitLoad;
	/** The outfit (or size) fetched now; the outfit wanted while another fetch runs waits for it (bOutfitPickQueued) */
	FString OutfitLoading;
	bool bOutfitPickQueued = false;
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
	/** Since when the fitted outfit waits for its textures (negative: not waiting), and whether a body drag hides it */
	double OutfitTexturesSince = -1.0;
	/** The texture that wait was still waiting for last (the log's line when it ends) */
	FString OutfitTextureLastPending;
	bool bOutfitHeldForDrag = false;
	/** The worn size's last fit is uploaded (its weights wait in PendingOutfitWeights until it is on the component), and a fit
	 *  of the outfit on screen has been shown */
	bool bOutfitFitReady = false;
	bool bOutfitFitShown = false;
	TArray<TArray<FSkelMeshSkinWeightInfo>> PendingOutfitWeights;
	/** The hidden-face maps the skin has now (set again only on a change) */
	bool bHiddenFacesApplied = false;
	TWeakObjectPtr<UMwhOutfit> HiddenFacesOutfit;
	/** The maps the skin was given (set again when the outfit's maps are other objects than these) */
	TWeakObjectPtr<UTexture> HiddenFacesBodyMap;
	TWeakObjectPtr<UTexture> HiddenFacesHeadMap;
	double OutfitFitStartedAt = 0.0;
	FString WardrobeError;
	double WardrobeErrorAt = 0.0;
	/** What the Retry does for the failure WardrobeError names (null: nothing to retry) */
	TFunction<void()> WardrobeRetry;
	/** The body's background fetch (WarmBody; 0: none) */
	int32 BodyWarm = 0;
	/** The surface the outfit's skin weights come from, read once: the body's LOD0 triangles, the face's merged LOD (its
	 *  triangles and weights in the body's bones) */
	TArray<uint32> BodyIndicesLod0;
	int32 FaceMergedLod = INDEX_NONE;
	TArray<uint32> FaceIndicesMerged;
	TArray<MwhOutfitFit::FWeights> FaceWeightsMerged;
	/** The outfit's LOD0 skin weights as the GPU skins it (dumps) */
	TArray<FSkelMeshSkinWeightInfo> OutfitWeightsLod0;
	/** Per LOD, per triangle of the fitted size: the pieces mwh.Outfit.HideUv hides (bit 7: always; bit L: while limb L is raised) */
	TArray<TArray<uint8>> OutfitHiddenSides;
	TWeakObjectPtr<USkeletalMesh> OutfitTrimMesh;
	uint8 OutfitTrimShown = 0;
	bool bOutfitTrimDirty = false;
	/** The arms raised past the angle the pieces of mwh.Outfit.HideUv that end in @up are hidden from, in the last tick (bit L: limb L, 0 left, 1 right) */
	uint8 OutfitArmsUp = 0;
	/** The pose correctives: the task that makes a fit's, a fit that waits for it, and the ones of the fit whose shape is in the size mesh's buffers (none until they are made) */
	UE::Tasks::TTask<TSharedPtr<struct FMwhOutfitCorrectiveResult>> OutfitCorrectiveTask;
	bool bOutfitCorrectiveRunning = false;
	TSharedPtr<const struct FMwhOutfitFitResult> OutfitCorrectiveWanted;
	TSharedPtr<const TArray<TArray<FSkelMeshSkinWeightInfo>>> OutfitCorrectiveWantedWeights;
	/** The fit whose correctives wait for its weights to be on the mesh (ApplyOutfitWeights: they are made from the weights as the GPU has them) */
	TSharedPtr<const struct FMwhOutfitFitResult> OutfitCorrectiveFit;
	TSharedPtr<const struct FMwhOutfitCorrectiveResult> OutfitCorrectives;
	/** Per limb of the correctives: the body's bones it is read from (the trunk it hangs from, its root and next joints) and the trunk's inverse reference matrix */
	struct FOutfitLimbJoints
	{
		int32 Trunk = INDEX_NONE;
		int32 Root = INDEX_NONE;
		int32 Next = INDEX_NONE;
		FMatrix TrunkReferenceInverse = FMatrix::Identity;
	};
	TArray<FOutfitLimbJoints> OutfitLimbJoints;
	/** [Limb][Pose]: the key poses' weights now (the blend), and per LOD what its position buffer holds: the fitted shape, the blend, or a blend from before */
	TArray<TArray<float>> OutfitCorrectiveWeights;
	/** The weights the tick makes (UpdateOutfitCorrectives), in the arrays of the weights before */
	TArray<TArray<float>> OutfitCorrectiveScratch;
	enum : uint8 { LodHoldsFit = 0, LodHoldsBlend = 1, LodHoldsOldBlend = 2 };
	TArray<uint8> OutfitCorrectedLods;
	/** World time the first fit of a pick was shown (its first frame on screen comes after); negative once measured */
	double OutfitShownWorldTime = -1.0;
	double OutfitLoadMs = 0.0;
	double OutfitFirstFrameMs = -1.0;
	int32 OutfitSize = INDEX_NONE;
	int32 OutfitSizeLoading = INDEX_NONE;
	/** The outfit mesh's cooked buffers (the fit always starts from them) */
	TSharedPtr<const TArray<FMwhFaceLodLayout>> OutfitRest;
	/** Each outfit size mesh's cooked buffers, read the first time it is worn: a fit writes the mesh's own buffers (its CPU
	 *  copy too, which re-creates the GPU ones), so a size worn again must not read its rest shape from them */
	TMap<TWeakObjectPtr<USkeletalMesh>, TSharedPtr<const TArray<FMwhFaceLodLayout>>> OutfitRestCache;
	/** The worn size's surface (welded vertices and neighbours) for relaxing its transferred skin weights; per mesh, built once */
	TSharedPtr<const MwhOutfitFit::FTopology> OutfitTopology;
	/** The baked poses (MakeOutfitPoseSet), and a bake in progress (AddOutfitPose) */
	TSharedPtr<const MwhOutfitFit::FBakedPoses> OutfitPoses;
	bool bOutfitPosesRead = false;
	MwhOutfitFit::FBakedPoses OutfitPoseBake;
	TMap<TWeakObjectPtr<USkeletalMesh>, TSharedPtr<const MwhOutfitFit::FTopology>> OutfitTopologyCache;
	/** Each outfit size mesh's own authored skin weights (per LOD, per vertex, the body mesh's bones by name), read the first time it is
	 *  fitted (null: the mesh keeps no CPU copy of them): the fit blends them with the transferred ones (MwhOutfitFit::BlendWeights) */
	TMap<TWeakObjectPtr<USkeletalMesh>, TSharedPtr<const TArray<TArray<MwhOutfitFit::FWeights>>>> OutfitOwnWeightsCache;
	TSharedPtr<const TArray<TArray<MwhOutfitFit::FWeights>>> GetOutfitOwnWeights();
	/** The face's render positions per LOD and the body's LOD0 as last written (where the RBF samples are read) */
	TArray<TArray<FVector3f>> FaceLods;
	TArray<FVector3f> BodyLod0;
	/** The fitted outfit's LOD0 positions (dumps, the hair's and the limb fix's garment standoffs), and a count of the fits that set them */
	TArray<FVector3f> OutfitLod0;
	int32 OutfitLod0Serial = 0;
	/** Whether the body's skin weights were transferred in the last fit, and how many vertices it relaxed */
	bool bOutfitWeightsTransferred = false;
	int32 OutfitRelaxed = 0;
	UE::Tasks::TTask<TSharedPtr<struct FMwhOutfitFitResult>> OutfitFitTask;
	bool bOutfitFitRunning = false;
	bool bOutfitFitWanted = false;
	/** An outfit picked before the body was there: its size is chosen once the body is */
	bool bOutfitPickWanted = false;
	int32 OutfitFitSerial = 0;
	TArray<double> OutfitFitMs;
	TArray<double> RebindMs;
};

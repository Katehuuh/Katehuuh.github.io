#include "MwhLiveFace.h"

#include "Components/SkeletalMeshComponent.h"
#include "DNAReader.h"
#include "Engine/SkeletalMesh.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Application/SlateUser.h"
#include "GroomComponent.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhBodyAppearance.h"
#include "MwhBodyTypes.h"
#include "MwhCreatorTypes.h"
#include "MwhDnaIO.h"
#include "MwhFaceAppearance.h"
#include "MwhGarmentComponent.h"
#include "MwhGarmentPose.h"
#include "MwhFaceRig.h"
#include "MwhFaceVertexMap.h"
#include "MwhLiveFaceMailbox.h"
#include "MwhMeshBuffers.h"
#include "MwhPage.h"
#include "MwhPerf.h"
#include "MwhRigCheck.h"
#include "MwhSecondaryComponent.h"
#include "MwhWarmRead.h"
#include "RHICommandList.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "RenderingThread.h"
#include "Widgets/SViewport.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhLiveFace, Log, All);

using MwhLive::MaxOf;
using MwhLive::Median;
using MwhLive::MemoryLine;
using MwhLive::Percentile;

namespace
{
	TAutoConsoleVariable<float> CVarSculptSpeed(TEXT("mwh.Sculpt.Speed"), 0.2f,
		TEXT("How far a handle moves per unit of mouse movement in its plane (the Creator's move tool uses 0.2)"));
	TAutoConsoleVariable<bool> CVarSculptSymmetric(TEXT("mwh.Sculpt.Symmetric"), true,
		TEXT("Drags move the mirrored handle as well"));
	TAutoConsoleVariable<bool> CVarForceLod0(TEXT("mwh.Sculpt.ForceLod0WhileDragging"), true,
		TEXT("Show LOD0 while a handle is dragged (only LOD0 is updated until the release)"));
	TAutoConsoleVariable<int32> CVarViewLod0(TEXT("mwh.View.Lod0"), 1,
		TEXT("1 (default): the face and the body, and the clothes with it, are drawn at LOD0 at any distance, as the Creator's viewport does by default (the soft tissue moves "
			"LOD0 only, and the arms are kept out of the trunk by bones a lower one leaves out). 0: by their size on the screen. Read at the start and after each edit"));
	TAutoConsoleVariable<bool> CVarBodySkinWeights(TEXT("mwh.Body.SkinWeights"), true,
		TEXT("A committed body also takes the body model's skin weights (off: the cooked mesh's weights stay)"));
	TAutoConsoleVariable<int32> CVarPoseWithShape(TEXT("mwh.Body.PoseWithShape"), 1,
		TEXT("1: a body or a rig with other joints goes to the meshes before the frame's poses are evaluated, so that its vertices and its joints are seen in the same frame. "
			"0: after them (before): one frame of the new vertices on the old joints at every body update"));
	TAutoConsoleVariable<int32> CVarPoseCheck(TEXT("mwh.Body.PoseCheck"), 0,
		TEXT("1: writes for every body with other joints how far the pose the frame is drawn with is from them (MWH_BODY_POSE late_cm=, a test)"));
	TAutoConsoleVariable<bool> CVarFaceDefaultBody(TEXT("mwh.Face.DefaultBody"), true,
		TEXT("1: the face starts on the default body (DefaultBodyFile: what the face reads of it, written by mwh.facebodydump), so it does not "
			"change when the body itself comes in; 0: it starts without a body (the face takes the body's proportions when the body is built). "
			"Read once, when the face model starts"),
		ECVF_Default);
	// (on since cycle 7, as the Creator's InitializeFromPreset copies a preset's Outfits selection; before that every
	// preset came without its outfit. The default character still does)
	TAutoConsoleVariable<bool> CVarPresetOutfit(TEXT("mwh.Preset.Outfit"), true,
		TEXT("A preset picked also puts on the outfit it was made with, as the Creator does (the 5.9 presets' Default Garment with its values); the character a visitor arrives "
			"with wears the Sports Set alone. 0: no preset puts on a Creator outfit (legacy presets keep their own clothes)"));

	TAutoConsoleVariable<int32> CVarLiveLook(TEXT("mwh.Face.LiveLook"), 1,
		TEXT("A slider or a diagram that changes the face's geometry (teeth, head scale, vertex deltas, face texture) shows its steps at LOD0 while it is held and "
			"commits on release, as the sculpt handles do; 0: every step is a commit of its own (before); 2: every change is such a step, committed after a "
			"quarter of a second without another (tests, which hold no slider)"));

	/** Whether a result changes the joints the meshes are posed with (AMwhLiveFace::ApplyResults) */
	bool MovesJoints(const FMwhLiveFaceMailbox::FResult& Result, const TArray<FTransform>& Pose)
	{
		if (Result.Rig)
		{
			// (one that was stopped changes nothing, and an edit waits behind it)
			return Result.Rig->bOk;
		}
		if (!Result.bBody || !Result.BodyUpdate || Result.BodyUpdate->RefPose.IsEmpty())
		{
			return false;
		}
		const TArray<FTransform>& New = Result.BodyUpdate->RefPose;
		bool bSame = New.Num() == Pose.Num();
		for (int32 Bone = 0; bSame && Bone < New.Num(); ++Bone)
		{
			bSame = Pose[Bone].Equals(New[Bone], 1.e-4f);
		}
		return !bSame;
	}

	/** Whether the pointer holds a control of the interface: a slider's thumb, a diagram's dot (the view's own drags are the viewport's) */
	bool IsPanelControlHeld()
	{
		if (!FSlateApplication::IsInitialized())
		{
			return false;
		}
		FSlateApplication& Slate = FSlateApplication::Get();
		const TSharedPtr<FSlateUser> User = Slate.GetCursorUser();
		const TSharedPtr<SWidget> Captor = User.IsValid() ? User->GetCursorCaptor() : nullptr;
		const TSharedPtr<SWidget> View = Slate.GetGameViewport();
		return Captor.IsValid() && Captor != View && Slate.GetPressedMouseButtons().Contains(EKeys::LeftMouseButton);
	}

	/** Whether a held control's last step still waits for its release (or for the next step) */
	bool IsLookHeld(double Quiet)
	{
		// (a control held still for a second is committed too: a release that the browser never tells must not keep the edit open)
		return CVarLiveLook.GetValueOnGameThread() == 2 ? Quiet < 0.25 : Quiet < 1.0 && IsPanelControlHeld();
	}

	/** What Later changes, over what To already changes */
	void AddEdit(FMwhFaceEdit& To, const FMwhFaceEdit& Later)
	{
		if (Later.bSetEvaluation)
		{
			To.bSetEvaluation = true;
			To.Evaluation = Later.Evaluation;
		}
		if (Later.bSetHighFrequencyVariant)
		{
			To.bSetHighFrequencyVariant = true;
			To.HighFrequencyVariant = Later.HighFrequencyVariant;
		}
		if (Later.bSetEyelashes)
		{
			To.bSetEyelashes = true;
			To.Eyelashes = Later.Eyelashes;
		}
		if (Later.bSetTeeth)
		{
			To.bSetTeeth = true;
			To.Teeth = Later.Teeth;
		}
	}

	/** An import's DNA fit has ended: its callback (taken, so it runs once) hears "" or why it failed */
	void EndImportFit(TFunction<void(const FString&)>& Callback, bool bOk, const FString& Error, const TCHAR* DefaultError)
	{
		TFunction<void(const FString&)> Done = MoveTemp(Callback);
		Callback = nullptr;
		Done(bOk ? FString() : Error.IsEmpty() ? FString(DefaultError) : Error);
	}
}

FString MwhLive::TimingLine(const FMwhEditTimings& T)
{
	const double FrameMedian = Median(T.FrameMs);
	const double FrameP95 = Percentile(T.FrameMs, 0.95);
	return FString::Printf(TEXT("updates=%d eval_med_ms=%.1f build_med_ms=%.1f upload_med_ms=%.2f latency_med_ms=%.1f latency_max_ms=%.1f frames=%d frame_med_ms=%.1f frame_p95_ms=%.1f fps_med=%.1f fps_p5=%.1f"),
		T.Evaluate.Num(), Median(T.Evaluate), Median(T.Build), Median(T.Upload), Median(T.Latency), MaxOf(T.Latency),
		T.FrameMs.Num(), FrameMedian, FrameP95, FrameMedian > 0.0 ? 1000.0 / FrameMedian : 0.0, FrameP95 > 0.0 ? 1000.0 / FrameP95 : 0.0);
}

FString MwhLive::WriteVertexDump(const FString& Name, const TArray<FVector3f>& Vertices)
{
	const FString Path = FPaths::ProjectSavedDir() / TEXT("MwhP2") / (Name + TEXT(".bin"));
	const bool bOk = FFileHelper::SaveArrayToFile(TArrayView<const uint8>(reinterpret_cast<const uint8*>(Vertices.GetData()), Vertices.Num() * sizeof(FVector3f)), *Path);
	return FString::Printf(TEXT("UE_RUN MWH_DUMP name=%s ok=%d floats=%d path=%s"), *Name, bOk ? 1 : 0, Vertices.Num() * 3, *FPaths::ConvertRelativePathToFull(Path));
}

void FMwhEditTimings::Reset()
{
	Evaluate.Reset();
	Build.Reset();
	Upload.Reset();
	Latency.Reset();
	FrameMs.Reset();
}

void FMwhEditTimings::Append(const FMwhEditTimings& Other)
{
	Evaluate.Append(Other.Evaluate);
	Build.Append(Other.Build);
	Upload.Append(Other.Upload);
	Latency.Append(Other.Latency);
	FrameMs.Append(Other.FrameMs);
}

void FMwhBeforePoseTick::ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent)
{
	if (IsValid(Target) && TickType != LEVELTICK_ViewportsOnly)
	{
		Target->BeforePose();
	}
}

AMwhLiveFace::AMwhLiveFace()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup = TG_PrePhysics;
	BeforePoseTick.bCanEverTick = true;
	BeforePoseTick.TickGroup = TG_PrePhysics;
	BeforePoseTick.bHighPriority = true;   // (as the skinned meshes' ticks, which wait for it)

	FaceComponent = CreateDefaultSubobject<USkeletalMeshComponent>(TEXT("Face"));
	RootComponent = FaceComponent;
	Appearance = CreateDefaultSubobject<UMwhFaceAppearance>(TEXT("Appearance"));
	// a sculpted face grows a little past the cooked bounds
	FaceComponent->SetBoundsScale(1.3f);
	// (no physics bodies: the face mesh's physics asset, the Creator's PHYS_Face, is read by the hair solvers as collision shapes)
	FaceComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	FaceComponent->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;

	// the body: no mesh until its first use; the face follows its pose once it is there
	BodyComponent = CreateDefaultSubobject<USkeletalMeshComponent>(TEXT("Body"));
	BodyComponent->SetupAttachment(FaceComponent);
	// (bounds: the body mesh asset's, refitted to each new body: FitBodyBounds)
	BodyComponent->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
	BodyComponent->SetVisibility(false);
	BodyAppearance = CreateDefaultSubobject<UMwhBodyAppearance>(TEXT("BodyAppearance"));

	// the Creator's six groom components (its preview actor's), on the face; the outfit on the body
	for (int32 Slot = 0; Slot < MwhWardrobe::NumGroomSlots; ++Slot)
	{
		UGroomComponent* Groom = CreateDefaultSubobject<UGroomComponent>(FName(*FString::Printf(TEXT("Groom%s"), MwhWardrobe::SlotName(EMwhGroomSlot(Slot)))));
		Groom->SetupAttachment(FaceComponent);
		Groom->SetVisibility(false);
		GroomComponents.Add(Groom);
	}
	// a garment component per layer (a top, a bottom, shoes: Docs/CYCLE6.md, "Wardrobe and cloth"); the top's keeps the name of the one outfit before
	for (int32 Layer = 0; Layer < MwhWardrobe::NumOutfitLayers; ++Layer)
	{
		USkeletalMeshComponent* Outfit = CreateDefaultSubobject<UMwhGarmentComponent>(Layer == 0 ? FName(TEXT("Outfit")) : FName(*FString::Printf(TEXT("Outfit%d"), Layer)));
		Outfit->SetupAttachment(BodyComponent);
		Outfit->SetVisibility(false);
		Outfit->bUseBoundsFromLeaderPoseComponent = true;
		Outfit->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
		OutfitComponents.Add(Outfit);
		OutfitLayers[Layer].Index = Layer;
		OutfitLayers[Layer].OutfitComponent = Outfit;
	}
	GarmentPose = CreateDefaultSubobject<UMwhGarmentPoseComponent>(TEXT("GarmentPose"));
	GarmentPose->SetupAttachment(BodyComponent);
	// secondary motion of the body (MwhLiveSecondary.cpp): it takes the body at its first evaluation
	Secondary = CreateDefaultSubobject<UMwhSecondaryComponent>(TEXT("Secondary"));

	FaceMeshPath = FSoftObjectPath(TEXT("/Game/MetaWebHuman/Face/SKM_MwhFace.SKM_MwhFace"));
	VertexMapPath = FSoftObjectPath(TEXT("/Game/MetaWebHuman/Face/DA_MwhFaceMap.DA_MwhFaceMap"));
	IdentityTemplateDir = TEXT("Plugins/MetaHuman/MetaHumanCharacter/Content/Face/IdentityTemplate");
	FaceDnaFile = TEXT("Plugins/MetaHuman/MetaHumanCoreTechLib/Content/ArchetypeDNA/SKM_Face.dna");
	BodyDnaFile = TEXT("Plugins/MetaHuman/MetaHumanCoreTechLib/Content/ArchetypeDNA/SKM_Body.dna");
	BodyKitPath = FSoftObjectPath(TEXT("/Game/MetaWebHuman/Body/DA_MwhBodyKit.DA_MwhBodyKit"));
	FleshAssetPath = FSoftObjectPath(TEXT("/Game/MetaWebHuman/Body/FA_MwhBody.FA_MwhBody"));
	BodyTemplateDir = TEXT("Plugins/MetaHuman/MetaHumanCharacter/Content/Body/IdentityTemplate");
	FixedBodiesDir = TEXT("Plugins/MetaHuman/MetaHumanCharacter/Content/Optional/Body/FixedCompatibility");
	RigModelDir = TEXT("MwhRig/Model");
	BodyArchetypeDnaFile = TEXT("MwhRig/body_archetype.dna");
	DefaultBodyFile = TEXT("MwhRig/face_default_body.bin");
	AnimLibraryPath = FSoftObjectPath(TEXT("/Game/MetaWebHuman/Animation/DA_MwhAnimLibrary.DA_MwhAnimLibrary"));
	GroomLibraryPath = FSoftObjectPath(TEXT("/Game/MetaWebHuman/Wardrobe/DA_MwhGroomLibrary.DA_MwhGroomLibrary"));
	OutfitLibraryPath = FSoftObjectPath(TEXT("/Game/MetaWebHuman/Wardrobe/DA_MwhOutfitLibrary.DA_MwhOutfitLibrary"));
}

double AMwhLiveFace::GetLoadingSeconds() const
{
	return FPlatformTime::Seconds() - LoadStart;
}

FVector AMwhLiveFace::GetFaceCenter() const
{
	if (!GizmoLocal.IsEmpty())
	{
		FBox Box(ForceInit);
		for (const FVector& P : GetGizmoWorldPositions())
		{
			if (!P.IsNearlyZero())
			{
				Box += P;
			}
		}
		if (Box.IsValid)
		{
			return Box.GetCenter();
		}
	}
	return FaceComponent->Bounds.Origin;
}

TArray<FVector> AMwhLiveFace::PointsToWorld(const TArray<FVector>& Local, const FTransform& ToWorld)
{
	TArray<FVector> World;
	World.Reserve(Local.Num());
	for (const FVector& P : Local)
	{
		World.Add(P.IsZero() ? FVector::ZeroVector : ToWorld.TransformPosition(P));
	}
	return World;
}

TArray<FVector> AMwhLiveFace::GetGizmoWorldPositions() const
{
	return PointsToWorld(GizmoLocal, GetFaceTransform());
}

TArray<FVector> AMwhLiveFace::GetLandmarkWorldPositions() const
{
	return PointsToWorld(LandmarkLocal, GetFaceTransform());
}

void AMwhLiveFace::Fail(const FString& Why)
{
	Status = EStatus::Failed;
	StatusText = Why;
	UE_LOGF(LogMwhLiveFace, Error, "UE_RUN MWH_FAILED %ls", *Why);
}

void AMwhLiveFace::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);
	AMwhLiveFace* Self = CastChecked<AMwhLiveFace>(InThis);
	for (FMwhOutfitLayer& L : Self->OutfitLayers)
	{
		Collector.AddReferencedObject(L.WornOutfit, Self);
		Collector.AddReferencedObject(L.NextOutfit, Self);
		Collector.AddReferencedObject(L.OutfitMesh, Self);
		Collector.AddReferencedObject(L.ShownOutfit, Self);
		Collector.AddReferencedObject(L.WornSizeData, Self);
		Collector.AddReferencedObject(L.FittingSizeData, Self);
		Collector.AddReferencedObject(L.FittingMesh, Self);
		Collector.AddReferencedObject(L.ClothMesh, Self);
		Collector.AddReferencedObject(L.ClothOutfit, Self);
		Collector.AddReferencedObject(L.ReadingMesh, Self);
		Collector.AddReferencedObject(L.ShownBodyHiddenFaces, Self);
	}
	for (FPreparedRead& Read : Self->PreparedReads)
	{
		Collector.AddReferencedObject(Read.Mesh, Self);
	}
}

int32 AMwhLiveFace::RestingLod()
{
	// (1 is LOD0, 0 the engine's own choice)
	return CVarViewLod0.GetValueOnGameThread() != 0 ? 1 : 0;
}

void AMwhLiveFace::BeginPlay()
{
	Super::BeginPlay();
	LoadStart = FPlatformTime::Seconds();
	// (where it was placed: what it wears may raise it from there, UpdateFloorLift)
	BaseActorLocation = GetActorLocation();
	GarmentPose->SetBody(BodyComponent);
	// (after this actor's tick, which may set the body's pose)
	GarmentPose->AddTickPrerequisiteActor(this);
	GarmentPose->GetMoves = [this](float DeltaTime, TArray<FMwhGarmentBoneMove>& Out) { GetGarmentMoves(DeltaTime, Out); };
	Mailbox = MakeShared<FMwhLiveFaceMailbox>();
	// (before the frame's poses: new joints and the vertices that go with them, ApplyResults)
	BeforePoseTick.Target = this;
	BeforePoseTick.RegisterTickFunction(GetLevel());
	BodyComponent->PrimaryComponentTick.AddPrerequisite(this, BeforePoseTick);
	FaceComponent->PrimaryComponentTick.AddPrerequisite(this, BeforePoseTick);
	StatusText = TEXT("Loading the MetaHuman face model");

	FaceMesh = Cast<USkeletalMesh>(FaceMeshPath.TryLoad());
	VertexMap = Cast<UMwhFaceVertexMap>(VertexMapPath.TryLoad());
	if (!FaceMesh || !VertexMap)
	{
		Fail(FString::Printf(TEXT("missing content: face mesh %s, vertex map %s"), FaceMesh ? TEXT("ok") : *FaceMeshPath.ToString(),
			VertexMap ? TEXT("ok") : *VertexMapPath.ToString()));
		return;
	}
	// (the lids' and the lips' recomputed tangents need their mask's view before the component draws the mesh)
	MwhMesh::MakeTangentMaskViews(FaceMesh);
	FaceComponent->SetSkeletalMeshAsset(FaceMesh);
	// (with its mesh on: the engine holds a component to no more LODs than its mesh has, none without one)
	FaceComponent->SetForcedLOD(RestingLod());
	// the wardrobe's lists (each groom and outfit loads when it is first worn)
	InitWardrobe();

	// The Creator's preview materials with the default look (a new MetaHuman's: the eyes as the eye materials have them)
	{
		// (nothing of it is fetched until the controller says whether this look is shown at all: StartFaceModel, BeginEarly)
		Appearance->HoldFetches(true);
		FString AppearanceError;
		if (!Appearance->Init(FaceComponent, Look, /*bEyesFromMaterials*/ true, AppearanceError))
		{
			UE_LOGF(LogMwhLiveFace, Error, "MWH appearance: %ls", *AppearanceError);
		}
		else if (!AppearanceError.IsEmpty())
		{
			UE_LOGF(LogMwhLiveFace, Warning, "MWH appearance: %ls", *AppearanceError);
		}
		Look = Appearance->GetLook();
		// (what the character wears on the skin: the Sports Set a new character wears, InitWardrobe)
		RefreshUnderwear();
	}

	// The cooked buffers the model starts from (CPU copies: the mesh's LODs allow CPU access)
	TArray<FMwhFaceLodLayout>& Layouts = FaceLayouts;
	FString LayoutError;
	if (!MwhMesh::ReadLayouts(FaceMesh, Layouts, LayoutError))
	{
		Fail(TEXT("face: ") + LayoutError);
		return;
	}
	for (int32 LodIndex = 0; LodIndex < Layouts.Num(); ++LodIndex)
	{
		if (Layouts[LodIndex].NumVertices == 0)
		{
			UE_LOGF(LogMwhLiveFace, Warning, "MWH lod%d has no CPU copy of its vertex buffers: it is not updated", LodIndex);
		}
	}
	Model = MakeShared<FMwhFaceModel>();
	// (the model's start, StartFaceModel: asked for by the controller's first ticks, TickEarly)
}

void AMwhLiveFace::StartFaceModel()
{
	// (asked for too early, before the mesh is there: the actor's own ticks ask again)
	bModelStartLeft = false;
	if (bFaceModelStarted || Status != EStatus::Loading || !Model || FaceLayouts.IsEmpty())
	{
		return;
	}
	bFaceModelStarted = true;
	Appearance->HoldFetches(false);
	const FString Engine = FPaths::EngineDir();
	FMwhFaceModelPaths Paths;
	Paths.TemplateDir = FPaths::ConvertRelativePathToFull(Engine / IdentityTemplateDir);
	Paths.FaceDna = FPaths::ConvertRelativePathToFull(Engine / FaceDnaFile);
	Paths.BodyDna = FPaths::ConvertRelativePathToFull(Engine / BodyDnaFile);
	if (CVarFaceDefaultBody.GetValueOnGameThread() && !DefaultBodyFile.IsEmpty())
	{
		Paths.DefaultBodyFile = FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir() / DefaultBodyFile);
	}
	{
		// (in the order the two models read them; the ones their libraries read in one piece themselves, the DNA files, are not among them)
		const FString& Face = Paths.TemplateDir;
		const FString Body = FPaths::ConvertRelativePathToFull(Engine / BodyTemplateDir);
		MwhWarmRead::Start(TEXT("models"), { Face / TEXT("rig_calibration_models/genecode_local.binary"), Face / TEXT("rig_calibration_models/jaw_open.pca"),
			Face / TEXT("rig_calibration_models/McornerPull_Mstretch_MupperLipRaise_MlowerLipDepress_tgt.pca"), Face / TEXT("rig_calibration_models/geo_and_bindpose.pca"),
			Face / TEXT("teeth_variants.binary"), Face / TEXT("hf_variants.binary"), Face / TEXT("face_lod_generation.binary"), Face / TEXT("asset_generation.binary"),
			Body / TEXT("combined_lod_generation.binary"), Body / TEXT("skin_model.binary") });
	}
	UE_LOGF(LogMwhLiveFace, Display, "MWH face start seconds=%.2f lods=%d lod0_vertices=%d high_precision_tangents=%d %ls", GetLoadingSeconds(), FaceLayouts.Num(),
		FaceLayouts[0].NumVertices, FaceLayouts[0].bHighPrecisionTangents ? 1 : 0, *MemoryLine());

	bTaskRunning = true;
	BusySince = FPlatformTime::Seconds();
	const UMwhFaceVertexMap* Map = VertexMap;
	RunningTask = UE::Tasks::Launch(UE_SOURCE_LOCATION,
		[Model = Model, Mailbox = Mailbox, Paths, Map, Layouts = MoveTemp(FaceLayouts)]() mutable
		{
			FMwhLiveFaceMailbox::FResult Result;
			Result.bInit = true;
			Result.bInitOk = Model->Init(Paths, *Map, MoveTemp(Layouts), Result.Error);
			Result.Report = Model->InitReport();
			if (Result.bInitOk)
			{
				FMwhFaceRequest Refresh;
				Refresh.Op = EMwhFaceOp::Refresh;
				Refresh.IssuedAt = FPlatformTime::Seconds();
				Result.Op = EMwhFaceOp::Refresh;
				Result.Update = Model->Apply(Refresh);
			}
			Mailbox->Push(MoveTemp(Result));
		});
}

void AMwhLiveFace::EndPlay(const EEndPlayReason::Type Reason)
{
	// the tasks hold the models and the mailbox, not the actor; still, do not leave them running past the world
	RunningTask.Wait();
	BodyInitTask.Wait();
	EarlyReadTask.Wait();
	for (FMwhOutfitLayer& L : OutfitLayers)
	{
		if (L.OutfitFitTask.IsValid())
		{
			L.OutfitFitTask.Wait();
		}
	}
	WaitForOutfitCloth(/*bAll*/ true);
	MwhMesh::TickRetiredSkinWeights(/*bAll*/ true);
	for (FPreparedRead& Read : PreparedReads)
	{
		Read.Task.Wait();
	}
	BeforePoseTick.UnRegisterTickFunction();
	Super::EndPlay(Reason);
}

void AMwhLiveFace::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	{
		// a frame that took over half a second (a thread held by a read: the frame stops), in every run's log
		const double Now = FPlatformTime::Seconds();
		if (LastTickAt > 0.0 && Now - LastTickAt > 0.5)
		{
			UE_LOGF(LogMwhLiveFace, Display, "UE_RUN MWH_FRAME_GAP ms=%.0f", (Now - LastTickAt) * 1000.0);
		}
		LastTickAt = Now;
	}
	if (!Mailbox)
	{
		return;
	}
	if (bTimingEdit)
	{
		Current.FrameMs.Add(double(FMwhPerf::Get().LastFrameMs()));
	}
	if (IsBodyEditing())
	{
		BodyCurrent.FrameMs.Add(double(FMwhPerf::Get().LastFrameMs()));
	}
	if (Status == EStatus::Loading)
	{
		LoadingFrameMs.Add(double(FMwhPerf::Get().LastFrameMs()));
	}
	if (BodyStatus == EBodyStatus::Loading)
	{
		BodyLoadingFrameMs.Add(double(FMwhPerf::Get().LastFrameMs()));
		// the body model starts from the face model's identity: once the face is ready
		if (BodyKit && !bBodyModelStarted && Status == EStatus::Ready)
		{
			StartBodyModel();
		}
	}
	// a rig asked for before the body was there starts once the body is on screen
	if (bRigWanted && BodyStatus == EBodyStatus::Ready && bFaceAttached)
	{
		// (the body comes in under a frozen picture of its own: the rig after that)
		if (!LeaveRigForLater())
		{
			StartRigRequest();
		}
	}
	else if (bRigWanted && BodyStatus == EBodyStatus::Failed)
	{
		bRigWanted = false;
		RigStatus = ERigStatus::Failed;
		RigStatusText = TEXT("The rig needs the body, which could not load");
	}
	TickLookStep();
	if (Appearance)
	{
		Appearance->TickSkinSet();
		Appearance->TickOwnMaps();
		if (BodyAppearance)
		{
			BodyAppearance->SetOwnMaps(Appearance->GetOwnMaps(), Appearance->GetOwnMapsSerial());
		}
	}
	TickAnimation(DeltaSeconds);
	TickWardrobe();
	TickEarly();
	UpdateFloorLift();
	TickSecondary(DeltaSeconds);
	ApplyResults(/*bBeforePose*/ false);
	ApplyUploads();
	LaunchNext();
	if (BodyJointsFrame == GFrameCounter && CVarPoseCheck.GetValueOnGameThread() != 0)
	{
		LogPoseCheck();
	}
}

void AMwhLiveFace::LogPoseCheck() const
{
	// the bones a clip leaves where the body has them (it turns them only)
	float Late = 0.f;
	const TCHAR* Worst = TEXT("-");
	const TArray<FTransform> Pose = BodyComponent->GetBoneSpaceTransforms();
	for (const TCHAR* Name : { TEXT("neck_01"), TEXT("neck_02"), TEXT("head"), TEXT("upperarm_l"), TEXT("lowerarm_l"), TEXT("hand_l"), TEXT("thigh_l"), TEXT("calf_l"), TEXT("foot_l") })
	{
		const int32 Bone = BodyComponent->GetBoneIndex(FName(Name));
		if (Pose.IsValidIndex(Bone) && BodyRefPose.IsValidIndex(Bone))
		{
			const float Off = float(FVector::Dist(Pose[Bone].GetTranslation(), BodyRefPose[Bone].GetTranslation()));
			Worst = Off > Late ? Name : Worst;
			Late = FMath::Max(Late, Off);
		}
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_BODY_POSE late_cm=%.3f bone=%s frame=%llu"), Late, Worst, uint64(GFrameCounter)));
}

void AMwhLiveFace::BeforePose()
{
	// (until the body is on screen there is no pose to be in step with)
	if (Mailbox && (HeldResults > 0 || (bFaceAttached && CVarPoseWithShape.GetValueOnGameThread() != 0)))
	{
		ApplyResults(/*bBeforePose*/ true);
		LaunchNext();
	}
}

void AMwhLiveFace::ApplyResults(bool bBeforePose)
{
	TArray<FMwhLiveFaceMailbox::FResult>& Arrived = Mailbox->Arrived;
	{
		TArray<FMwhLiveFaceMailbox::FResult> New;
		TArray<FMwhLiveFaceMailbox::FUpload> NewUploads;
		Mailbox->Take(New, NewUploads);
		Arrived.Append(MoveTemp(New));
		Mailbox->ArrivedUploads.Append(NewUploads);
	}
	int32 Num = Arrived.Num();
	if (!bBeforePose && bFaceAttached && CVarPoseWithShape.GetValueOnGameThread() != 0)
	{
		Num = 0;
		while (Num < Arrived.Num() && !MovesJoints(Arrived[Num], BodyRefPose))
		{
			++Num;
		}
	}
	TArray<FMwhLiveFaceMailbox::FResult> Results;
	Results.Reserve(Num);
	for (int32 Index = 0; Index < Num; ++Index)
	{
		Results.Add(MoveTemp(Arrived[Index]));
	}
	Arrived.RemoveAt(0, Num);
	HeldResults = Arrived.Num();
	bBodyHeld = false;
	for (FMwhLiveFaceMailbox::FResult& Held : Arrived)
	{
		bBodyHeld |= Held.bBody;
		// (a held slider's step: the model may go on with the next one meanwhile. A commit's or a rig's task counts as running until it is applied)
		if (Held.bBody && Held.BodyUpdate && !Held.BodyUpdate->bAllLods && !Held.bSkinWeights && !Held.bMore && !Held.bTaskEnded)
		{
			Held.bTaskEnded = true;
			bTaskRunning = false;
			bBodyTaskRunning = false;
		}
	}
	for (FMwhLiveFaceMailbox::FResult& Result : Results)
	{
		if (Result.bBodyInit)
		{
			OnBodyModelReady(Result.Report, Result.bInitOk, Result.Error);
			continue;
		}
		if (!Result.bMore && !Result.bTaskEnded)
		{
			bTaskRunning = false;
			bBodyTaskRunning = false;
		}
		// (a slider's step that waited for the next frame's poses comes when the model may be at the next request already, whose answer is still to come)
		bBodyAnswerWaits = bBodyAnswerWaits && Result.bTaskEnded && bBodyTaskRunning;
		if (Result.Rig)
		{
			OnRigDone(*Result.Rig);
			continue;
		}
		if (Result.Job)
		{
			if (Result.Job->Done)
			{
				Result.Job->Done();
			}
			continue;
		}
		if (Result.bBody && (Result.BodyOp == EMwhBodyOp::ParametricFit || Result.BodyOp == EMwhBodyOp::ConstraintsBegin
			|| Result.BodyOp == EMwhBodyOp::BlendBegin) && bFitting)
		{
			bFitting = false;
			UE_LOGF(LogMwhLiveFace, Display, "UE_RUN MWH_BODY_FIT_DONE seconds=%.2f %ls", FPlatformTime::Seconds() - FitStart, *MemoryLine());
		}
		if (Result.bImportOp)
		{
			// (an import is under its frozen picture: the models' character goes on, then the import's as ever)
			EndEarly(TEXT("an import"));
		}
		if (IsEarly() && HoldEarlyResult(Result.bBody, Result.bSkinWeights, Result.BodyOp, Result.Update, Result.BodyUpdate))
		{
			continue;
		}
		if (Result.bSkinWeights)
		{
			if (Result.BodyUpdate)
			{
				ApplyBodySkinWeights(*Result.BodyUpdate);
			}
			continue;
		}
		if (Result.bInit)
		{
			for (const FString& Line : Result.Report)
			{
				UE_LOGF(LogMwhLiveFace, Display, "MWH init %ls", *Line);
			}
			if (!Result.bInitOk)
			{
				Fail(Result.Error);
				continue;
			}
		}
		if (Result.bBody)
		{
			if (Result.BodyUpdate)
			{
				const bool bCommit = Result.BodyUpdate->bAllLods;
				ApplyBodyState(*Result.BodyUpdate);
				ApplyUpdate(Result.Update, Result.BodyUpdate, bCommit ? EMwhFaceOp::BodyCommit : EMwhFaceOp::BodyUpdate);
				if (bCommit)
				{
					LastBodyCommitOp = Result.BodyOp;
					NoteFaceCommitted();
					++BodyCommitsInFlight;
					BodyCommitMs.Add(Result.BodyUpdate->EvaluateMs + Result.BodyUpdate->BuildMs + Result.FaceMs);
				}
				else if (IsBodyEditing())
				{
					BodyCurrent.Evaluate.Add(Result.BodyUpdate->EvaluateMs);
					BodyCurrent.Build.Add(Result.BodyUpdate->BuildMs);
					BodyFaceMs.Add(Result.FaceMs);
					BodyPartMs[0].Add(Result.BodyUpdate->SolveMs);
					BodyPartMs[1].Add(Result.BodyUpdate->MeshMs);
					BodyPartMs[2].Add(Result.BodyUpdate->ControlsMs);
					BodyPartMs[3].Add(Result.BodyUpdate->PoseMs);
				}
			}
			if (!Result.BodyError.IsEmpty())
			{
				// (the body on screen stays: said by the controller, TakeBodyProblem, or by the import that asked for it)
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_BODY_NOT_LOADED %s"), *Result.BodyError));
				BodyProblem = MoveTemp(Result.BodyError);
			}
			if (Result.bImportOp && BodyImportDone)
			{
				EndImportFit(BodyImportDone, Result.BodyUpdate.IsValid(), Result.ImportError, TEXT("The body could not be fitted to this file."));
			}
			continue;
		}
		if (Result.Update && Result.Update->bNothingChanged)
		{
			// (a landmark click beside the face: nothing is shown or committed, nothing has to follow)
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_FACE_NOTE %s"), *Result.Update->Note));
			++EmptyEdits;
			EndEditTiming();
		}
		else if (Result.Update)
		{
			ApplyUpdate(Result.Update, nullptr, Result.Op);
			if ((Result.Op == EMwhFaceOp::LandmarkAdd || Result.Op == EMwhFaceOp::LandmarkRemove) && !Result.Update->bSameShape)
			{
				OnModelCommitted(/*bBody*/ false);
			}
			const bool bLive = Result.Op == EMwhFaceOp::DragUpdate || Result.Op == EMwhFaceOp::BlendUpdate || Result.Op == EMwhFaceOp::EditUpdate;
			if (bLive && bTimingEdit)
			{
				Current.Evaluate.Add(Result.Update->EvaluateMs);
				Current.Build.Add(Result.Update->BuildMs);
			}
			else if (!bLive)
			{
				CommitMs.Add(Result.Update->EvaluateMs + Result.Update->BuildMs);
				if (Result.Op != EMwhFaceOp::Reference && Result.Op != EMwhFaceOp::DragBegin && Result.Op != EMwhFaceOp::BlendBegin)
				{
					NoteFaceCommitted();
				}
			}
		}
		else if (bTimingEdit && (Result.Op == EMwhFaceOp::DragEnd || Result.Op == EMwhFaceOp::BlendEnd || Result.Op == EMwhFaceOp::Randomize || Result.Op == EMwhFaceOp::Reset
			|| Result.Op == EMwhFaceOp::LandmarkAdd || Result.Op == EMwhFaceOp::LandmarkRemove || Result.Op == EMwhFaceOp::ResetNeck))
		{
			// (the model refused the edit, a handle it does not have: no upload comes to end it, and until it ends no other edit may start)
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EDIT_REFUSED op=%d gizmo=%d"), int32(Result.Op), TimedGizmo));
			++EmptyEdits;
			EndEditTiming();
		}
		if (Result.bImportOp && FaceImportDone)
		{
			EndImportFit(FaceImportDone, Result.Update.IsValid(), Result.ImportError, TEXT("The face could not be fitted to this file."));
		}
		if (Result.bInit)
		{
			Status = EStatus::Ready;
			StatusText.Reset();
			// whether the game kept drawing (the loading sign) while the model started on its task
			UE_LOGF(LogMwhLiveFace, Display, "MWH loading frames=%d frame_med_ms=%.1f frame_max_ms=%.0f", LoadingFrameMs.Num(),
				Median(LoadingFrameMs), MaxOf(LoadingFrameMs));
			// (in every configuration: the release checks anchor on it, MwhPage.h)
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_READY seconds=%.2f gizmos=%d %s"), GetLoadingSeconds(), GizmoLocal.Num(), *MemoryLine()));
			// the look's geometry (face texture variant, evaluation settings, eyelashes, teeth), as the Creator's new MetaHuman has it
			// (the model starts as the blank character whoever is on screen: New Character and the links read it before the start's preset goes on)
			const FMwhFaceLook Shown = Look;
			Look = IsEarlyWanted() ? EarlyBlankLook : Look;
			ApplyLookGeometry(/*bAll*/ true);
			Look = Shown;
		}
	}
}

void AMwhLiveFace::ApplyUploads()
{
	const TArray<FMwhLiveFaceMailbox::FUpload> Uploads = MoveTemp(Mailbox->ArrivedUploads);
	Mailbox->ArrivedUploads.Reset();
	for (const FMwhLiveFaceMailbox::FUpload& Upload : Uploads)
	{
		UploadsInFlight = FMath::Max(0, UploadsInFlight - 1);
		if (Upload.bBody)
		{
			// the body's LOD0 now holds the new shape (its CPU copy is written with the upload): the soft tissue takes it
			OnBodyRestChanged(Upload.bBodyCommit);
			if (!Upload.bBodyCommit && IsBodyEditing())
			{
				BodyCurrent.Upload.Add(Upload.UploadMs);
				BodyCurrent.Latency.Add(Upload.LatencyMs);
			}
			else if (Upload.bBodyCommit)
			{
				if (!BodyCommitMs.IsEmpty())
				{
					BodyCommitMs.Last() += Upload.UploadMs;
				}
				BodyCommitsInFlight = FMath::Max(0, BodyCommitsInFlight - 1);
				FinishBodyEdit();
				MeetCommittedBody();
			}
			continue;
		}
		if (Upload.Op == EMwhFaceOp::DragUpdate || Upload.Op == EMwhFaceOp::BlendUpdate || Upload.Op == EMwhFaceOp::EditUpdate)
		{
			if (bTimingEdit)
			{
				Current.Upload.Add(Upload.UploadMs);
				Current.Latency.Add(Upload.LatencyMs);
			}
		}
		else if (Upload.Op == EMwhFaceOp::Edit || Upload.Op == EMwhFaceOp::FitToDna)
		{
			// edits do not hold the timing of a drag (they come from panels, often while a drag is queued)
			UE_LOGF(LogMwhLiveFace, Display, "UE_RUN MWH_EDIT edit commit_ms=%.1f", (CommitMs.IsEmpty() ? 0.0 : CommitMs.Last()) + Upload.UploadMs);
			if (!IsDragging() && !bTimingEdit && !IsBodyEditing() && !IsLookStepOpen())
			{
				FaceComponent->SetForcedLOD(RestingLod());   // (a held slider's steps showed LOD0: ApplyLookGeometry)
			}
			OnWardrobeCommit(/*bBody*/ false);
		}
		else if ((Upload.Op != EMwhFaceOp::Refresh && Upload.Op != EMwhFaceOp::Reference) || bTimingEdit)
		{
			if (!CommitMs.IsEmpty())
			{
				CommitMs.Last() += Upload.UploadMs;
			}
			FinishEdit(Upload.Op);
		}
	}
}

bool AMwhLiveFace::IsBusy() const
{
	return Status == EStatus::Loading || HasWorkInFlight() || IsDragging()
		|| BodyStatus == EBodyStatus::Loading || bBodyArrivalWaiting || IsBodyEditing() || IsAnimationLoading() || RigStatus == ERigStatus::Rigging
		|| bRigWanted || AnimLibraryLoad.IsValid() || PreviewClipLoad.IsValid() || IsWardrobeLoading();
}

bool AMwhLiveFace::IsFaceOnScreen() const
{
	// (the renderer stamps a primitive's last on-screen time in world seconds when its main pass draws it)
	const UWorld* World = GetWorld();
	return World && FaceComponent && FaceComponent->IsVisible() && FaceComponent->GetSkeletalMeshAsset()
		&& World->GetTimeSeconds() - FaceComponent->GetLastRenderTimeOnScreen() < 0.5;
}

double AMwhLiveFace::GetFitSeconds() const
{
	return bFitting ? FPlatformTime::Seconds() - FitStart : 0.0;
}

double AMwhLiveFace::BusySeconds() const
{
	return (bTaskRunning || !Pending.IsEmpty()) ? FPlatformTime::Seconds() - BusySince : 0.0;
}

void AMwhLiveFace::Enqueue(FMwhFaceRequest&& Request)
{
	FMwhLiveRequest Live;
	Live.Face = MoveTemp(Request);
	Enqueue(MoveTemp(Live));
}

void AMwhLiveFace::EnqueueBody(FMwhBodyRequest&& Request)
{
	if (BodyStatus != EBodyStatus::Ready)
	{
		return;
	}
	Request.bScaleRangesWithHeight = bScaleBodyRangesWithHeight;
	Request.bSkinWeights = CVarBodySkinWeights.GetValueOnGameThread();
	FMwhLiveRequest Live;
	Live.Body = MakeShared<FMwhBodyRequest>(MoveTemp(Request));
	Enqueue(MoveTemp(Live));
}

void AMwhLiveFace::Enqueue(FMwhLiveRequest&& Request)
{
	const bool bFaceRequest = !Request.Body && !Request.Rig && !Request.Job;
	if (IsLookStepOpen() && !(bFaceRequest && Request.Face.Op == EMwhFaceOp::EditUpdate))
	{
		// (what a held slider has changed so far is part of the face every other request works on)
		CommitLookStep();
	}
	const double Now = FPlatformTime::Seconds();
	const int32 Serial = NextSerial++;
	Request.Face.IssuedAt = Now;
	if (Request.Body)
	{
		Request.Body->Serial = Serial;
		Request.Body->IssuedAt = Now;
	}
	if (!bTaskRunning && Pending.IsEmpty())
	{
		BusySince = Now;
	}
	// what changes the committed face or body (a rig made before no longer fits them)
	if (Request.Body)
	{
		const EMwhBodyOp Op = Request.Body->Op;
		if (Op != EMwhBodyOp::ConstraintsBegin && Op != EMwhBodyOp::ConstraintsUpdate && Op != EMwhBodyOp::BlendBegin && Op != EMwhBodyOp::BlendUpdate
			&& Op != EMwhBodyOp::BlendCancel && Op != EMwhBodyOp::GlobalDeltaUpdate)
		{
			OnModelCommitted(/*bBody*/ true);
		}
		// a fixed body has no parametric model: the Fit button and a drag that starts on it fit one first (seconds)
		const bool bFixed = BodyType != MwhBodyTypes::Blendable;
		if (Op == EMwhBodyOp::ParametricFit || (bFixed && (Op == EMwhBodyOp::ConstraintsBegin || Op == EMwhBodyOp::BlendBegin)))
		{
			bFitting = true;
			FitStart = Now;
			UE_LOGF(LogMwhLiveFace, Display, "UE_RUN MWH_BODY_FIT_START %ls", *MemoryLine());
		}
	}
	else if (!Request.Rig && !Request.Job)
	{
		const EMwhFaceOp Op = Request.Face.Op;
		// (a landmark added or removed moves no vertex: counted when its result says that one did)
		if (Op == EMwhFaceOp::DragEnd || Op == EMwhFaceOp::Randomize || Op == EMwhFaceOp::Reset || Op == EMwhFaceOp::Edit || Op == EMwhFaceOp::BlendEnd
			|| Op == EMwhFaceOp::FitToDna || Op == EMwhFaceOp::ResetNeck)
		{
			OnModelCommitted(/*bBody*/ false, Request.Face.bExpressionOnly);
		}
	}
	// (a rig on the models' task would hold this edit up for seconds, and would not fit what comes of it)
	if (Request.Body || (!Request.Rig && !Request.Job && Request.Face.Op != EMwhFaceOp::Refresh && Request.Face.Op != EMwhFaceOp::Reference))
	{
		CancelRig();
	}
	bool bCollapses = false;
	if (!Pending.IsEmpty())
	{
		const FMwhLiveRequest& Last = Pending.Last();
		if (Request.Body && Last.Body)
		{
			const EMwhBodyOp Op = Request.Body->Op;
			bCollapses = Last.Body->Op == Op && (Op == EMwhBodyOp::ConstraintsUpdate || Op == EMwhBodyOp::BlendUpdate
				|| Op == EMwhBodyOp::GlobalDeltaUpdate || Op == EMwhBodyOp::SetGlobalDelta || Op == EMwhBodyOp::Refresh);
		}
		else if (!Request.Body && !Last.Body)
		{
			const EMwhFaceOp Op = Request.Face.Op;
			bCollapses = Last.Face.Op == Op && (Op == EMwhFaceOp::DragUpdate || Op == EMwhFaceOp::BlendUpdate
				|| (Op == EMwhFaceOp::Edit && Request.Face.CoalesceKey != 0 && Last.Face.CoalesceKey == Request.Face.CoalesceKey));
			// (a held slider's step holds the steps before it, and so does the commit that ends them: the first Edit after one, CommitLookStep)
			bCollapses |= Last.Face.Op == EMwhFaceOp::EditUpdate && (Op == EMwhFaceOp::EditUpdate || Op == EMwhFaceOp::Edit);
		}
	}
	if (bCollapses)
	{
		Pending.Last() = MoveTemp(Request);
	}
	else
	{
		Pending.Add(MoveTemp(Request));
	}
	LaunchNext();
}

void AMwhLiveFace::LaunchNext()
{
	if (Status != EStatus::Ready || bTaskRunning || Pending.IsEmpty())
	{
		return;
	}
	FMwhLiveRequest Request = MoveTemp(Pending[0]);
	Pending.RemoveAt(0);
	bTaskRunning = true;
	bBodyTaskRunning = Request.Body.IsValid();
	bBodyAnswerWaits = bBodyTaskRunning;
	if (Request.Rig)
	{
		LaunchRig(Request.Rig);
		return;
	}
	if (Request.Job)
	{
		RunningTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Model = Model, BodyModel = BodyModel, Rig = FaceRig, Mailbox = Mailbox, Job = Request.Job]()
			{
				Job->Run(*Model, BodyModel.Get(), *Rig);
				FMwhLiveFaceMailbox::FResult Result;
				Result.Job = Job;
				Mailbox->Push(MoveTemp(Result));
			});
		return;
	}
	if (Request.Body)
	{
		// the body first, then the face on it (one task: the face model reads what the body model produced)
		RunningTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Model = Model, BodyModel = BodyModel, Mailbox = Mailbox, Body = Request.Body,
			BodyMesh = IsOutfitQuick() && BodyKit ? BodyKit->Mesh.Get() : nullptr]()
			{
				FMwhLiveFaceMailbox::FResult Result;
				Result.bBody = true;
				Result.BodyOp = Body->Op;
				Result.BodyUpdate = BodyModel->Apply(*Body);
				if (Body->Op == EMwhBodyOp::FitToDna)
				{
					Result.bImportOp = true;
					Result.ImportError = BodyModel->TakeError();
				}
				else if (!Result.BodyUpdate)
				{
					Result.BodyError = BodyModel->TakeError();
				}
				if (Result.BodyUpdate && Result.BodyUpdate->Evaluation)
				{
					const double Start = FPlatformTime::Seconds();
					FMwhFaceRequest Face;
					Face.Op = Result.BodyUpdate->bAllLods ? EMwhFaceOp::BodyCommit : EMwhFaceOp::BodyUpdate;
					Face.Body = Result.BodyUpdate->Evaluation;
					Face.IssuedAt = Body->IssuedAt;
					Result.Op = Face.Op;
					const bool bCommit = Face.Op == EMwhFaceOp::BodyCommit;
					auto BlendHead = [&Face, &Body]()
					{
						Face.BlendStates = Body->HeadBlendStates;
						Face.BlendWeights = Body->BlendWeights;
						Face.BlendOption = Body->HeadBlendOption;
						Face.bSymmetric = Body->bHeadBlendSymmetric;
					};
					if (!bCommit)
					{
						BlendHead();
					}
					Result.Update = Model->Apply(Face);
					if (bCommit && Result.Update && !Body->HeadBlendStates.IsEmpty() && Body->BlendWeights.ContainsByPredicate([](float W) { return W > 0.f; }))
					{
						// (the commit is the body's alone, the head's own blend is the next request: LOD0 shows it already, or the head from before the drag would
						// flash up in between. Let go in the middle of the circle, no blend of the head follows)
						Face.Op = EMwhFaceOp::BodyUpdate;
						BlendHead();
						const TSharedPtr<FMwhFaceUpdate> Shown = Model->Apply(Face);
						if (Shown && Shown->Positions.IsValidIndex(0) && Result.Update->Positions.IsValidIndex(0))
						{
							Result.Update->Positions[0] = MoveTemp(Shown->Positions[0]);
							Result.Update->PackedTangents[0] = MoveTemp(Shown->PackedTangents[0]);
							Result.Update->Gizmos = MoveTemp(Shown->Gizmos);
							Result.Update->Landmarks = MoveTemp(Shown->Landmarks);
						}
					}
					Result.FaceMs = (FPlatformTime::Seconds() - Start) * 1000.0;
				}
				// a commit shows first; the body model's skin weights for it follow from this task
				const bool bWeights = Body->bSkinWeights && Result.BodyUpdate && Result.BodyUpdate->bAllLods;
				Result.bMore = bWeights;
				Mailbox->Push(MoveTemp(Result));
				if (bWeights)
				{
					FMwhLiveFaceMailbox::FResult Weights;
					Weights.bBody = true;
					Weights.bSkinWeights = true;
					Weights.BodyOp = Body->Op;
					Weights.BodyUpdate = BodyModel->CommittedSkinWeights();
					if (BodyMesh && Weights.BodyUpdate)
					{
						MakeBodyOverride(*BodyMesh, *Weights.BodyUpdate);
					}
					Mailbox->Push(MoveTemp(Weights));
				}
			});
		return;
	}
	RunningTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Model = Model, Mailbox = Mailbox, Request = Request.Face]()
		{
			FMwhLiveFaceMailbox::FResult Result;
			Result.Op = Request.Op;
			Result.Update = Model->Apply(Request);
			if (Request.Op == EMwhFaceOp::FitToDna)
			{
				Result.bImportOp = true;
				Result.ImportError = Model->TakeError();
			}
			Mailbox->Push(MoveTemp(Result));
		});
}

void AMwhLiveFace::ApplyUpdate(const TSharedPtr<FMwhFaceUpdate>& Update, const TSharedPtr<FMwhBodyUpdate>& BodyUpdate, EMwhFaceOp Op)
{
	// the render positions as they go to the buffers (the outfit's RBF reads its samples from them)
	if (Update)
	{
		// (whether the head's skin moved: a teeth slider's step, an eyelash type leave it where it is, and the hair on it and its colliders with it)
		const bool bHeadMoved = !Update->Positions.IsValidIndex(0) || !FaceLods.IsValidIndex(0) || !IsSameHeadSkin(FaceLods[0], Update->Positions[0]);
		FaceLods.SetNum(FMath::Max(FaceLods.Num(), Update->Positions.Num()));
		++FaceShapeSerial;
		for (int32 Lod = 0; Lod < Update->Positions.Num(); ++Lod)
		{
			if (!Update->Positions[Lod].IsEmpty())
			{
				FaceLods[Lod] = Update->Positions[Lod];
			}
		}
		// the simulated grooms' roots on the face as written (during a drag too, as the engine's binding follows it)
		if (Update->Positions.IsValidIndex(0) && !Update->Positions[0].IsEmpty() && bHeadMoved)
		{
			RefreshHairSims(/*bShape*/ true, /*bPose*/ false, /*bReset*/ false);
		}
	}
	if (BodyUpdate && !BodyUpdate->Positions.IsEmpty() && !BodyUpdate->Positions[0].IsEmpty())
	{
		BodySurfaceSerial += BodyLod0 != BodyUpdate->Positions[0] ? 1 : 0;
		BodyLod0 = BodyUpdate->Positions[0];
		// (its lowest point: the soles, on the floor; AMwhLiveFace::UpdateFloorLift)
		BodyLod0MinZ = FLT_MAX;
		for (const FVector3f& P : BodyLod0)
		{
			BodyLod0MinZ = FMath::Min(BodyLod0MinZ, P.Z);
		}
	}
	if (Update)
	{
		auto TakeHandles = [](const TArray<FVector3f>& From, TArray<FVector>& Out)
		{
			Out.SetNum(From.Num());
			for (int32 Index = 0; Index < From.Num(); ++Index)
			{
				// the Creator hides handles that evaluate to the origin (no landmark data for them)
				const FVector Point(From[Index]);
				Out[Index] = Point.IsNearlyZero() ? FVector::ZeroVector : Point;
			}
		};
		TakeHandles(Update->Gizmos, GizmoLocal);
		TakeHandles(Update->Landmarks, LandmarkLocal);
		if (!Update->Note.IsEmpty())
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_FACE_NOTE %s"), *Update->Note));
		}
	}

	FSkeletalMeshRenderData* RenderData = FaceMesh ? FaceMesh->GetResourceForRendering() : nullptr;
	FSkeletalMeshRenderData* BodyRenderData = BodyUpdate && BodyKit && BodyKit->Mesh ? BodyKit->Mesh->GetResourceForRendering() : nullptr;
	if (!RenderData && !BodyRenderData)
	{
		return;
	}
	++UploadsInFlight;
	const bool bBody = BodyUpdate.IsValid();
	const bool bBodyCommit = bBody && BodyUpdate->bAllLods;
	const double IssuedAt = Update ? Update->IssuedAt : BodyUpdate->IssuedAt;
	ENQUEUE_RENDER_COMMAND(MwhLiveFaceUpload)([RenderData, BodyRenderData, Update, BodyUpdate, Mailbox = Mailbox, Op, bBody, bBodyCommit, IssuedAt](FRHICommandListImmediate& RHICmdList)
		{
			const double Start = FPlatformTime::Seconds();
			if (BodyRenderData && BodyUpdate)
			{
				MwhMesh::Upload(RHICmdList, BodyRenderData, BodyUpdate->Positions, BodyUpdate->PackedTangents);
			}
			if (RenderData && Update)
			{
				MwhMesh::Upload(RHICmdList, RenderData, Update->Positions, Update->PackedTangents);
			}
			const double End = FPlatformTime::Seconds();
			FMwhLiveFaceMailbox::FUpload Upload;
			Upload.Op = Op;
			Upload.bBody = bBody;
			Upload.bBodyCommit = bBodyCommit;
			Upload.UploadMs = (End - Start) * 1000.0;
			Upload.LatencyMs = (End - IssuedAt) * 1000.0;
			Mailbox->Push(Upload);
		});
	// the GPU skin cache (where there is one) re-skins from the new buffers on the next dynamic data update
	FaceComponent->MarkRenderDynamicDataDirty();
	if (bBody)
	{
		BodyComponent->MarkRenderDynamicDataDirty();
	}
}

FTransform AMwhLiveFace::GetFaceTransform() const
{
	return FaceComponent ? FaceComponent->GetComponentTransform() : FTransform::Identity;
}

FString AMwhLiveFace::GetDragBlock() const
{
	return Status != EStatus::Ready ? TEXT("face_not_ready") : IsDragging() ? TEXT("dragging") : bTimingEdit ? TEXT("edit_committing")
		: IsBodyEditing() ? TEXT("body_editing") : HasWorkInFlight() ? TEXT("none_busy") : TEXT("none");
}

bool AMwhLiveFace::BeginDrag(int32 Gizmo, bool bLandmark, uint8 Mode)
{
	const TArray<FVector>& Handles = bLandmark ? LandmarkLocal : GizmoLocal;
	// (bTimingEdit: the previous edit is still being committed; the caller tries again on a later frame)
	if (Status != EStatus::Ready || IsDragging() || bTimingEdit || IsBodyEditing() || !Handles.IsValidIndex(Gizmo) || Handles[Gizmo].IsZero())
	{
		return false;
	}
	DragGizmo = Gizmo;
	bDragLandmark = bLandmark;
	DragMode = bLandmark ? 0 : Mode;
	LastDragDelta = FVector3f::ZeroVector;
	LastDragTurn = FVector3f::ZeroVector;
	LastDragScale = 0.f;
	bDragStepSent = false;
	StartEditTiming(Gizmo);
	if (CVarForceLod0.GetValueOnGameThread())
	{
		FaceComponent->SetForcedLOD(1);
	}
	FMwhFaceRequest Request;
	Request.Op = EMwhFaceOp::DragBegin;
	Request.Gizmo = Gizmo;
	Request.bLandmark = bLandmark;
	Request.DragMode = DragMode;
	Enqueue(MoveTemp(Request));
	return true;
}

void AMwhLiveFace::SendDrag(EMwhFaceOp Op)
{
	FMwhFaceRequest Request;
	Request.Op = Op;
	Request.Delta = LastDragDelta;
	Request.bLandmark = bDragLandmark;
	Request.DragMode = DragMode;
	Request.Rotation = LastDragTurn;
	Request.ScaleDelta = LastDragScale;
	Request.bSymmetric = CVarSculptSymmetric.GetValueOnGameThread();
	bDragStepSent = true;
	Enqueue(MoveTemp(Request));
}

void AMwhLiveFace::UpdateDrag(const FVector& WorldOffset)
{
	if (!IsDragging())
	{
		return;
	}
	const FVector3f Delta = FVector3f(FaceComponent->GetComponentTransform().InverseTransformVector(WorldOffset)) * CVarSculptSpeed.GetValueOnGameThread();
	if (Delta.Equals(LastDragDelta, 1.0e-5f))
	{
		return;
	}
	LastDragDelta = Delta;
	SendDrag(EMwhFaceOp::DragUpdate);
}

void AMwhLiveFace::UpdateDragTurn(const FVector& TurnDegrees)
{
	if (!IsDragging())
	{
		return;
	}
	// (the Creator multiplies a rotation drag by the same speed as a move)
	const FVector3f Turn = FVector3f(TurnDegrees) * CVarSculptSpeed.GetValueOnGameThread();
	if (Turn.Equals(LastDragTurn, 1.0e-4f))
	{
		return;
	}
	LastDragTurn = Turn;
	SendDrag(EMwhFaceOp::DragUpdate);
}

void AMwhLiveFace::UpdateDragScale(float Gain)
{
	if (!IsDragging() || FMath::IsNearlyEqual(Gain, LastDragScale, 1.0e-5f))
	{
		return;
	}
	LastDragScale = Gain;
	SendDrag(EMwhFaceOp::DragUpdate);
}

void AMwhLiveFace::EndDrag()
{
	if (!IsDragging())
	{
		return;
	}
	if (LastDragDelta.IsNearlyZero(1.0e-5f) && LastDragTurn.IsNearlyZero(1.0e-4f) && FMath::IsNearlyZero(LastDragScale, 1.0e-5f))
	{
		CancelDrag(/*bRestore*/ bDragStepSent);
		return;
	}
	SendDrag(EMwhFaceOp::DragEnd);
	DragGizmo = INDEX_NONE;
}

void AMwhLiveFace::CancelDrag(bool bRestore)
{
	FMwhFaceRequest Request;
	Request.Op = EMwhFaceOp::DragCancel;
	Request.bRestore = bRestore;
	Enqueue(MoveTemp(Request));
	DragGizmo = INDEX_NONE;
	bBlending = false;
	++EmptyEdits;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_DRAG_NOTHING restored=%d"), bRestore ? 1 : 0));
	if (!bRestore)
	{
		// (nothing comes back from the model: the edit is over now; else once the committed face is on screen again, FinishEdit)
		EndEditTiming();
	}
}

void AMwhLiveFace::StartEditTiming(int32 Gizmo)
{
	Current.Reset();
	bTimingEdit = true;
	TimedGizmo = Gizmo;
}

bool AMwhLiveFace::BeginTimedEdit()
{
	if (!CanTakeEdit())
	{
		return false;
	}
	StartEditTiming(INDEX_NONE);
	return true;
}

void AMwhLiveFace::AlignNeckToBody()
{
	if (BeginTimedEdit())
	{
		FMwhFaceRequest Request;
		Request.Op = EMwhFaceOp::ResetNeck;
		Enqueue(MoveTemp(Request));
	}
}

void AMwhLiveFace::AddLandmarkAtRay(const FVector& WorldOrigin, const FVector& WorldDirection)
{
	if (BeginTimedEdit())
	{
		const FTransform& ToWorld = FaceComponent->GetComponentTransform();
		FMwhFaceRequest Request;
		Request.Op = EMwhFaceOp::LandmarkAdd;
		Request.RayOrigin = FVector3f(ToWorld.InverseTransformPosition(WorldOrigin));
		Request.RayDirection = FVector3f(ToWorld.InverseTransformVector(WorldDirection).GetSafeNormal());
		Enqueue(MoveTemp(Request));
	}
}

void AMwhLiveFace::RemoveLandmark(int32 Index)
{
	if (LandmarkLocal.IsValidIndex(Index) && BeginTimedEdit())
	{
		FMwhFaceRequest Request;
		Request.Op = EMwhFaceOp::LandmarkRemove;
		Request.Gizmo = Index;
		Enqueue(MoveTemp(Request));
	}
}

void AMwhLiveFace::Randomize(float Magnitude)
{
	if (BeginTimedEdit())
	{
		FMwhFaceRequest Request;
		Request.Op = EMwhFaceOp::Randomize;
		Request.Magnitude = Magnitude;
		Enqueue(MoveTemp(Request));
	}
}

void AMwhLiveFace::ResetFace()
{
	if (BeginTimedEdit())
	{
		FMwhFaceRequest Request;
		Request.Op = EMwhFaceOp::Reset;
		Enqueue(MoveTemp(Request));
	}
}

void AMwhLiveFace::FinishEdit(EMwhFaceOp Op)
{
	const TCHAR* What = Op == EMwhFaceOp::DragEnd ? TEXT("drag") : Op == EMwhFaceOp::Randomize ? TEXT("randomize")
		: Op == EMwhFaceOp::Reset ? TEXT("reset") : Op == EMwhFaceOp::Edit ? TEXT("edit") : Op == EMwhFaceOp::BlendEnd ? TEXT("blend")
		: Op == EMwhFaceOp::LandmarkAdd || Op == EMwhFaceOp::LandmarkRemove ? TEXT("landmarks") : Op == EMwhFaceOp::ResetNeck ? TEXT("neck")
		: Op == EMwhFaceOp::DragCancel ? TEXT("nothing") : TEXT("refresh");
	const double Commit = CommitMs.IsEmpty() ? 0.0 : CommitMs.Last();
	if (Op == EMwhFaceOp::DragEnd || Op == EMwhFaceOp::BlendEnd)
	{
		++DragCount;
		AllDragUpdates.Append(Current);
	}
	UE_LOGF(LogMwhLiveFace, Display, "UE_RUN MWH_EDIT %ls gizmo=%d commit_ms=%.1f %ls", What, TimedGizmo, Commit, *MwhLive::TimingLine(Current));
	EndEditTiming();
	// on release, as the Creator: the grooms are bound again, the outfit fitted again (a drag that came to nothing too: nothing follows it while the head
	// is where the last commit left it, but a commit that landed under the drag's first step was followed to that step)
	if (Op != EMwhFaceOp::Refresh)
	{
		OnWardrobeCommit(/*bBody*/ false);
	}
}

void AMwhLiveFace::EndEditTiming()
{
	bTimingEdit = false;
	Current.Reset();
	if (!IsDragging())
	{
		FaceComponent->SetForcedLOD(RestingLod());
	}
}

void AMwhLiveFace::WriteFaceBodyFile(const FString& Path) const
{
	if (!Model || HasWorkInFlight())
	{
		MwhPage::Line(TEXT("UE_RUN MWH_FACE_BODY_FILE failed: the face model is not idle"));
		return;
	}
	FString Report;
	const bool bOk = Model->WriteBodyFile(Path, Report);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_FACE_BODY_FILE %s %s %s"), bOk ? TEXT("written") : TEXT("failed:"), *Report, *Path));
}

void AMwhLiveFace::LogChecksum(const FString& Tag) const
{
	if (!Model)
	{
		return;
	}
	// (the page's line: a Shipping build, which has no log, prints the checksums too: S0's Shipping parity)
	const FMwhFaceModel::FChecksum C = Model->Checksum();
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_CHECKSUM tag=%s n=%d sum=%.6f abs=%.6f hash=%016llx"), *Tag, C.Count, C.Sum, C.AbsSum,
		(unsigned long long)C.Hash));
	const TArray<FVector3f>& V = Model->CommittedVertices();
	for (int32 Index : { 1000, 5000, 20000, 40000, 60000 })
	{
		if (V.IsValidIndex(Index))
		{
			UE_LOGF(LogMwhLiveFace, Display, "MWH vertex tag=%ls i=%d %.6f %.6f %.6f", *Tag, Index, V[Index].X, V[Index].Y, V[Index].Z);
		}
	}
	if (BodyModel && BodyStatus == EBodyStatus::Ready)
	{
		const FMwhFaceModel::FChecksum B = BodyModel->Checksum();
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_BODY_CHECKSUM tag=%s n=%d sum=%.6f abs=%.6f hash=%016llx type=%d"), *Tag, B.Count, B.Sum,
			B.AbsSum, (unsigned long long)B.Hash, int32(BodyType)));
	}
}

void AMwhLiveFace::DumpVertices(const FString& Name) const
{
	if (Model)
	{
		// (written first, then said with the page's line: a Shipping build leaves a log line out, and its arguments with it)
		const FString Report = MwhLive::WriteVertexDump(Name, Model->CommittedVertices());
		MwhPage::Line(Report);
	}
}

void AMwhLiveFace::LogStats(const FString& Tag) const
{
	UE_LOGF(LogMwhLiveFace, Display, "UE_RUN MWH_STATS tag=%ls drags=%d commit_med_ms=%.1f commit_max_ms=%.1f %ls %ls", *Tag, DragCount,
		Median(CommitMs), MaxOf(CommitMs), *MwhLive::TimingLine(AllDragUpdates), *MemoryLine());
	if (BodyEditCount > 0)
	{
		UE_LOGF(LogMwhLiveFace, Display, "UE_RUN MWH_BODY_STATS tag=%ls edits=%d commit_med_ms=%.1f commit_max_ms=%.1f face_med_ms=%.1f %ls %ls", *Tag,
			BodyEditCount, Median(BodyCommitMs), MaxOf(BodyCommitMs), Median(BodyFaceMs), *MwhLive::TimingLine(AllBodyUpdates), *MemoryLine());
	}
}

void AMwhLiveFace::ApplyFaceEdit(const FMwhFaceEdit& Edit, uint32 CoalesceKey, bool bExpressionOnly)
{
	if (Status == EStatus::Failed)
	{
		return;
	}
	FMwhFaceRequest Request;
	Request.Op = EMwhFaceOp::Edit;
	Request.Edit = MakeShared<FMwhFaceEdit>(Edit);
	Request.CoalesceKey = CoalesceKey;
	Request.bExpressionOnly = bExpressionOnly;
	Enqueue(MoveTemp(Request));
}

void AMwhLiveFace::ApplyLookGeometry(bool bAll)
{
	// the parts of the look the Creator turns into geometry: compared with what the model already has
	const FMwhFaceLook& L = Look;
	const FMwhFaceLook& M = ModelLook;
	const bool bForce = bAll || !bModelLookApplied;
	FMwhFaceEdit Edit;
	uint32 Key = 0;
	if (bForce || L.SkinSettings.Skin.FaceTextureIndex != M.SkinSettings.Skin.FaceTextureIndex)
	{
		Edit.bSetHighFrequencyVariant = true;
		Edit.HighFrequencyVariant = L.SkinSettings.Skin.FaceTextureIndex;
		Key |= 1;
	}
	if (bForce || !FMwhFaceEvaluationSettings::StaticStruct()->CompareScriptStruct(&L.FaceEvaluationSettings, &M.FaceEvaluationSettings, PPF_None))
	{
		Edit.bSetEvaluation = true;
		Edit.Evaluation = L.FaceEvaluationSettings;
		Key |= 2;
	}
	if (bForce || L.HeadModelSettings.Eyelashes.Type != M.HeadModelSettings.Eyelashes.Type)
	{
		Edit.bSetEyelashes = true;
		Edit.Eyelashes = L.HeadModelSettings.Eyelashes.Type;
		Key |= 4;
	}
	const FMwhTeethProperties& T = L.HeadModelSettings.Teeth;
	const FMwhTeethProperties& MT = M.HeadModelSettings.Teeth;
	const bool bExpression = T.JawOpen != MT.JawOpen || T.EnableShowTeethExpression != MT.EnableShowTeethExpression;
	const bool bTeeth = T.ToothLength != MT.ToothLength || T.ToothSpacing != MT.ToothSpacing || T.UpperShift != MT.UpperShift
		|| T.LowerShift != MT.LowerShift || T.Overbite != MT.Overbite || T.Overjet != MT.Overjet || T.WornDown != MT.WornDown
		|| T.Polycanine != MT.Polycanine || T.RecedingGums != MT.RecedingGums || T.Narrowness != MT.Narrowness
		|| T.Variation != MT.Variation;
	if (bForce || bTeeth || bExpression)
	{
		Edit.bSetTeeth = true;
		Edit.Teeth = T;
		Key |= 8;
	}
	ModelLook = Look;
	bModelLookApplied = true;
	if (Key == 0 || Status != EStatus::Ready)
	{
		return;
	}
	const int32 Live = CVarLiveLook.GetValueOnGameThread();
	// (the Teeth tool's shown expression alone: the baked rig comes back when it goes)
	const bool bExpressionOnly = !bForce && !bTeeth && Key == 8;
	const bool bStep = !bForce && !IsDragging() && !IsBodyEditing() && (Live == 2 || (Live == 1 && IsPanelControlHeld()));
	if (!bStep && !IsLookStepOpen())
	{
		ApplyFaceEdit(Edit, Key, bExpressionOnly);
		return;
	}
	if (!IsLookStepOpen())
	{
		LookStep = FMwhFaceEdit();
		LookStepKey = 0;
		bLookStepExpressionOnly = true;
	}
	AddEdit(LookStep, Edit);
	LookStepKey |= Key;
	bLookStepExpressionOnly &= bExpressionOnly;
	LookStepAt = FPlatformTime::Seconds();
	if (!bStep)
	{
		CommitLookStep();
		return;
	}
	if (CVarForceLod0.GetValueOnGameThread())
	{
		FaceComponent->SetForcedLOD(1);
	}
	FMwhFaceRequest Request;
	Request.Op = EMwhFaceOp::EditUpdate;
	Request.Edit = MakeShared<FMwhFaceEdit>(LookStep);
	Enqueue(MoveTemp(Request));
}

void AMwhLiveFace::CommitLookStep()
{
	if (!IsLookStepOpen())
	{
		return;
	}
	LookStepAt = -1.0;
	const FMwhFaceEdit Edit = LookStep;
	ApplyFaceEdit(Edit, LookStepKey, bLookStepExpressionOnly);
}

void AMwhLiveFace::TickLookStep()
{
	if (IsLookStepOpen() && !IsLookHeld(FPlatformTime::Seconds() - LookStepAt))
	{
		CommitLookStep();
	}
}

void AMwhLiveFace::SetLook(const FMwhFaceLook& NewLook)
{
	const FMwhEyelashesProperties OldEyelashes = Look.HeadModelSettings.Eyelashes;
	Look = NewLook;
	if (Appearance)
	{
		// (a face texture picked in the panel: a held slider passes many, the one it rests on for a moment is fetched)
		Appearance->SkinPickWait = IsPanelControlHeld() ? 0.15 : 0.0;
	}
	RefreshUnderwear();
	if (Appearance)
	{
		Appearance->SkinPickWait = -1.0;
	}
	if (Status == EStatus::Ready)
	{
		ApplyLookGeometry(/*bAll*/ false);
	}
	// The Creator's eyelash panel picks the eyelash groom of the type (none for no type) while groom eyelashes are on, and takes
	// the eyelash groom off when they are turned off (its ToggleEyelashesGrooms)
	const FMwhEyelashesProperties& E = Look.HeadModelSettings.Eyelashes;
	if (!bSyncingEyelashes && (E.Type != OldEyelashes.Type || E.bEnableGrooms != OldEyelashes.bEnableGrooms))
	{
		TGuardValue<bool> NoSync(bSyncingEyelashes, true);
		if (GroomLibrary && (E.bEnableGrooms || E.bEnableGrooms != OldEyelashes.bEnableGrooms))
		{
			SetGroom(EMwhGroomSlot::Eyelashes, E.Type == EMwhEyelashesType::None || !E.bEnableGrooms ? FString() : GroomLibrary->EyelashTypeToItem.FindRef(uint8(E.Type)));
		}
		UpdateEyelashCards();
	}
}

FMwhFaceLook AMwhLiveFace::WornLook() const
{
	FMwhFaceLook Worn = Look;
	// (a style picked in Body Skin's Underwear shows instead: the Sports Set is what a character wears by default, and the style is the
	// visitor's own pick)
	if (Wardrobe.HasSportsSet() && Look.SkinSettings.Skin.UnderwearStyle == EMwhUnderwearStyle::None)
	{
		Worn.SkinSettings.Skin.UnderwearStyle = EMwhUnderwearStyle::SportsSet;
		Worn.SkinSettings.Skin.bShowTopUnderwear = true;
	}
	// (under a dress whose neck and armholes would show it: UpdateCoveredUnderwear)
	Worn.SkinSettings.Skin.bShowTopUnderwear &= !bTopUnderwearCovered;
	return Worn;
}

void AMwhLiveFace::RefreshUnderwear()
{
	const FMwhFaceLook Worn = WornLook();
	if (Appearance)
	{
		Appearance->Apply(Worn);
	}
	if (BodyAppearance && BodyStatus != EBodyStatus::None)
	{
		BodyAppearance->Apply(Worn.SkinSettings.Skin);
	}
}

void AMwhLiveFace::LoadPreset(const UMwhFacePreset& Preset, bool bOwnOutfit)
{
	ApplyCharacter(Preset.Look, Preset.Wardrobe, Preset.Wardrobe.bValid, Preset.FaceState, Preset.BodyState, /*bPreset*/ true, bOwnOutfit);
}

void AMwhLiveFace::LoadDocument(const FMwhCharacterDocument& Document)
{
	ApplyCharacter(Document.Look, Document.Wardrobe, /*bWardrobeValid*/ true, Document.FaceState, Document.BodyState, /*bPreset*/ false);
}

void AMwhLiveFace::CaptureDocument(FMwhCharacterDocument& OutDocument) const
{
	OutDocument.Look = Look;
	OutDocument.Wardrobe = Wardrobe;
	OutDocument.Wardrobe.bValid = true;
	OutDocument.FaceState = SerializeFace();
	OutDocument.BodyState = SerializeBody();
	OutDocument.HeadRig = GetImportedHeadRig();
	OutDocument.BodyRig = GetImportedBodyRig();
}

void AMwhLiveFace::ReapplyLookGeometry(bool bFittedHead, bool bOwnRig)
{
	if (bFittedHead)
	{
		// (as the Creator's CommitFaceState: the fit holds the file's size and shape whole, so the two settings begin anew. The ones of the face before
		//  would scale the head a second time)
		Look.FaceEvaluationSettings.GlobalDelta = 1.f;
		Look.FaceEvaluationSettings.HeadScale = 1.f;
		Look.FaceEvaluationSettings.HighFrequencyDelta = bOwnRig ? 0.f : Look.FaceEvaluationSettings.HighFrequencyDelta;
	}
	ApplyLookGeometry(/*bAll*/ true);
}

void AMwhLiveFace::ApplyCharacter(const FMwhFaceLook& InLook, const FMwhWardrobeSettings& InWardrobe, bool bWardrobeValid, const TArray<uint8>& FaceState,
	const TArray<uint8>& BodyState, bool bPreset, bool bOwnOutfit)
{
	FMwhFaceLook NewLook = InLook;
	// a panel state (the Teeth tool's), no part of the character: one saved with that tool open bared its teeth on every other panel
	NewLook.HeadModelSettings.Teeth.EnableShowTeethExpression = Look.HeadModelSettings.Teeth.EnableShowTeethExpression;
	if (bPreset)
	{
		// the underwear is the visitor's pick (a preset brings none of its own)
		NewLook.SkinSettings.Skin.UnderwearStyle = Look.SkinSettings.Skin.UnderwearStyle;
		NewLook.SkinSettings.Skin.bShowTopUnderwear = Look.SkinSettings.Skin.bShowTopUnderwear;
	}
	Look = NewLook;
	RefreshUnderwear();
	// what it wears (its grooms and outfit are fetched now, each the first time)
	if (bWardrobeValid)
	{
		FMwhWardrobeSettings Worn = InWardrobe;
		MwhWardrobe::Normalize(Worn, OutfitLibrary);
		if (bPreset)
		{
			// (the hair cards' switch stays as the visitor has it: it is the viewport's setting, which the Creator's InitializeFromPreset does not touch)
			Worn.bAlwaysUseHairCards = Wardrobe.bAlwaysUseHairCards;
			// (a preset picked wears what the Creator's InitializeFromPreset gives it: its collection's selections, the Outfits slot's Default Garment
			// among them, with its instance values; Epic's 5.9 presets all wear it, white. The character a
			// visitor arrives with keeps the default look, the Sports Set alone (bOwnOutfit false), and the first view stays
			// as it was. A legacy preset's own clothes are its legacy garments (Normalize: its set as its garments), always worn)
			if (!bOwnOutfit || !CVarPresetOutfit.GetValueOnGameThread())
			{
				Worn.Outfits.RemoveAll([this](const FMwhWornItem& W)
					{
						const int32 Index = OutfitLibrary ? OutfitLibrary->IndexOf(W.Item) : INDEX_NONE;
						return !MwhUnderwear::IsSportsSetItem(W.Item) && !(Index != INDEX_NONE && OutfitLibrary->Items[Index].Source.StartsWith(TEXT("Legacy")));
					});
			}
			// a preset without clothes of its own wears the Sports Set, as a new character does (None in the Outfits takes it off)
			if (Worn.Outfits.IsEmpty())
			{
				Worn.Outfits.AddDefaulted_GetRef().Item = MwhUnderwear::SportsSetItem();
			}
		}
		SetWardrobe(Worn);
	}
	else
	{
		ResumeWardrobeFetches();   // (what is worn stays: fetches let go for this character are wanted again)
		UpdateEyelashCards();
	}
	if (Status != EStatus::Ready)
	{
		return;
	}
	// the Creator's order: the state, its evaluation settings, its texture variant, head scale, eyelashes, teeth (a document without a face
	// state, a legacy import's, leaves the face as the fit made it)
	FMwhFaceEdit Edit;
	if (!FaceState.IsEmpty())
	{
		Edit.State = MakeShared<TArray<uint8>>(FaceState);
	}
	Edit.bSetEvaluation = true;
	Edit.Evaluation = Look.FaceEvaluationSettings;
	Edit.bSetHighFrequencyVariant = true;
	Edit.HighFrequencyVariant = Look.SkinSettings.Skin.FaceTextureIndex;
	Edit.bSetEyelashes = true;
	Edit.Eyelashes = Look.HeadModelSettings.Eyelashes.Type;
	Edit.bSetTeeth = true;
	Edit.Teeth = Look.HeadModelSettings.Teeth;
	ModelLook = Look;
	bModelLookApplied = true;
	ApplyFaceEdit(Edit);
	// then the body (the face follows it); a body not loaded yet takes it when it is
	if (BodyStatus == EBodyStatus::Ready)
	{
		if (!BodyState.IsEmpty())
		{
			LoadBodyState(BodyState);
		}
	}
	else if (!BodyState.IsEmpty() || bPreset)
	{
		PendingBodyState = BodyState;
	}
}

void AMwhLiveFace::RunModelJob(TFunction<void(FMwhFaceModel&, FMwhBodyModel*, FMwhFaceRig&)> Run, TFunction<void()> Done)
{
	if (Status != EStatus::Ready)
	{
		if (Done)
		{
			Done();
		}
		return;
	}
	if (!FaceRig)
	{
		FaceRig = MakeShared<FMwhFaceRig>();
	}
	FMwhLiveRequest Live;
	Live.Job = MakeShared<FMwhModelJob>();
	Live.Job->Run = MoveTemp(Run);
	Live.Job->Done = MoveTemp(Done);
	Enqueue(MoveTemp(Live));
}

void AMwhLiveFace::ValidateStates(const TArray<uint8>& FaceState, const TArray<uint8>& BodyState, TFunction<void(const FString&, bool)> OnDone)
{
	struct FValidation
	{
		bool bRan = false;
		bool bFaceOk = true;
		bool bBodyOk = true;
		bool bBodyOwnShape = false;
		/** The body it stands on did not load: no fault of the file's */
		FString BodyError;
	};
	const TSharedRef<FValidation> Result = MakeShared<FValidation>();
	RunModelJob([Result, Face = FaceState, Body = BodyState](FMwhFaceModel& FaceModel, FMwhBodyModel* BodyModel, FMwhFaceRig&)
		{
			Result->bRan = true;
			Result->bFaceOk = Face.IsEmpty() || FaceModel.CanDeserialize(Face);
			Result->bBodyOk = Body.IsEmpty() || (BodyModel && BodyModel->CanDeserialize(Body, &Result->bBodyOwnShape));
			if (!Result->bBodyOk && BodyModel)
			{
				Result->BodyError = BodyModel->TakeError();
			}
		},
		[Result, OnDone = MoveTemp(OnDone)]()
		{
			FString Why;
			if (!Result->bRan)
			{
				Why = TEXT("The face is not ready yet.");
			}
			else if (!Result->bFaceOk)
			{
				Why = TEXT("face.state in this character file is damaged: the face model cannot load it. Nothing was imported; the character on screen is as it was.");
			}
			else if (!Result->bBodyOk && !Result->BodyError.IsEmpty())
			{
				Why = Result->BodyError + TEXT(" Nothing was imported; the character on screen is as it was.");
			}
			else if (!Result->bBodyOk)
			{
				Why = TEXT("body.state in this character file is damaged: the body model cannot load it. Nothing was imported; the character on screen is as it was.");
			}
			if (OnDone)
			{
				OnDone(Why, Result->bBodyOwnShape);
			}
		});
}

void AMwhLiveFace::FillRigPaths(FMwhRigRequest& Request) const
{
	const FString Content = FPaths::ProjectContentDir();
	Request.ModelDir = FPaths::ConvertRelativePathToFull(Content / RigModelDir);
	Request.BodyArchetypeDna = FPaths::ConvertRelativePathToFull(Content / BodyArchetypeDnaFile);
	Request.HeadRigDna = GetImportedHeadRig();
	Request.BodyRigDna = GetImportedBodyRig();
}

void AMwhLiveFace::CheckRigs(const TSharedPtr<const TArray<uint8>>& Head, const TSharedPtr<const TArray<uint8>>& Body, bool bSamePlace, TFunction<void(const FString&)> OnDone)
{
	struct FCheck
	{
		bool bRan = false;
		FString Why;
	};
	const TSharedRef<FCheck> Result = MakeShared<FCheck>();
	FMwhRigRequest Paths;
	FillRigPaths(Paths);
	RunModelJob([Result, Head, Body, bSamePlace, Archetype = Paths.BodyArchetypeDna](FMwhFaceModel& FaceModel, FMwhBodyModel* BodyModel, FMwhFaceRig&)
		{
			Result->bRan = true;
			FString& Why = Result->Why;
			TSharedPtr<IDNAReader> HeadDna, BodyRig;
			if (Head.IsValid())
			{
				HeadDna = MwhDna::ReadSource(*Head, /*bGeometryOnly*/ false, &Why);
				if (!HeadDna)
				{
					Why = TEXT("DNA Head: ") + Why;
				}
				else if (!MwhDna::IsHead(*HeadDna))
				{
					Why = FString::Printf(TEXT("The DNA Head file is not a MetaHuman head (%s)."), *MwhDna::Describe(*HeadDna));
				}
				else if (FaceModel.ArchetypeDna())
				{
					MwhRigCheck::Fits(*HeadDna, *FaceModel.ArchetypeDna(), TEXT("head"), Why);
				}
				if (!Why.IsEmpty())
				{
					return;
				}
			}
			if (Body.IsValid())
			{
				const IDNAReader* const BodyArchetype = BodyModel ? BodyModel->Archetype(Archetype, Why) : nullptr;
				BodyRig = BodyArchetype ? MwhDna::ReadSource(*Body, /*bGeometryOnly*/ false, &Why) : nullptr;
				if (!BodyRig)
				{
					Why = BodyArchetype ? TEXT("DNA Body: ") + Why : FString(TEXT("The body is not loaded yet. Try again in a moment."));
				}
				else if (!MwhDna::IsBody(*BodyRig))
				{
					Why = FString::Printf(TEXT("The DNA Body file is not a MetaHuman body (%s)."), *MwhDna::Describe(*BodyRig));
				}
				else if (MwhDna::IsCombinedBody(*BodyRig))
				{
					Why = TEXT("The DNA Body file holds head and body in one mesh, which cannot be taken with its rig. Turn Import Whole Rig off to take its mesh and joints.");
				}
				else
				{
					MwhRigCheck::Fits(*BodyRig, *BodyArchetype, TEXT("body"), Why);
				}
				if (!Why.IsEmpty())
				{
					return;
				}
			}
			if (HeadDna && BodyModel && bSamePlace)
			{
				// (a rig is not moved to another body: its joints would turn the face about points that lie off it)
				FString Unused;
				const TSharedPtr<IDNAReader> On = BodyRig ? BodyRig : BodyModel->BuildDna(Archetype, Unused);
				FVector InHead, InBody;
				if (On && MwhRigCheck::JointPlace(*HeadDna, TEXT("head"), InHead) && MwhRigCheck::JointPlace(*On, TEXT("head"), InBody)
					&& FVector::Dist(InHead, InBody) > MwhRigCheck::MostApart)
				{
					Why = BodyRig ? FString::Printf(TEXT("The two DNA files are of two characters: the head's neck stands %.0f cm away from the body's."), FVector::Dist(InHead, InBody))
						: FString::Printf(TEXT("This head's neck stands %.0f cm away from the character's. Choose the DNA Body it belongs to as well, or turn Import Whole Rig off."),
							FVector::Dist(InHead, InBody));
				}
			}
		},
		[Result, OnDone = MoveTemp(OnDone)]()
		{
			OnDone(Result->bRan ? Result->Why : FString(TEXT("The face is not ready yet.")));
		});
}

void AMwhLiveFace::ImportFaceDna(const TSharedPtr<const TArray<uint8>>& Bytes, uint8 Alignment, bool bDropHighFrequency, int32 VariantBeforeFit,
	bool bAdaptNeck, TFunction<void(const FString&)> OnDone)
{
	if (Status != EStatus::Ready || !Bytes.IsValid())
	{
		if (OnDone)
		{
			OnDone(TEXT("The face is not ready yet."));
		}
		return;
	}
	FaceImportDone = MoveTemp(OnDone);
	FMwhFaceRequest Request;
	Request.Op = EMwhFaceOp::FitToDna;
	Request.DnaBytes = Bytes;
	Request.DnaAlignment = Alignment;
	Request.bDnaDropHighFrequency = bDropHighFrequency;
	Request.DnaVariantBeforeFit = VariantBeforeFit;
	Request.bAdaptNeck = bAdaptNeck;
	Enqueue(MoveTemp(Request));
}

void AMwhLiveFace::ImportFaceMeshes(const TSharedPtr<const TMap<int32, TArray<FVector3f>>>& Parts, uint8 Alignment, bool bAdaptNeck, TFunction<void(const FString&)> OnDone)
{
	if (Status != EStatus::Ready || !Parts.IsValid())
	{
		if (OnDone)
		{
			OnDone(TEXT("The face is not ready yet."));
		}
		return;
	}
	FaceImportDone = MoveTemp(OnDone);
	FMwhFaceRequest Request;
	Request.Op = EMwhFaceOp::FitToDna;
	Request.TargetParts = Parts;
	Request.bAdaptNeck = bAdaptNeck;
	Request.DnaAlignment = Alignment;
	Enqueue(MoveTemp(Request));
}

void AMwhLiveFace::ImportBody(FMwhBodyRequest&& Request, TFunction<void(const FString&)> OnDone)
{
	if (BodyStatus != EBodyStatus::Ready || (!Request.DnaBytes.IsValid() && !Request.TargetVertices.IsValid()))
	{
		if (OnDone)
		{
			OnDone(TEXT("The body is not ready yet."));
		}
		return;
	}
	BodyImportDone = MoveTemp(OnDone);
	Request.Op = EMwhBodyOp::FitToDna;
	EnqueueBody(MoveTemp(Request));
}

TArray<uint8> AMwhLiveFace::SerializeFace() const
{
	return Model ? Model->SerializeCommitted() : TArray<uint8>();
}

bool AMwhLiveFace::BeginBlend(int32 Region, const TArray<TSharedPtr<const TArray<uint8>>>& States, uint8 Option, bool bSymmetric)
{
	if (Status != EStatus::Ready || IsDragging() || bTimingEdit || IsBodyEditing())
	{
		return false;
	}
	if (Region != INDEX_NONE && (!GizmoLocal.IsValidIndex(Region) || GizmoLocal[Region].IsZero()))
	{
		return false;
	}
	DragGizmo = Region == INDEX_NONE ? 0 : Region;
	bBlending = true;
	LastBlendWeights.Reset();
	StartEditTiming(Region);
	if (CVarForceLod0.GetValueOnGameThread())
	{
		FaceComponent->SetForcedLOD(1);
	}
	FMwhFaceRequest Request;
	Request.Op = EMwhFaceOp::BlendBegin;
	Request.Gizmo = Region;
	Request.BlendStates = States;
	Request.BlendOption = Option;
	Request.bSymmetric = bSymmetric;
	Enqueue(MoveTemp(Request));
	return true;
}

void AMwhLiveFace::UpdateBlend(const TArray<float>& Weights)
{
	// (a press that has not left the circle's middle is no step yet)
	if (!bBlending || Weights == LastBlendWeights || (LastBlendWeights.IsEmpty() && !Weights.ContainsByPredicate([](float W) { return W > 0.f; })))
	{
		return;
	}
	LastBlendWeights = Weights;
	FMwhFaceRequest Request;
	Request.Op = EMwhFaceOp::BlendUpdate;
	Request.BlendWeights = Weights;
	Enqueue(MoveTemp(Request));
}

void AMwhLiveFace::EndBlend()
{
	if (!bBlending)
	{
		return;
	}
	if (!LastBlendWeights.ContainsByPredicate([](float W) { return W > 0.f; }))
	{
		CancelDrag(/*bRestore*/ !LastBlendWeights.IsEmpty());
		return;
	}
	FMwhFaceRequest Request;
	Request.Op = EMwhFaceOp::BlendEnd;
	Request.BlendWeights = LastBlendWeights;
	Enqueue(MoveTemp(Request));
	bBlending = false;
	DragGizmo = INDEX_NONE;
}

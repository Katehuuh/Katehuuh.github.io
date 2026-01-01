#include "MwhLiveFace.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "GroomComponent.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhBodyAppearance.h"
#include "MwhBodyTypes.h"
#include "MwhCreatorTypes.h"
#include "MwhFaceAppearance.h"
#include "MwhFaceRig.h"
#include "MwhFaceVertexMap.h"
#include "MwhLiveFaceMailbox.h"
#include "MwhMeshBuffers.h"
#include "MwhPage.h"
#include "MwhSecondaryComponent.h"
#include "RHICommandList.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "RenderingThread.h"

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
	TAutoConsoleVariable<bool> CVarBodySkinWeights(TEXT("mwh.Body.SkinWeights"), true,
		TEXT("A committed body also takes the body model's skin weights (off: the cooked mesh's weights stay)"));
	TAutoConsoleVariable<bool> CVarFaceDefaultBody(TEXT("mwh.Face.DefaultBody"), true,
		TEXT("1: the face starts on the default body (DefaultBodyFile: what the face reads of it, written by mwh.facebodydump), so it does not "
			"change when the body itself comes in; 0: it starts without a body (the face takes the body's proportions when the body is built). "
			"Read once, when the face model starts"),
		ECVF_Default);
	TAutoConsoleVariable<bool> CVarPresetOutfit(TEXT("mwh.Preset.Outfit"), false,
		TEXT("A preset also puts on the outfit it was made with (default off: a character wears no garment until the visitor picks one in the Wardrobe, only the Sports Set's print)"));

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

AMwhLiveFace::AMwhLiveFace()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup = TG_PrePhysics;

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
	OutfitComponent = CreateDefaultSubobject<USkeletalMeshComponent>(TEXT("Outfit"));
	OutfitComponent->SetupAttachment(BodyComponent);
	OutfitComponent->SetVisibility(false);
	OutfitComponent->bUseBoundsFromLeaderPoseComponent = true;
	OutfitComponent->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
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
	if (!GizmoWorld.IsEmpty())
	{
		FBox Box(ForceInit);
		for (const FVector& P : GizmoWorld)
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

void AMwhLiveFace::Fail(const FString& Why)
{
	Status = EStatus::Failed;
	StatusText = Why;
	UE_LOGF(LogMwhLiveFace, Error, "UE_RUN MWH_FAILED %ls", *Why);
}

void AMwhLiveFace::BeginPlay()
{
	Super::BeginPlay();
	LoadStart = FPlatformTime::Seconds();
	Mailbox = MakeShared<FMwhLiveFaceMailbox>();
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
	// the wardrobe's lists (each groom and outfit loads when it is first worn)
	InitWardrobe();

	// The Creator's preview materials with the default look (a new MetaHuman's: the eyes as the eye materials have them)
	{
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
	TArray<FMwhFaceLodLayout> Layouts;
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

	const FString Engine = FPaths::EngineDir();
	FMwhFaceModelPaths Paths;
	Paths.TemplateDir = FPaths::ConvertRelativePathToFull(Engine / IdentityTemplateDir);
	Paths.FaceDna = FPaths::ConvertRelativePathToFull(Engine / FaceDnaFile);
	Paths.BodyDna = FPaths::ConvertRelativePathToFull(Engine / BodyDnaFile);
	if (CVarFaceDefaultBody.GetValueOnGameThread() && !DefaultBodyFile.IsEmpty())
	{
		Paths.DefaultBodyFile = FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir() / DefaultBodyFile);
	}
	UE_LOGF(LogMwhLiveFace, Display, "MWH face start lods=%d lod0_vertices=%d high_precision_tangents=%d %ls", Layouts.Num(),
		Layouts[0].NumVertices, Layouts[0].bHighPrecisionTangents ? 1 : 0, *MemoryLine());

	Model = MakeShared<FMwhFaceModel>();
	bTaskRunning = true;
	BusySince = FPlatformTime::Seconds();
	const UMwhFaceVertexMap* Map = VertexMap;
	RunningTask = UE::Tasks::Launch(UE_SOURCE_LOCATION,
		[Model = Model, Mailbox = Mailbox, Paths, Map, Layouts = MoveTemp(Layouts)]() mutable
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
	if (OutfitFitTask.IsValid())
	{
		OutfitFitTask.Wait();
	}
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
		Current.FrameMs.Add(double(DeltaSeconds) * 1000.0);
	}
	if (IsBodyEditing())
	{
		BodyCurrent.FrameMs.Add(double(DeltaSeconds) * 1000.0);
	}
	if (Status == EStatus::Loading)
	{
		LoadingFrameMs.Add(double(DeltaSeconds) * 1000.0);
	}
	if (BodyStatus == EBodyStatus::Loading)
	{
		BodyLoadingFrameMs.Add(double(DeltaSeconds) * 1000.0);
		// the body model starts from the face model's identity: once the face is ready
		if (BodyKit && !bBodyModelStarted && Status == EStatus::Ready)
		{
			StartBodyModel();
		}
	}
	// a rig asked for before the body was there starts once the body is on screen
	if (bRigWanted && BodyStatus == EBodyStatus::Ready && bFaceAttached)
	{
		StartRigRequest();
	}
	else if (bRigWanted && BodyStatus == EBodyStatus::Failed)
	{
		bRigWanted = false;
		RigStatus = ERigStatus::Failed;
		RigStatusText = TEXT("The rig needs the body, which could not load");
	}
	TickAnimation(DeltaSeconds);
	TickWardrobe();
	TickSecondary(DeltaSeconds);

	TArray<FMwhLiveFaceMailbox::FResult> Results;
	TArray<FMwhLiveFaceMailbox::FUpload> Uploads;
	Mailbox->Take(Results, Uploads);
	for (FMwhLiveFaceMailbox::FResult& Result : Results)
	{
		if (Result.bBodyInit)
		{
			OnBodyModelReady(Result.Report, Result.bInitOk, Result.Error);
			continue;
		}
		if (!Result.bMore)
		{
			bTaskRunning = false;
		}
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
			if (Result.bImportOp && BodyImportDone)
			{
				EndImportFit(BodyImportDone, Result.BodyUpdate.IsValid(), Result.ImportError, TEXT("The body could not be fitted to this DNA."));
			}
			continue;
		}
		if (Result.Update)
		{
			ApplyUpdate(Result.Update, nullptr, Result.Op);
			const bool bLive = Result.Op == EMwhFaceOp::DragUpdate || Result.Op == EMwhFaceOp::BlendUpdate;
			if (bLive && bTimingEdit)
			{
				Current.Evaluate.Add(Result.Update->EvaluateMs);
				Current.Build.Add(Result.Update->BuildMs);
			}
			else if (!bLive)
			{
				CommitMs.Add(Result.Update->EvaluateMs + Result.Update->BuildMs);
			}
		}
		if (Result.bImportOp && FaceImportDone)
		{
			EndImportFit(FaceImportDone, Result.Update.IsValid(), Result.ImportError, TEXT("The face could not be fitted to this DNA."));
		}
		if (Result.bInit)
		{
			Status = EStatus::Ready;
			StatusText.Reset();
			// whether the game kept drawing (the loading sign) while the model started on its task
			UE_LOGF(LogMwhLiveFace, Display, "MWH loading frames=%d frame_med_ms=%.1f frame_max_ms=%.0f", LoadingFrameMs.Num(),
				Median(LoadingFrameMs), MaxOf(LoadingFrameMs));
			// (in every configuration: the release checks anchor on it, MwhPage.h)
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_READY seconds=%.2f gizmos=%d %s"), GetLoadingSeconds(), GizmoWorld.Num(), *MemoryLine()));
			// the look's geometry (face texture variant, evaluation settings, eyelashes, teeth), as the Creator's new MetaHuman has it
			ApplyLookGeometry(/*bAll*/ true);
		}
	}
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
			}
			continue;
		}
		if (Upload.Op == EMwhFaceOp::DragUpdate || Upload.Op == EMwhFaceOp::BlendUpdate)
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
	LaunchNext();
}

bool AMwhLiveFace::IsBusy() const
{
	return Status == EStatus::Loading || bTaskRunning || !Pending.IsEmpty() || UploadsInFlight > 0 || IsDragging()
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
		if (Op != EMwhBodyOp::ConstraintsBegin && Op != EMwhBodyOp::ConstraintsUpdate && Op != EMwhBodyOp::BlendBegin && Op != EMwhBodyOp::BlendUpdate)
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
		if (Op == EMwhFaceOp::DragEnd || Op == EMwhFaceOp::Randomize || Op == EMwhFaceOp::Reset || Op == EMwhFaceOp::Edit || Op == EMwhFaceOp::BlendEnd
			|| Op == EMwhFaceOp::FitToDna || Op == EMwhFaceOp::LandmarkAdd || Op == EMwhFaceOp::LandmarkRemove || Op == EMwhFaceOp::ResetNeck)
		{
			OnModelCommitted(/*bBody*/ false);
		}
	}
	bool bCollapses = false;
	if (!Pending.IsEmpty())
	{
		const FMwhLiveRequest& Last = Pending.Last();
		if (Request.Body && Last.Body)
		{
			const EMwhBodyOp Op = Request.Body->Op;
			bCollapses = Last.Body->Op == Op && (Op == EMwhBodyOp::ConstraintsUpdate || Op == EMwhBodyOp::BlendUpdate
				|| Op == EMwhBodyOp::SetGlobalDelta || Op == EMwhBodyOp::Refresh);
		}
		else if (!Request.Body && !Last.Body)
		{
			const EMwhFaceOp Op = Request.Face.Op;
			bCollapses = Last.Face.Op == Op && (Op == EMwhFaceOp::DragUpdate || Op == EMwhFaceOp::BlendUpdate
				|| (Op == EMwhFaceOp::Edit && Request.Face.CoalesceKey != 0 && Last.Face.CoalesceKey == Request.Face.CoalesceKey));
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
		RunningTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Model = Model, BodyModel = BodyModel, Mailbox = Mailbox, Body = Request.Body]()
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
				if (Result.BodyUpdate && Result.BodyUpdate->Evaluation)
				{
					const double Start = FPlatformTime::Seconds();
					FMwhFaceRequest Face;
					Face.Op = Result.BodyUpdate->bAllLods ? EMwhFaceOp::BodyCommit : EMwhFaceOp::BodyUpdate;
					Face.Body = Result.BodyUpdate->Evaluation;
					Face.IssuedAt = Body->IssuedAt;
					Result.Op = Face.Op;
					Result.Update = Model->Apply(Face);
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
		FaceLods.SetNum(FMath::Max(FaceLods.Num(), Update->Positions.Num()));
		for (int32 Lod = 0; Lod < Update->Positions.Num(); ++Lod)
		{
			if (!Update->Positions[Lod].IsEmpty())
			{
				FaceLods[Lod] = Update->Positions[Lod];
			}
		}
		// the simulated grooms' roots on the face as written (during a drag too, as the engine's binding follows it)
		if (Update->Positions.IsValidIndex(0) && !Update->Positions[0].IsEmpty())
		{
			RefreshHairSims(/*bShape*/ true, /*bPose*/ false, /*bReset*/ false);
		}
	}
	if (BodyUpdate && !BodyUpdate->Positions.IsEmpty() && !BodyUpdate->Positions[0].IsEmpty())
	{
		BodyLod0 = BodyUpdate->Positions[0];
	}
	if (Update)
	{
		const FTransform& ToWorld = FaceComponent->GetComponentTransform();
		auto ToWorldHandles = [&ToWorld](const TArray<FVector3f>& Local, TArray<FVector>& OutWorld)
		{
			OutWorld.SetNum(Local.Num());
			for (int32 Index = 0; Index < Local.Num(); ++Index)
			{
				// the Creator hides handles that evaluate to the origin (no landmark data for them)
				const FVector Point(Local[Index]);
				OutWorld[Index] = Point.IsNearlyZero() ? FVector::ZeroVector : ToWorld.TransformPosition(Point);
			}
		};
		ToWorldHandles(Update->Gizmos, GizmoWorld);
		ToWorldHandles(Update->Landmarks, LandmarkWorld);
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
	const TArray<FVector>& Handles = bLandmark ? LandmarkWorld : GizmoWorld;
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
	SendDrag(EMwhFaceOp::DragEnd);
	DragGizmo = INDEX_NONE;
}

void AMwhLiveFace::StartEditTiming(int32 Gizmo)
{
	Current.Reset();
	bTimingEdit = true;
	TimedGizmo = Gizmo;
}

bool AMwhLiveFace::BeginTimedEdit()
{
	if (Status != EStatus::Ready || IsDragging() || bTimingEdit)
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
	if (LandmarkWorld.IsValidIndex(Index) && BeginTimedEdit())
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
		: TEXT("refresh");
	const double Commit = CommitMs.IsEmpty() ? 0.0 : CommitMs.Last();
	if (Op == EMwhFaceOp::DragEnd || Op == EMwhFaceOp::BlendEnd)
	{
		++DragCount;
		AllDragUpdates.Append(Current);
	}
	UE_LOGF(LogMwhLiveFace, Display, "UE_RUN MWH_EDIT %ls gizmo=%d commit_ms=%.1f %ls", What, TimedGizmo, Commit, *MwhLive::TimingLine(Current));
	bTimingEdit = false;
	Current.Reset();
	if (!IsDragging())
	{
		FaceComponent->SetForcedLOD(0);
	}
	// on release, as the Creator: the grooms are bound again, the outfit fitted again
	if (Op != EMwhFaceOp::Refresh)
	{
		OnWardrobeCommit(/*bBody*/ false);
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
		UE_LOGF(LogMwhLiveFace, Display, "%ls", *MwhLive::WriteVertexDump(Name, Model->CommittedVertices()));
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

void AMwhLiveFace::ApplyFaceEdit(const FMwhFaceEdit& Edit, uint32 CoalesceKey)
{
	if (Status == EStatus::Failed)
	{
		return;
	}
	FMwhFaceRequest Request;
	Request.Op = EMwhFaceOp::Edit;
	Request.Edit = MakeShared<FMwhFaceEdit>(Edit);
	Request.CoalesceKey = CoalesceKey;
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
	const bool bTeeth = T.ToothLength != MT.ToothLength || T.ToothSpacing != MT.ToothSpacing || T.UpperShift != MT.UpperShift
		|| T.LowerShift != MT.LowerShift || T.Overbite != MT.Overbite || T.Overjet != MT.Overjet || T.WornDown != MT.WornDown
		|| T.Polycanine != MT.Polycanine || T.RecedingGums != MT.RecedingGums || T.Narrowness != MT.Narrowness
		|| T.Variation != MT.Variation || T.JawOpen != MT.JawOpen || T.EnableShowTeethExpression != MT.EnableShowTeethExpression;
	if (bForce || bTeeth)
	{
		Edit.bSetTeeth = true;
		Edit.Teeth = T;
		Key |= 8;
	}
	ModelLook = Look;
	bModelLookApplied = true;
	if (Key != 0 && Status == EStatus::Ready)
	{
		ApplyFaceEdit(Edit, Key);
	}
}

void AMwhLiveFace::SetLook(const FMwhFaceLook& NewLook)
{
	const FMwhEyelashesProperties OldEyelashes = Look.HeadModelSettings.Eyelashes;
	Look = NewLook;
	RefreshUnderwear();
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
	if (MwhUnderwear::IsSportsSetItem(Wardrobe.Outfit.Item) && Look.SkinSettings.Skin.UnderwearStyle == EMwhUnderwearStyle::None)
	{
		Worn.SkinSettings.Skin.UnderwearStyle = EMwhUnderwearStyle::SportsSet;
		Worn.SkinSettings.Skin.bShowTopUnderwear = true;
	}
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

void AMwhLiveFace::LoadPreset(const UMwhFacePreset& Preset)
{
	ApplyCharacter(Preset.Look, Preset.Wardrobe, Preset.Wardrobe.bValid, Preset.FaceState, Preset.BodyState, /*bPreset*/ true);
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
}

void AMwhLiveFace::ReapplyLookGeometry()
{
	ApplyLookGeometry(/*bAll*/ true);
}

void AMwhLiveFace::ApplyCharacter(const FMwhFaceLook& InLook, const FMwhWardrobeSettings& InWardrobe, bool bWardrobeValid, const TArray<uint8>& FaceState,
	const TArray<uint8>& BodyState, bool bPreset)
{
	FMwhFaceLook NewLook = InLook;
	if (bPreset)
	{
		// a panel state, not part of the preset
		NewLook.HeadModelSettings.Teeth.EnableShowTeethExpression = Look.HeadModelSettings.Teeth.EnableShowTeethExpression;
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
		if (bPreset)
		{
			// (its grooms; the garment is the visitor's pick: the default character wears none, only the Sports Set's print on the skin)
			// (the Creator's presets wear no garment by default, as in the Creator; a legacy preset's own clothes are its look, the old Creator's
			// presets were dressed, and they are what the Legacy group adds: its outfit is a set of legacy garments, which it keeps)
			bool bKeepOutfit = CVarPresetOutfit.GetValueOnGameThread();
			if (!bKeepOutfit && OutfitLibrary && !Worn.Outfit.Item.IsEmpty())
			{
				const int32 Index = OutfitLibrary->IndexOf(Worn.Outfit.Item);
				bKeepOutfit = Index != INDEX_NONE && OutfitLibrary->Items[Index].Source.StartsWith(TEXT("Legacy"));
			}
			if (!bKeepOutfit)
			{
				Worn.Outfit = FMwhWornItem();
				Worn.OutfitSize.Reset();
			}
			// a preset without clothes of its own wears the Sports Set, as a new character does (None in the Outfits takes it off)
			if (Worn.Outfit.Item.IsEmpty())
			{
				Worn.Outfit.Item = MwhUnderwear::SportsSetItem();
			}
		}
		SetWardrobe(Worn);
	}
	else
	{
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

void AMwhLiveFace::ValidateStates(const TArray<uint8>& FaceState, const TArray<uint8>& BodyState, TFunction<void(const FString&)> OnDone)
{
	struct FValidation
	{
		bool bRan = false;
		bool bFaceOk = true;
		bool bBodyOk = true;
	};
	const TSharedRef<FValidation> Result = MakeShared<FValidation>();
	RunModelJob([Result, Face = FaceState, Body = BodyState](FMwhFaceModel& FaceModel, FMwhBodyModel* BodyModel, FMwhFaceRig&)
		{
			Result->bRan = true;
			Result->bFaceOk = Face.IsEmpty() || FaceModel.CanDeserialize(Face);
			Result->bBodyOk = Body.IsEmpty() || (BodyModel && BodyModel->CanDeserialize(Body));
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
			else if (!Result->bBodyOk)
			{
				Why = TEXT("body.state in this character file is damaged: the body model cannot load it. Nothing was imported; the character on screen is as it was.");
			}
			if (OnDone)
			{
				OnDone(Why);
			}
		});
}

void AMwhLiveFace::FillRigPaths(FMwhRigRequest& Request) const
{
	const FString Content = FPaths::ProjectContentDir();
	Request.ModelDir = FPaths::ConvertRelativePathToFull(Content / RigModelDir);
	Request.BodyArchetypeDna = FPaths::ConvertRelativePathToFull(Content / BodyArchetypeDnaFile);
}

void AMwhLiveFace::ImportFaceDna(const TSharedPtr<const TArray<uint8>>& Bytes, uint8 Alignment, bool bDropHighFrequency, int32 VariantBeforeFit,
	TFunction<void(const FString&)> OnDone)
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
	Enqueue(MoveTemp(Request));
}

void AMwhLiveFace::ImportBodyDna(const TSharedPtr<const TArray<uint8>>& Bytes, TFunction<void(const FString&)> OnDone)
{
	if (BodyStatus != EBodyStatus::Ready || !Bytes.IsValid())
	{
		if (OnDone)
		{
			OnDone(TEXT("The body is not ready yet."));
		}
		return;
	}
	BodyImportDone = MoveTemp(OnDone);
	FMwhBodyRequest Request;
	Request.Op = EMwhBodyOp::FitToDna;
	Request.DnaBytes = Bytes;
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
	if (Region != INDEX_NONE && (!GizmoWorld.IsValidIndex(Region) || GizmoWorld[Region].IsZero()))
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
	if (!bBlending || Weights == LastBlendWeights)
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
	FMwhFaceRequest Request;
	Request.Op = EMwhFaceOp::BlendEnd;
	Request.BlendWeights = LastBlendWeights;
	Enqueue(MoveTemp(Request));
	bBlending = false;
	DragGizmo = INDEX_NONE;
}

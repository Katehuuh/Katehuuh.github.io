// Saving, naming and leaving (Docs/IMPORT_EXPORT.md): the character's name, what is in no file yet, Save, New, the view a character's file keeps, the
// copy a visit that stores its data keeps on this browser, and pictures; as the Creator's asset editor has them.
#include "MwhSculptPlayerController.h"

#include "Async/Async.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "MwhBodyModel.h"
#include "MwhExport.h"
#include "MwhFaceModel.h"
#include "MwhFaceRig.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhStage.h"
#include "Tasks/Task.h"
#include "UnrealClient.h"

namespace MwhSave
{
	TAutoConsoleVariable<float> CVarAutosaveSeconds(TEXT("mwh.Autosave.Seconds"), 5.f,
		TEXT("Seconds without a change after which the edited character is kept on this browser (5; the Creator's editor saves every 10 minutes), in a visit "
			"that keeps its data only (the box on the cover). 0: never"),
		ECVF_Default);
	TAutoConsoleVariable<int32> CVarPictureBesidePanel(TEXT("mwh.Picture.BesidePanel"), 1,
		TEXT("1 (the default): a picture (Picture, F9) is what shows beside the panel. 0: the whole window, with what is behind the panel"),
		ECVF_Default);

	/** The name of a character nobody named: what the app starts with, and New gives */
	const TCHAR* const NewName = TEXT("MetaHuman");

	// The names a character's file has for the view's choices, in the order of their values
	const TCHAR* const MaterialNames[] = { TEXT("Topology"), TEXT("Skin"), TEXT("Clay") };
	const TCHAR* const CameraNames[] = { TEXT("Face"), TEXT("UpperBody"), TEXT("Body"), TEXT("Far"), TEXT("FaceClose"), TEXT("Chest"), TEXT("Feet"), TEXT("Hands") };
	const TCHAR* const QualityNames[] = { TEXT("Epic"), TEXT("High"), TEXT("Medium") };

	template <int32 Num>
	FString NameOf(const TCHAR* const (&Names)[Num], int32 Value)
	{
		return Value >= 0 && Value < Num ? FString(Names[Value]) : FString();
	}

	template <int32 Num>
	int32 ValueOf(const TCHAR* const (&Names)[Num], const FString& Name)
	{
		for (int32 Value = 0; Value < Num; ++Value)
		{
			if (Name.Equals(Names[Value], ESearchCase::IgnoreCase))
			{
				return Value;
			}
		}
		return INDEX_NONE;
	}

	FString EnvironmentName(int32 Index)
	{
		const TArray<FString>& Names = UMwhStageSubsystem::EnvironmentNames();
		return Names.IsValidIndex(Index) ? Names[Index] : FString();
	}
}

// -------------------------------------------------------------------------------------------------------------------
// The name

bool AMwhSculptPlayerController::IsOwnName() const
{
	return !CharacterName.IsEmpty() && !CharacterName.Equals(MwhSave::NewName) && FindPreset(CharacterName) == INDEX_NONE && !bNameOfMyPreset;
}

void AMwhSculptPlayerController::SetCharacterName(const FString& Name)
{
	const FString Wanted = Name.TrimStartAndEnd().Left(MaxNameLength);
	if (Wanted.IsEmpty() || Wanted.Equals(CharacterName, ESearchCase::CaseSensitive) || RefuseEditWhileHolding())
	{
		return;   // (the box shows the name it has again)
	}
	PushKindEntry(TEXT("Name"), 3);
	CharacterName = Wanted;
	bNameOfMyPreset = false;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_NAME %s unsaved=%d own=%d"), *CharacterName.Replace(TEXT(" "), TEXT("_")), IsUnsaved() ? 1 : 0, IsOwnName() ? 1 : 0));
}

// -------------------------------------------------------------------------------------------------------------------
// Save

void AMwhSculptPlayerController::SaveCharacter()
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || !IsViewReady())
	{
		ShowToast(TEXT("The Creator is still starting up. Try again in a moment."), 3.0);
		return;
	}
	if (IsImporting() || IsExporting())
	{
		ShowToast(TEXT("Another import or export is still running."), 3.0);
		return;
	}
	if (IsHolding() && !IsHoldQuiet())
	{
		ShowToast(TEXT("The character is still being put together. Try again in a moment."), 3.0);
		return;
	}
	// (the exporter waits until the last edit has reached the models, as the Creator commits its active tool before it saves)
	FExportOptions Options;
	Options.Kind = FExportOptions::EKind::Character;
	StartExport(Options);
}

void AMwhSculptPlayerController::OnSaveKey()
{
	if (!IsScriptRunning())
	{
		SaveCharacter();
	}
}

void AMwhSculptPlayerController::TickSaving()
{
	if (!IsViewReady())
	{
		return;
	}
	if (bPicturePending && FPlatformTime::Seconds() - PictureAskedAt > 3.0)
	{
		// (no frame was drawn to take it from, as in a hidden tab)
		const bool bForExport = bool(PictureTaker);
		EndPictureCapture();
		FScreenshotRequest::Reset();   // (left standing, the engine would write the next frame to a file of its own)
		if (!bForExport && PictureItems.IsEmpty())
		{
			ShowToast(TEXT("The picture could not be taken. Try again."), 3.0);
		}
		WantPictureAgain();
	}
	if (!IsHolding())
	{
		TakeFramingAfterHold();
	}
	if (!bKeptAsked)
	{
		bKeptAsked = true;
		MwhPage::KeptCharacter(KeptName, bKeptFileUnsaved, KeptMine);
	}
	TickAutosave();
	const bool bUnsaved = IsUnsaved();
	const bool bAsk = bUnsaved || (LeftUnsaved != INDEX_NONE && !SavedStates.Contains(LeftUnsaved));
	if (bUnsaved != bShownUnsaved || bAsk != bShownAsk || !ShownName.Equals(CharacterName, ESearchCase::CaseSensitive))
	{
		bShownUnsaved = bUnsaved;
		bShownAsk = bAsk;
		ShownName = CharacterName;
		MwhPage::ShowCharacter(CharacterName, bUnsaved, bAsk);
	}
}

void AMwhSculptPlayerController::TakeNewState(bool bSaved, bool bLibrary)
{
	if (IsUnsaved())
	{
		LeftUnsaved = CharacterState;
	}
	CharacterState = ++CharacterEdits;
	CompareSide = 0;   // (another character: not Compare's A with an edit)
	if (bSaved)
	{
		SavedStates.Add(CharacterState);
	}
	if (bLibrary)
	{
		LibraryStates.Add(CharacterState);
	}
}

bool AMwhSculptPlayerController::IsPointerDown() const
{
	if (Mode == EMode::Orbit || Mode == EMode::Pan || Mode == EMode::Zoom || Mode == EMode::Light)
	{
		return false;   // (the camera's and the light's drags change nothing of the character: one saved meanwhile is saved)
	}
	return Mode != EMode::None || (FSlateApplication::IsInitialized() && FSlateApplication::Get().GetPressedMouseButtons().Num() > 0);
}

// -------------------------------------------------------------------------------------------------------------------
// New

void AMwhSculptPlayerController::NewCharacter()
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || !IsViewReady())
	{
		ShowToast(TEXT("The Creator is still starting up. Try again in a moment."), 3.0);
		return;
	}
	if (IsImporting() || IsExporting())
	{
		ShowToast(TEXT("Another import or export is still running."), 3.0);
		return;
	}
	if (IsHolding())
	{
		ShowToast(TEXT("The character is still being put together. Try again in a moment."), 3.0);
		return;
	}
	if (StartFaceState.IsEmpty() || StartBodyState.IsEmpty())
	{
		// (a start whose body came after its first character: the blank one was never whole)
		ShowToast(TEXT("The blank character did not finish loading in this visit. Reset Head and Reset Body give its shapes."), 5.0);
		return;
	}
	FMwhCharacterDocument Blank = StartDocument;
	Blank.Name = MwhSave::NewName;
	Blank.FaceState = StartFaceState;
	Blank.BodyState = StartBodyState;
	Blank.Wardrobe.bValid = true;
	// (a new asset's view: Topology, the Studio lighting, the default background, the face; the quality and the overlay stay the visitor's)
	Blank.View = CaptureView();
	Blank.View.Environment = MwhSave::EnvironmentName(0);
	Blank.View.Background = FLinearColor::Gray;
	Blank.View.PreviewMaterial = MwhSave::NameOf(MwhSave::MaterialNames, int32(EPreviewMaterial::Topology));
	Blank.View.Camera = MwhSave::NameOf(MwhSave::CameraNames, int32(EMwhFraming::Face));
	TArray<FMwhFile> Files;
	FMwhFile& File = Files.AddDefaulted_GetRef();
	File.Name = FString(MwhSave::NewName) + TEXT(".mwh");
	FString Error;
	if (!MwhCharacterFile::Pack(Blank, File.Data, Error))
	{
		ShowToast(FString::Printf(TEXT("The new character could not be made: %s."), *Error), 5.0);
		return;
	}
	// (put on as the file it stands for: the importer's hold, its history entry)
	ImportFiles(MoveTemp(Files), FString(), EImportFrom::New);
}

// -------------------------------------------------------------------------------------------------------------------
// The view a character's file keeps

FMwhViewSettings AMwhSculptPlayerController::CaptureView() const
{
	FMwhViewSettings View;
	View.bValid = true;
	View.Environment = MwhSave::EnvironmentName(GetEnvironment());
	View.Background = GetBackgroundColor();
	View.PreviewMaterial = MwhSave::NameOf(MwhSave::MaterialNames, int32(PreviewMaterial));
	View.Camera = MwhSave::NameOf(MwhSave::CameraNames, int32(FramingAfterHold.Get(Framing)));
	View.Quality = MwhSave::NameOf(MwhSave::QualityNames, QualityProfile);
	View.bOverlay = bOverlayShown;
	View.bFaceBones = bDebugFaceBones;
	View.bBodyBones = bDebugBodyBones;
	View.FaceBoneSize = DebugFaceBoneSize;
	View.BodyBoneSize = DebugBodyBoneSize;
	return View;
}

void AMwhSculptPlayerController::ApplyView(const FMwhViewSettings& View)
{
	if (!View.bValid)
	{
		return;
	}
	// (set past the controller's own setters, as a character's light rotation is: the change belongs to the import's or the undo's one step)
	if (UMwhStageSubsystem* Stage = GetStage())
	{
		const int32 Environment = UMwhStageSubsystem::FindEnvironment(View.Environment);
		if (Environment != INDEX_NONE && Environment != Stage->GetEnvironment())
		{
			Stage->SetEnvironment(Environment);
		}
		BackgroundColor = View.Background;
		Stage->SetBackgroundColor(BackgroundColor);
	}
	const int32 Material = MwhSave::ValueOf(MwhSave::MaterialNames, View.PreviewMaterial);
	if (Material != INDEX_NONE && EPreviewMaterial(Material) != PreviewMaterial)
	{
		SetPreviewMaterial(EPreviewMaterial(Material));
	}
	// (the page's simplified view has its own quality)
	const int32 Quality = MwhSave::ValueOf(MwhSave::QualityNames, View.Quality);
	if (Quality != INDEX_NONE && Quality != QualityProfile && !IsSimplifiedView())
	{
		SetQualityProfile(Quality);
	}
	bOverlayShown = View.bOverlay;
	bDebugFaceBones = View.bFaceBones;
	bDebugBodyBones = View.bBodyBones;
	DebugFaceBoneSize = View.FaceBoneSize;
	DebugBodyBoneSize = View.BodyBoneSize;
	// (a camera the visitor moved from the same framing stays where it is)
	const int32 Camera = MwhSave::ValueOf(MwhSave::CameraNames, View.Camera);
	FramingAfterHold.Reset();
	if (Camera != INDEX_NONE && EMwhFraming(Camera) != Framing)
	{
		FramingAfterHold = EMwhFraming(Camera);
	}
}

void AMwhSculptPlayerController::TakeFramingAfterHold()
{
	if (FramingAfterHold.IsSet())
	{
		const EMwhFraming Wanted = FramingAfterHold.GetValue();
		FramingAfterHold.Reset();
		// (no camera step of its own in the history)
		TGuardValue<bool> Restoring(bRestoringHistory, true);
		FrameCreator(Wanted);
	}
}

void AMwhSculptPlayerController::DescribeDocument(FMwhCharacterDocument& OutDocument) const
{
	OutDocument.Name = CharacterName;
	OutDocument.bHasLightRotation = true;
	OutDocument.LightRotation = GetLightRotation();
	OutDocument.View = CaptureView();
}

// -------------------------------------------------------------------------------------------------------------------
// The copy on this browser

uint32 AMwhSculptPlayerController::LightingKey() const
{
	return HashCombineFast(HashCombineFast(GetTypeHash(GetEnvironment()), GetTypeHash(GetLightRotation())), GetTypeHash(GetBackgroundColor()));
}

void AMwhSculptPlayerController::TickAutosave()
{
	const float Quiet = MwhSave::CVarAutosaveSeconds.GetValueOnGameThread();
	const bool bUnsaved = IsUnsaved();
	const uint32 Lighting = LightingKey();
	if (Quiet <= 0.f || bAutosaveUnderWay || LibraryStates.Contains(CharacterState)
		|| (CharacterState == KeptState && bUnsaved == bKeptUnsaved && Lighting == KeptLighting) || !MwhPage::KeepsCharacters())
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	if (CharacterState != QuietState || Lighting != QuietLighting || IsPointerDown())
	{
		QuietState = CharacterState;
		QuietLighting = Lighting;
		QuietSince = Now;
	}
	AMwhLiveFace* Face = GetFace();
	if (Now - QuietSince < double(Quiet) || !Face || !IsCharacterSettled() || IsHistoryBusy() || IsImporting() || IsExporting())
	{
		return;
	}
	// (the shapes are read on the models' task and the file is packed on another: nothing of it waits on the game thread)
	const TSharedRef<FMwhCharacterDocument> Document = MakeShared<FMwhCharacterDocument>();
	Document->Look = Face->GetLook();
	Document->Wardrobe = Face->GetWardrobe();
	Document->Wardrobe.bValid = true;
	DescribeDocument(*Document);
	// (a rig it came with stays out: tens of MB after each edit)
	Document->bRigsLeftOut = Face->GetImportedHeadRig().IsValid() || Face->GetImportedBodyRig().IsValid();
	const bool bBody = Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Ready;
	const int32 State = CharacterState;
	bAutosaveUnderWay = true;
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	Face->RunModelJob([Document, bBody](FMwhFaceModel& FaceModel, FMwhBodyModel* BodyModel, FMwhFaceRig&)
		{
			Document->FaceState = FaceModel.SerializeCommitted();
			if (bBody && BodyModel)
			{
				Document->BodyState = BodyModel->SerializeCommitted();
			}
		},
		[Weak, Document, State, bUnsaved, Lighting]()
		{
			if (AMwhSculptPlayerController* Self = Weak.Get())
			{
				Self->WriteKept(Document, State, bUnsaved, Lighting);
			}
		});
}

void AMwhSculptPlayerController::WriteKept(const TSharedRef<FMwhCharacterDocument>& Document, int32 State, bool bUnsaved, uint32 Lighting)
{
	if (State != CharacterState)
	{
		bAutosaveUnderWay = false;   // (an edit came meanwhile: the look and the shapes may be of two moments; the next quiet moment takes it)
		return;
	}
	const TSharedPtr<FMwhSavedCharacter> Saved = MyCharacters.Find(MineId);
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	UE::Tasks::Launch(UE_SOURCE_LOCATION, [Weak, Document, State, bUnsaved, Lighting, MineKey = Saved.IsValid() ? Saved->Key : FString()]()
		{
			const double Start = FPlatformTime::Seconds();
			TArray<uint8> Bytes;
			FString Error;
			const bool bKept = MwhCharacterFile::Pack(*Document, Bytes, Error) && MwhPage::KeepCharacter(Document->Name, bUnsaved, Bytes, MineKey);
			const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
			AsyncTask(ENamedThreads::GameThread, [Weak, State, bUnsaved, Lighting, bKept, Ms, Size = Bytes.Num(), Error]()
				{
					AMwhSculptPlayerController* Self = Weak.Get();
					if (!Self)
					{
						return;
					}
					// (one that could not be kept is not tried again until the next edit)
					Self->bAutosaveUnderWay = false;
					Self->KeptState = State;
					Self->bKeptUnsaved = bUnsaved;
					Self->KeptLighting = Lighting;
					MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_KEPT ok=%d state=%d unsaved=%d bytes=%d task_ms=%.0f %s"), bKept ? 1 : 0, State, bUnsaved ? 1 : 0, Size, Ms, *Error));
				});
		});
}

void AMwhSculptPlayerController::OpenKeptCharacter()
{
	if (KeptName.IsEmpty() || bOpeningKept)
	{
		return;
	}
	if (IsImporting() || IsExporting() || IsHolding())
	{
		ShowToast(TEXT("The character is still being put together. Try again in a moment."), 3.0);
		return;
	}
	// (its file comes as a picked one does: TickIO)
	bOpeningKept = true;
	MwhPage::OpenKeptCharacter();
}

// -------------------------------------------------------------------------------------------------------------------
// Pictures

void AMwhSculptPlayerController::TakePicture()
{
	if (IsTakingPicture())
	{
		return;
	}
	const AMwhLiveFace* Face = GetFace();
	if (!Face || !IsViewReady() || IsHolding() || !GEngine || !GEngine->GameViewport)
	{
		ShowToast(TEXT("The character is still being put together. Try again in a moment."), 3.0);
		return;
	}
	AskForFrame();
}

void AMwhSculptPlayerController::AskForFrame()
{
	if (!GEngine || !GEngine->GameViewport)
	{
		PictureItems.Reset();
		return;
	}
	// (as the hold's frozen frame is taken: read back at the end of this frame, before the panel is drawn, the HUD's own lines left out of it)
	bPicturePending = true;
	PictureAskedAt = FPlatformTime::Seconds();
	PictureShotHandle = GEngine->GameViewport->OnScreenshotCaptured().AddWeakLambda(this, [this](int32 Width, int32 Height, const TArray<FColor>& Pixels)
		{
			OnPictureCaptured(Width, Height, Pixels);
		});
	FScreenshotRequest::RequestScreenshot(/*bInShowUI*/ false);
}

bool AMwhSculptPlayerController::AskPicture(FPictureTaker Taker)
{
	if (IsTakingPicture() || !GetFace() || !IsViewReady() || IsHolding() || !GEngine || !GEngine->GameViewport)
	{
		return false;
	}
	TakePicture();
	PictureTaker = MoveTemp(Taker);
	return true;
}

void AMwhSculptPlayerController::EndPictureCapture()
{
	PictureTaker = nullptr;
	if (GEngine && GEngine->GameViewport && PictureShotHandle.IsValid())
	{
		GEngine->GameViewport->OnScreenshotCaptured().Remove(PictureShotHandle);
	}
	PictureShotHandle.Reset();
	bPicturePending = false;
}

void AMwhSculptPlayerController::OnPictureCaptured(int32 Width, int32 Height, const TArray<FColor>& Pixels)
{
	if (!bPicturePending)
	{
		return;
	}
	const FPictureTaker Taker = MoveTemp(PictureTaker);
	EndPictureCapture();
	if (!PictureItems.IsEmpty())
	{
		KeepPicture(Width, Height, Pixels);
		return;
	}
	if (Width <= 0 || Height <= 0 || Pixels.Num() != Width * Height)
	{
		if (Taker)
		{
			return;
		}
		ShowToast(TEXT("The picture could not be taken. Try again."), 3.0);
		return;
	}
	// (the character stands in the middle of what the panel leaves: ViewCentreShift)
	const bool bBesidePanel = MwhSave::CVarPictureBesidePanel.GetValueOnGameThread() != 0;
	const int32 Columns = bBesidePanel ? FMath::Clamp(FMath::RoundToInt32(double(Width) * (1.0 + double(ViewCentreShift()))), 1, Width) : Width;
	const TSharedRef<TArray<FColor>> Cut = MakeShared<TArray<FColor>>();
	Cut->SetNumUninitialized(Columns * Height);
	for (int32 Row = 0; Row < Height; ++Row)
	{
		FMemory::Memcpy(Cut->GetData() + int64(Row) * Columns, Pixels.GetData() + int64(Row) * Width, SIZE_T(Columns) * sizeof(FColor));
	}
	if (Taker)
	{
		Taker(Cut, Columns, Height);
		return;
	}
	FModuleManager::Get().LoadModule(TEXT("ImageWrapper"));   // (loaded here: the task may not)
	bPictureWriting = true;
	const FString FileName = MwhExport::SafeFileName(CharacterName) + TEXT(".png");
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	UE::Tasks::Launch(UE_SOURCE_LOCATION, [Weak, Cut, Columns, Height, FileName]()
		{
			TArray<uint8> Png;
			bool bOk = MwhExport::EncodeOpaquePng(*Cut, Columns, Height, Png);
			if (bOk && MwhPage::CanTransferFiles())
			{
				bOk = MwhPage::Download(FileName, TEXT("image/png"), Png.GetData(), Png.Num());
			}
			else if (bOk)
			{
				const FString Directory = FPaths::ProjectSavedDir() / TEXT("MwhIO/export");
				IFileManager::Get().MakeDirectory(*Directory, true);
				bOk = FFileHelper::SaveArrayToFile(Png, *(Directory / FileName));
			}
			AsyncTask(ENamedThreads::GameThread, [Weak, Columns, Height, FileName, bOk, Size = Png.Num()]()
				{
					if (AMwhSculptPlayerController* Self = Weak.Get())
					{
						Self->bPictureWriting = false;
						Self->ShowToast(bOk ? FString::Printf(TEXT("Picture saved: %s (%d x %d)"), *FileName, Columns, Height)
							: FString(TEXT("The picture could not be saved. Try again.")), 3.0);
						MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PICTURE ok=%d %s %dx%d bytes=%d"), bOk ? 1 : 0, *FileName, Columns, Height, Size));
					}
				});
		});
}

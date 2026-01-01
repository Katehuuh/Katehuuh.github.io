// Import and export (Docs/IMPORT_EXPORT.md): the controller's part. Files come in from the page's picker and drop (or a script's paths) and
// become the character on screen, held like a preset (the character shown stays, frozen, until the imported one is complete); the
// Export tab's tools gather what they need (the DNAs from the models' task, the skin's maps from the GPU) and offer the files.

#include "MwhSculptPlayerController.h"

#include "Async/Async.h"
#include <atomic>
#include "DNAReader.h"
#include "DNAUtils.h"
#include "Dom/JsonObject.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhBodyTypes.h"
#include "MwhDnaIO.h"
#include "MwhExport.h"
#include "MwhFaceAppearance.h"
#include "MwhFaceRig.h"
#include "MwhIOUtil.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhShareLink.h"
#include "MwhSkinSynthesis.h"
#include "MwhStage.h"
#include "MwhTextureReadback.h"
#include "MwhZip.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Tasks/Task.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhIO, Log, All);

// -------------------------------------------------------------------------------------------------------------------
// The jobs

struct AMwhSculptPlayerController::FImportJob
{
	FMwhImportPlan Plan;
	double Start = 0.0;
	double StageStart = 0.0;
	/** The hold has frozen the picture: the work may begin */
	bool bStarted = false;
	/** The character on screen was changed (a failure then goes back through the history) */
	bool bChanged = false;
	/** The history entry the import pushed (0: none was pushed); a failure takes back only that one */
	int32 HistoryId = 0;
	enum class EStage : uint8 { WaitBody, Validate, Body, BodyWait, Face, FaceWait, Tone, Apply };
	EStage Stage = EStage::WaitBody;
	FString Text = TEXT("starting");
	bool bValidateAsked = false;
	bool bValidateDone = false;
	FString ValidateError;
	bool bBodyFitDone = false;
	FString BodyFitError;
	bool bFaceFitDone = false;
	FString FaceFitError;
	bool bToneAsked = false;
	bool bToneDone = false;
	TWeakObjectPtr<UMwhFaceTextureSet> ToneSet;
	FVector2f Tone = FVector2f(0.5f, 0.5f);
};

struct AMwhSculptPlayerController::FExportJob
{
	FExportOptions Options;
	FString Name;
	double Start = 0.0;
	enum class EStage : uint8 { WaitBody, Capture, Model, Textures, Encode, Deliver };
	EStage Stage = EStage::WaitBody;
	FString Text = TEXT("starting");
	/** What the model task made (its thread writes it, the game thread reads it after Done) */
	struct FModelResult
	{
		std::atomic<bool> bDone{ false };
		FString Error;
		TArray<uint8> HeadDna;
		TArray<uint8> BodyDna;
		TArray<uint8> Glb;
	};
	TSharedPtr<FModelResult> Model;
	bool bModelAsked = false;
	TArray<uint8> Mwh;
	/** The maps: the albedo's high frequency, the normal and the cavity as read from the GPU, then the three PNG files */
	TArray<FColor> AlbedoSource, NormalSource, CavitySource;
	int32 MapSize = 0;
	FMwhSkinTone Tone;
	int32 MapIndex = 0;
	struct FPngResult
	{
		std::atomic<bool> bDone{ false };
		bool bOk = false;
		TArray<uint8> Albedo, Normal, Cavity;
	};
	TSharedPtr<FPngResult> Png;
	/** When the wait for the maps' full resolution began (0: not yet) */
	double StreamStart = 0.0;
	/** The next time the maps may be read again (a read that found the albedo without its detail is tried again a moment later) */
	double NextReadAt = 0.0;
	/** The albedo's detail ratio at the last read (-1: none yet; MwhExport::DetailRatio) */
	float LastDetail = -1.f;
	/** The maps were read before their full resolution was in (they would not load in time): the message says so */
	bool bMapsPartial = false;
};

/** The high-frequency texture variant a legacy import's fit runs with (what a new character has in Epic's migration); -1: the one the face has */
static TAutoConsoleVariable<int32> CVarLegacyVariant(TEXT("mwh.Import.LegacyVariant"), 0,
	TEXT("Legacy import: the face texture variant the DNA fit runs with (0: a new character's, as Epic's migration; -1: the current one). The mapped index is set afterwards"),
	ECVF_Default);

/** How a DNA import (not the legacy one) aligns the head to the DNA's: 0 none, 1 translation, 2 rotation and translation, 3 scaling and translation, 4 all three */
static TAutoConsoleVariable<int32> CVarDnaAlignment(TEXT("mwh.Import.DnaAlignment"), -1,
	TEXT("DNA import: how the head is aligned to the DNA's (-1 auto: none for a head that already sits as a MetaHuman's does, else all three; 0 none, 1 translation, "
		"2 rotation and translation, 3 scaling and translation, 4 all three: the Creator's From DNA default)"),
	ECVF_Default);

namespace MwhIOImpl
{
	bool ReadLocalFiles(TConstArrayView<FString> Paths, TArray<FMwhFile>& Out, FString& OutSkipped, FString& OutError)
	{
		IFileManager& Files = IFileManager::Get();
		auto Load = [&Out, &OutError](const FString& File)
		{
			FMwhFile& Entry = Out.AddDefaulted_GetRef();
			Entry.Name = File;
			if (!FFileHelper::LoadFileToArray(Entry.Data, *File))
			{
				OutError = FString::Printf(TEXT("%s cannot be read."), *File);
				return false;
			}
			return true;
		};
		// (a folder's files of other kinds are left out and counted by extension, as the page's file reader does: {"uasset": 12})
		TMap<FString, int32> Skipped;
		for (const FString& Path : Paths)
		{
			if (!Files.DirectoryExists(*Path))
			{
				if (!Load(Path))
				{
					return false;
				}
				continue;
			}
			TArray<FString> Found;
			Files.FindFilesRecursive(Found, *Path, TEXT("*.*"), /*Files*/ true, /*Directories*/ false);
			for (const FString& File : Found)
			{
				const FString Ext = FPaths::GetExtension(File).ToLower();
				if (Ext != TEXT("dna") && Ext != TEXT("json") && Ext != TEXT("mwh") && Ext != TEXT("zip"))
				{
					++Skipped.FindOrAdd(Ext.IsEmpty() ? FString(TEXT("other")) : Ext);
				}
				else if (!Load(File))
				{
					return false;
				}
			}
		}
		FString Text;
		for (const TPair<FString, int32>& Pair : Skipped)
		{
			Text += FString::Printf(TEXT("%s\"%s\": %d"), Text.IsEmpty() ? TEXT("{") : TEXT(", "), *Pair.Key, Pair.Value);
		}
		OutSkipped = Text.IsEmpty() ? FString() : Text + TEXT("}");
		return true;
	}

	FString MimeOf(const FString& FileName)
	{
		const FString Ext = FPaths::GetExtension(FileName).ToLower();
		if (Ext == TEXT("zip")) { return TEXT("application/zip"); }
		if (Ext == TEXT("glb")) { return TEXT("model/gltf-binary"); }
		if (Ext == TEXT("png")) { return TEXT("image/png"); }
		if (Ext == TEXT("json")) { return TEXT("application/json"); }
		return TEXT("application/octet-stream");
	}
}

// -------------------------------------------------------------------------------------------------------------------
// Messages and the tick

void AMwhSculptPlayerController::SetIOMessage(const FString& Message, bool bError, bool bFromImport)
{
	IOMessage = Message;
	bIOError = bError;
	bIOFromImport = bFromImport;
	if (!Message.IsEmpty())
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_IO %s %s"), bError ? TEXT("error") : TEXT("ok"), *Message.Replace(TEXT("\n"), TEXT(" | "))));
	}
}

FString AMwhSculptPlayerController::GetIOStatus() const
{
	if (bFilesReading)
	{
		return FilesProgress;
	}
	if (ImportJob.IsValid())
	{
		return FString::Printf(TEXT("Importing %s: %s, %.0f s"), *ImportJob->Plan.Name, *ImportJob->Text, FPlatformTime::Seconds() - ImportJob->Start);
	}
	if (ExportJob.IsValid())
	{
		return FString::Printf(TEXT("Exporting %s: %s, %.0f s"), *ExportJob->Name, *ExportJob->Text, FPlatformTime::Seconds() - ExportJob->Start);
	}
	return FString();
}

void AMwhSculptPlayerController::TickIO()
{
	if (MwhPage::CanTransferFiles())
	{
		TArray<FMwhFile> Files;
		FString Skipped, Progress;
		switch (MwhPage::PollFiles(Files, Skipped, Progress))
		{
		case MwhPage::EFilesState::Reading:
			bFilesReading = true;
			FilesProgress = Progress;
			break;
		case MwhPage::EFilesState::Ready:
			bFilesReading = false;
			ImportFiles(MoveTemp(Files), Skipped);
			break;
		case MwhPage::EFilesState::Failed:
			bFilesReading = false;
			SetIOMessage(Progress, true, true);
			break;
		default:
			bFilesReading = false;
			break;
		}
		if (MwhPage::IsFileDragOver() && !IsImporting())
		{
			ShowToast(TEXT("Drop the files to import a MetaHuman"), 0.4);
		}
	}
	TickImportJob();
	TickExportJob();
}

void AMwhSculptPlayerController::PickImportFiles(bool bFolder)
{
	if (!MwhPage::CanTransferFiles())
	{
		SetIOMessage(TEXT("Choosing files needs the web page. A native run takes paths (mwh.import <paths>)."), true, true);
		return;
	}
	MwhPage::PickFiles(bFolder);
}

// -------------------------------------------------------------------------------------------------------------------
// Import

void AMwhSculptPlayerController::ImportFiles(TArray<FMwhFile>&& Files, const FString& Skipped)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || !IsViewReady())
	{
		SetIOMessage(TEXT("The Creator is still starting up. Try again in a moment."), true, true);
		ShowToast(TEXT("The Creator is still starting up. Drop the files again in a moment."), 4.0);
		return;
	}
	if (ImportJob.IsValid() || ExportJob.IsValid())
	{
		SetIOMessage(TEXT("Another import or export is still running. Wait for it to finish."), true, true);
		ShowToast(TEXT("Another import or export is still running."), 3.0);
		return;
	}
	if (IsHolding())
	{
		// (a preset or a history step is being put together under the frozen frame: the import would start without its history entry)
		SetIOMessage(TEXT("The character is still being put together. Import the files again in a moment."), true, true);
		ShowToast(TEXT("The character is still being put together. Try again in a moment."), 3.0);
		return;
	}
	const bool bHadFiles = Files.Num() > 0;
	FMwhImportPlan Plan = MwhImport::Plan(MoveTemp(Files));
	if (!Plan.IsOk())
	{
		// (files the page left out of its list: Unreal assets, meshes)
		FString Why = Plan.Error;
		if (Skipped.Contains(TEXT("uasset")) || Skipped.Contains(TEXT("uexp")))
		{
			Why = MwhImport::UassetMessage();
		}
		else if (Skipped.Contains(TEXT("fbx")) || Skipped.Contains(TEXT("obj")) || Skipped.Contains(TEXT("glb")) || Skipped.Contains(TEXT("gltf")))
		{
			Why = MwhImport::MeshMessage();
		}
		else if (Skipped.Contains(TEXT("toobig")) || Skipped.Contains(TEXT("toomuch")))
		{
			// (the page names each file it left out for its size: "toobig: big.dna (650 MB) x 1"; and each it left out because the files
			// together are over what one import reads into memory: "toomuch: d.zip (900 MB) x 1")
			TArray<FString> Parts, Big, Over;
			Skipped.ParseIntoArray(Parts, TEXT(", "));
			for (FString& Part : Parts)
			{
				TArray<FString>* Into = Part.RemoveFromStart(TEXT("toobig: ")) ? &Big : Part.RemoveFromStart(TEXT("toomuch: ")) ? &Over : nullptr;
				if (Into)
				{
					const int32 Times = Part.Find(TEXT(" x "), ESearchCase::CaseSensitive, ESearchDir::FromEnd);
					Into->Add(Times == INDEX_NONE ? Part : Part.Left(Times));
				}
			}
			const FString Names = FString::Join(Big, TEXT(", "));
			if (!Big.IsEmpty())
			{
				Why = bHadFiles || !Over.IsEmpty() ? Why + FString::Printf(TEXT(" %s was left out: it is over 600 MB."), *Names)
					: FString::Printf(TEXT("%s is over 600 MB and was left out: a MetaHuman's DNA file is about 75 MB. Bring a smaller file."), *Names);
			}
			if (!Over.IsEmpty())
			{
				Why += FString::Printf(TEXT(" %s was left out: the files of one import may hold 1.5 GB in all. Import fewer files at a time."), *FString::Join(Over, TEXT(", ")));
			}
		}
		else if (!Skipped.IsEmpty() && !bHadFiles)
		{
			// (nothing the importer reads was among them: say what it does read)
			Why = MwhImport::UnreadableMessage();
		}
		SetIOMessage(Why, true, true);
		ShowToast(TEXT("Nothing was imported: see the Import panel"), 4.0);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_IMPORT failed %s"), *Why));
		++ImportsFinished;
		return;
	}
	CharacterName = Plan.Name;
	SetIOMessage(FString(), false, true);
	const FString Label = Plan.Name;
	UE_LOGF(LogMwhIO, Display, "MWH import %ls: %ls", *Plan.Name, *Plan.Summary);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_IMPORT start %s kind=%d (%s)"), *Plan.Name, int32(Plan.Kind), *Plan.Summary));
	ImportJob = MakeShared<FImportJob>();
	ImportJob->Plan = MoveTemp(Plan);
	ImportJob->Start = FPlatformTime::Seconds();
	ImportJob->StageStart = ImportJob->Start;
	// (the history: the character as it is, before the import takes its place; Ctrl+Z comes back)
	const int32 TopBefore = UndoStack.IsEmpty() ? 0 : UndoStack.Last().Id;
	BeginEdit(FString::Printf(TEXT("Import %s"), *Label), true, /*bWholeCharacter*/ true);
	ImportJob->HistoryId = !UndoStack.IsEmpty() && UndoStack.Last().Id != TopBefore ? UndoStack.Last().Id : 0;
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	BeginHold(Label, [Weak]()
		{
			if (AMwhSculptPlayerController* Self = Weak.Get(); Self && Self->ImportJob.IsValid())
			{
				Self->ImportJob->bStarted = true;
			}
		});
}

void AMwhSculptPlayerController::FinishImport(FString Message, bool bError)
{
	if (!ImportJob.IsValid())
	{
		return;
	}
	const bool bChanged = ImportJob->bChanged;
	const int32 HistoryId = ImportJob->HistoryId;
	const double Seconds = FPlatformTime::Seconds() - ImportJob->Start;
	ImportJob.Reset();
	++ImportsFinished;
	++CharacterEdits;
	if (bError)
	{
		// (what was changed before it failed is taken back, without a redo step; the hold ends by itself once the old character is back,
		// and the history keeps no entry for an import that did not happen. Only the import's own entry: one it did not push, a step
		// before it, stays)
		if (!UndoStack.IsEmpty() && HistoryId != 0 && UndoStack.Last().Id == HistoryId)
		{
			const FHistoryEntry Entry = UndoStack.Pop();
			if (bChanged)
			{
				RestoreHistory(Entry);
			}
		}
	}
	else
	{
		AppliedPreset = INDEX_NONE;
	}
	SetIOMessage(Message, bError, true);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_IMPORT %s seconds=%.2f"), bError ? TEXT("failed") : TEXT("done"), Seconds));
	ShowToast(bError ? TEXT("The import failed: see the Import panel") : TEXT("Imported"), 3.0);
}

void AMwhSculptPlayerController::TickImportJob()
{
	if (!ImportJob.IsValid() || !ImportJob->bStarted)
	{
		return;
	}
	using EStage = FImportJob::EStage;
	FImportJob& Job = *ImportJob;
	AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready)
	{
		FinishImport(TEXT("The face stopped working during the import."), true);
		return;
	}
	const double Now = FPlatformTime::Seconds();
	const EMwhImportKind Kind = Job.Plan.Kind;
	auto Go = [&Job, Now](EStage Stage, const TCHAR* Text)
	{
		Job.Stage = Stage;
		Job.StageStart = Now;
		Job.Text = Text;
	};
	// (the reason is copied: it is often a member of the job, which FinishImport ends; a reference to it would be read after it is freed,
	//  which showed as a garbled message for a damaged DNA file)
	auto Fail = [this](FString Why) { FinishImport(MoveTemp(Why), true); };
	TWeakPtr<FImportJob> WeakJob = ImportJob;

	switch (Job.Stage)
	{
	case EStage::WaitBody:
	{
		Job.Text = TEXT("waiting for the body");
		Face->LoadBody();
		if (Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Failed)
		{
			Fail(TEXT("The body could not be loaded, so the import was stopped. Reload the page and try again."));
			return;
		}
		if (Face->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Ready || Face->IsBusy())
		{
			return;
		}
		if (Kind == EMwhImportKind::Character)
		{
			// (the states are tried on a copy before anything on screen changes: a damaged one is refused and the character stays)
			Go(EStage::Validate, TEXT("checking the character file"));
		}
		else if (Kind == EMwhImportKind::Legacy)
		{
			Go(Job.Plan.Migration.BodyType != INDEX_NONE ? EStage::Body : EStage::Face, Job.Plan.Migration.BodyType != INDEX_NONE ? TEXT("setting the body") : TEXT("fitting the head"));
		}
		else
		{
			Go(Job.Plan.BodyDna.IsValid() ? EStage::Body : EStage::Face, Job.Plan.BodyDna.IsValid() ? TEXT("fitting the body") : TEXT("fitting the head"));
		}
		return;
	}
	case EStage::Validate:
	{
		if (!Job.bValidateAsked)
		{
			Job.bValidateAsked = true;
			Face->ValidateStates(Job.Plan.Document.FaceState, Job.Plan.Document.BodyState, [WeakJob](const FString& Why)
				{
					if (const TSharedPtr<FImportJob> J = WeakJob.Pin())
					{
						J->ValidateError = Why;
						J->bValidateDone = true;
					}
				});
			return;
		}
		if (!Job.bValidateDone)
		{
			return;
		}
		if (!Job.ValidateError.IsEmpty())
		{
			Fail(Job.ValidateError);
			return;
		}
		Go(EStage::Apply, TEXT("putting the character on"));
		return;
	}
	case EStage::Body:
	{
		if (Face->IsBusy())
		{
			return;
		}
		Job.bChanged = true;
		if (Kind == EMwhImportKind::Legacy)
		{
			Face->SetBodyType(Job.Plan.Migration.BodyType);
		}
		else
		{
			Face->ImportBodyDna(Job.Plan.BodyDna, [WeakJob](const FString& Error)
				{
					if (const TSharedPtr<FImportJob> J = WeakJob.Pin())
					{
						J->bBodyFitDone = true;
						J->BodyFitError = Error;
					}
				});
		}
		Go(EStage::BodyWait, TEXT("fitting the body"));
		return;
	}
	case EStage::BodyWait:
	{
		if (Kind != EMwhImportKind::Legacy && !Job.bBodyFitDone)
		{
			return;
		}
		if (!Job.BodyFitError.IsEmpty())
		{
			Fail(Job.Plan.BodyName.IsEmpty() ? Job.BodyFitError : FString::Printf(TEXT("%s: %s"), *Job.Plan.BodyName, *Job.BodyFitError));
			return;
		}
		if (Face->IsBusy())
		{
			return;
		}
		Go(EStage::Face, TEXT("fitting the head"));
		return;
	}
	case EStage::Face:
	{
		if (!Job.Plan.HeadDna.IsValid())
		{
			Go(EStage::Apply, TEXT("finishing"));
			return;
		}
		if (Face->IsBusy())
		{
			return;
		}
		Job.bChanged = true;
		// the legacy migration does not align the head (it was made on the same model); the Creator's From DNA aligns scale, rotation and translation
		Face->ImportFaceDna(Job.Plan.HeadDna, Kind == EMwhImportKind::Legacy ? uint8(0) : CVarDnaAlignment.GetValueOnGameThread() < 0 ? uint8(255) : uint8(FMath::Clamp(CVarDnaAlignment.GetValueOnGameThread(), 0, 4)), /*bDropHighFrequency*/ false,
			Kind == EMwhImportKind::Legacy ? CVarLegacyVariant.GetValueOnGameThread() : INDEX_NONE, [WeakJob](const FString& Error)
			{
				if (const TSharedPtr<FImportJob> J = WeakJob.Pin())
				{
					J->bFaceFitDone = true;
					J->FaceFitError = Error;
				}
			});
		Go(EStage::FaceWait, TEXT("fitting the head to the DNA"));
		return;
	}
	case EStage::FaceWait:
	{
		if (!Job.bFaceFitDone)
		{
			return;
		}
		if (!Job.FaceFitError.IsEmpty())
		{
			Fail(Job.Plan.HeadName.IsEmpty() ? Job.FaceFitError : FString::Printf(TEXT("%s: %s"), *Job.Plan.HeadName, *Job.FaceFitError));
			return;
		}
		if (Face->IsBusy())
		{
			return;
		}
		Go(Kind == EMwhImportKind::Legacy ? EStage::Tone : EStage::Apply, Kind == EMwhImportKind::Legacy ? TEXT("matching the skin tone") : TEXT("finishing"));
		return;
	}
	case EStage::Tone:
	{
		const UMwhSkinModel* Model = GetSkinModel();
		if (!Model)
		{
			Fail(TEXT("The skin model is not loaded."));
			return;
		}
		MwhMigration::FResult& Migration = Job.Plan.Migration;
		if (!Job.bToneAsked)
		{
			Job.bToneAsked = true;
			Migration.FaceTextureIndex = MwhMigration::MapFaceTexture(Migration.HighFrequency, Model->NumTextures);
			if (!Face->GetAppearance())
			{
				Fail(TEXT("The skin is not ready."));
				return;
			}
			Face->GetAppearance()->WithTextureSet(Migration.FaceTextureIndex, [WeakJob](UMwhFaceTextureSet* Set)
				{
					if (const TSharedPtr<FImportJob> J = WeakJob.Pin())
					{
						J->ToneSet = Set;
						J->bToneDone = true;
					}
				});
			return;
		}
		if (!Job.bToneDone)
		{
			if (Now - Job.StageStart > 180.0)
			{
				Fail(TEXT("The skin texture set did not arrive (the download stalled). Try again."));
			}
			return;
		}
		const UMwhFaceTextureSet* Set = Job.ToneSet.Get();
		if (!Set || !MwhSkinSynthesis::ProjectMigrationTone(*Model, Migration.FaceTextureIndex, Set->LFComplement, Migration.SkinToneLinear, Job.Tone))
		{
			Fail(TEXT("The skin tone could not be matched (the skin texture set did not load)."));
			return;
		}
		Go(EStage::Apply, TEXT("putting the character on"));
		return;
	}
	case EStage::Apply:
	{
		if (Face->IsBusy())
		{
			return;
		}
		FString Message;
		if (Kind == EMwhImportKind::Character)
		{
			Job.bChanged = true;
			Face->LoadDocument(Job.Plan.Document);
			// (a character file brings its look: shown in Skin, as a preset is)
			ShowSkinMaterial();
			if (Job.Plan.Document.bHasLightRotation)
			{
				if (UMwhStageSubsystem* Stage = GetStage())
				{
					Stage->SetLightRotation(Job.Plan.Document.LightRotation);
				}
			}
			Message = FString::Printf(TEXT("Imported %s from %s."), *Job.Plan.Name, *Job.Plan.Summary);
		}
		else if (Kind == EMwhImportKind::Legacy)
		{
			Job.bChanged = true;
			MwhMigration::FResult& Migration = Job.Plan.Migration;
			FMwhCharacterDocument Doc;
			Doc.Name = Job.Plan.Name;
			Doc.Look = Migration.Look;
			FMwhSkinProperties& Skin = Doc.Look.SkinSettings.Skin;
			Skin.U = Job.Tone.X;
			Skin.V = Job.Tone.Y;
			Skin.FaceTextureIndex = Migration.FaceTextureIndex;
			if (const UMwhSkinModel* Model = GetSkinModel())
			{
				const FLinearColor ToneColor = MwhSkinSynthesis::ToneColor(*Model, Skin.U, Skin.V);
				Skin.BodyBias = MwhSkinSynthesis::BodyBias(ToneColor);
				Skin.BodyGain = MwhSkinSynthesis::BodyGain(Skin.U);
			}
			// (the underwear is the visitor's pick, as for a preset; the legacy file has none)
			const FMwhFaceLook& Current = Face->GetLook();
			Skin.UnderwearStyle = Current.SkinSettings.Skin.UnderwearStyle;
			Skin.bShowTopUnderwear = Current.SkinSettings.Skin.bShowTopUnderwear;
			Doc.Wardrobe = Migration.Wardrobe;
			// (it brings no garment: it wears the Sports Set, as a new character and a preset without clothes of their own do)
			if (Doc.Wardrobe.Outfit.Item.IsEmpty())
			{
				Doc.Wardrobe.Outfit.Item = MwhUnderwear::SportsSetItem();
			}
			Face->LoadDocument(Doc);
			ShowSkinMaterial();
			TArray<FString> Worn;
			for (int32 Slot = 0; Slot < MwhWardrobe::NumGroomSlots; ++Slot)
			{
				if (Doc.Wardrobe.Grooms.IsValidIndex(Slot) && !Doc.Wardrobe.Grooms[Slot].Item.IsEmpty())
				{
					Worn.Add(FString::Printf(TEXT("%s %s"), MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *Doc.Wardrobe.Grooms[Slot].Item));
				}
			}
			Message = FString::Printf(TEXT("Imported %s from %s.\nFace: fitted to the DNA. Body: %s. Skin: tone (%.2f, %.2f), face texture %d. Makeup, eyes and freckles from MigrationInfo.json.%s"),
				*Job.Plan.Name, *Job.Plan.Summary, Migration.BodyType != INDEX_NONE ? *Migration.BodyTypeName : TEXT("left as it was"), Skin.U, Skin.V,
				Skin.FaceTextureIndex, Worn.IsEmpty() ? TEXT("") : *(TEXT(" Grooms: ") + FString::Join(Worn, TEXT(", ")) + TEXT(".")));
		}
		else
		{
			// the DNA's shapes are in; the look stays as it was, with its geometry settings pushed to the model again
			Face->ReapplyLookGeometry();
			Message = FString::Printf(TEXT("Imported %s from %s.\nThe face and body shapes are the DNA's; the look (skin, eyes, hair) is as it was."), *Job.Plan.Name, *Job.Plan.Summary);
		}
		for (const FString& Note : Job.Plan.Notes)
		{
			Message += TEXT("\n") + Note;
		}
		FinishImport(Message, false);
		return;
	}
	}
}

// -------------------------------------------------------------------------------------------------------------------
// Export

bool AMwhSculptPlayerController::CaptureDocument(FMwhCharacterDocument& OutDocument) const
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready)
	{
		return false;
	}
	OutDocument = FMwhCharacterDocument();
	Face->CaptureDocument(OutDocument);
	OutDocument.Name = CharacterName;
	OutDocument.bHasLightRotation = true;
	OutDocument.LightRotation = GetLightRotation();
	return true;
}

void AMwhSculptPlayerController::StartExport(const FExportOptions& Options)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || !IsViewReady())
	{
		SetIOMessage(TEXT("The Creator is still starting up. Try again in a moment."), true, false);
		return;
	}
	if (ImportJob.IsValid() || ExportJob.IsValid())
	{
		SetIOMessage(TEXT("Another import or export is still running. Wait for it to finish."), true, false);
		return;
	}
	if (Options.Kind == FExportOptions::EKind::Dna && !Options.bDnaHead && !Options.bDnaBody)
	{
		SetIOMessage(TEXT("Turn on DNA Head or DNA Body: there is nothing to export."), true, false);
		return;
	}
	if (Options.Kind == FExportOptions::EKind::Geometry && !Options.bGeometryHead && !Options.bGeometryBody)
	{
		SetIOMessage(TEXT("Turn on Head or Body: there is nothing to export."), true, false);
		return;
	}
	ExportJob = MakeShared<FExportJob>();
	ExportJob->Options = Options;
	ExportJob->Name = MwhExport::SafeFileName(CharacterName);
	ExportJob->Start = FPlatformTime::Seconds();
	ExportJob->Model = MakeShared<FExportJob::FModelResult>();
	ExportJob->Png = MakeShared<FExportJob::FPngResult>();
	SetIOMessage(FString(), false, false);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EXPORT start %s kind=%d"), *ExportJob->Name, int32(Options.Kind)));
}

void AMwhSculptPlayerController::FinishExport(FString Message, bool bError)
{
	if (!ExportJob.IsValid())
	{
		return;
	}
	const double Seconds = FPlatformTime::Seconds() - ExportJob->Start;
	// (a model task or an encode still running writes into results this job owns: they stay alive until it is done)
	ExportJob.Reset();
	SetIOMessage(Message, bError, false);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EXPORT %s seconds=%.2f"), bError ? TEXT("failed") : TEXT("done"), Seconds));
	ShowToast(bError ? TEXT("The export failed: see the Export panel") : TEXT("Exported"), 3.0);
}

void AMwhSculptPlayerController::TickExportJob()
{
	if (!ExportJob.IsValid())
	{
		return;
	}
	using EStage = FExportJob::EStage;
	using EKind = FExportOptions::EKind;
	FExportJob& Job = *ExportJob;
	AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready)
	{
		FinishExport(TEXT("The face stopped working during the export."), true);
		return;
	}
	const EKind Kind = Job.Options.Kind;
	const bool bNeedsModel = Kind == EKind::Dna || Kind == EKind::Geometry || Kind == EKind::Dcc;
	const bool bNeedsMaps = Kind == EKind::Textures || Kind == EKind::Dcc;
	const bool bNeedsDocument = Kind == EKind::Character || Kind == EKind::Dcc;
	// the DNAs and the file need the face and the body as they are: nothing queued, the body there
	const bool bNeedsBody = bNeedsModel || bNeedsDocument;

	switch (Job.Stage)
	{
	case EStage::WaitBody:
	{
		Job.Text = TEXT("waiting for the character");
		if (bNeedsBody)
		{
			Face->LoadBody();
			if (Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Failed)
			{
				FinishExport(TEXT("The body could not be loaded, so the export was stopped. Reload the page and try again."), true);
				return;
			}
			if (Face->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Ready)
			{
				return;
			}
		}
		if (Face->IsBusy() || IsHolding())
		{
			return;
		}
		Job.Stage = EStage::Capture;
		return;
	}
	case EStage::Capture:
	{
		if (bNeedsDocument)
		{
			Job.Text = TEXT("saving the character");
			FMwhCharacterDocument Doc;
			FString Error;
			if (!CaptureDocument(Doc) || !MwhCharacterFile::Pack(Doc, Job.Mwh, Error))
			{
				FinishExport(FString::Printf(TEXT("The character could not be saved: %s"), *Error), true);
				return;
			}
		}
		Job.Stage = EStage::Model;
		return;
	}
	case EStage::Model:
	{
		if (!bNeedsModel)
		{
			Job.Stage = EStage::Textures;
			return;
		}
		if (!Job.bModelAsked)
		{
			Job.bModelAsked = true;
			Job.Text = Kind == EKind::Geometry ? TEXT("reading the meshes") : TEXT("making the DNA (the rig's joints take a while)");
			const FExportOptions& Options = Job.Options;
			const bool bDna = Kind == EKind::Dna || Kind == EKind::Dcc;
			const bool bGeometry = Kind == EKind::Geometry || Kind == EKind::Dcc;
			const bool bHeadDna = bDna && (Kind == EKind::Dcc || Options.bDnaHead);
			const bool bBodyDna = bDna && (Kind == EKind::Dcc || Options.bDnaBody);
			MwhExport::FGlbParts Parts;
			Parts.bHead = Kind == EKind::Dcc || Options.bGeometryHead;
			Parts.bBody = Kind == EKind::Dcc || Options.bGeometryBody;
			Parts.bMerged = Kind != EKind::Dcc && Options.bGeometryMerged;
			FMwhRigRequest Paths;
			Face->FillRigPaths(Paths);
			const TSharedPtr<FExportJob::FModelResult> Result = Job.Model;
			const FString Name = Job.Name;
			Face->RunModelJob(
				[Result, Paths, bDna, bGeometry, bHeadDna, bBodyDna, Parts, Name](FMwhFaceModel& FaceModel, FMwhBodyModel* Body, FMwhFaceRig& Rig)
				{
					TSharedPtr<IDNAReader> FaceDna, BodyDna;
					FString Error;
					if (bDna)
					{
						// the rig's DNAs: the state's with the predicted joint behaviour, aligned with the body
						FMwhRigRequest Request = Paths;
						Request.bPredict = true;
						if (!Rig.BuildDnas(Request, FaceModel, Body, FaceDna, BodyDna, Error))
						{
							Result->Error = Error.IsEmpty() ? TEXT("The face rig could not be made.") : Error;
							return;
						}
					}
					else
					{
						// the shapes only (the state's DNA, the body's)
						FaceDna = FaceModel.StateToDna();
						if (Body)
						{
							BodyDna = Body->BuildDna(Paths.BodyArchetypeDna, Error);
						}
					}
					if (bHeadDna)
					{
						if (!FaceDna || !MwhDna::WriteSource(*FaceDna, Result->HeadDna))
						{
							Result->Error = TEXT("The head DNA could not be written.");
							return;
						}
					}
					if (bBodyDna)
					{
						if (!BodyDna || !MwhDna::WriteSource(*BodyDna, Result->BodyDna))
						{
							Result->Error = TEXT("The body DNA could not be written.");
							return;
						}
					}
					if (bGeometry)
					{
						MwhExport::FGlbParts GlbParts = Parts;
						if (Body)
						{
							GlbParts.BodyToCombined = Body->BodyToCombinedLod0();
						}
						if (!MwhExport::BuildGlb(FaceDna.Get(), BodyDna.Get(), GlbParts, Name, Result->Glb, Error))
						{
							Result->Error = Error;
							return;
						}
					}
				},
				[Result]() { Result->bDone = true; });
			return;
		}
		if (!Job.Model->bDone)
		{
			return;
		}
		if (!Job.Model->Error.IsEmpty())
		{
			FinishExport(Job.Model->Error, true);
			return;
		}
		Job.Stage = EStage::Textures;
		return;
	}
	case EStage::Textures:
	{
		if (!bNeedsMaps)
		{
			Job.Stage = EStage::Deliver;
			return;
		}
		Job.Text = TEXT("reading the skin's maps");
		UTexture2D *Albedo = nullptr, *Normal = nullptr, *Cavity = nullptr;
		UMwhFaceAppearance* Appearance = Face->GetAppearance();
		if (!Appearance || !Appearance->GetShownMaps(Albedo, Normal, Cavity, Job.Tone, Job.MapIndex))
		{
			FinishExport(TEXT("The skin's textures are not loaded yet. Wait for the face to finish loading, then try again."), true);
			return;
		}
		// The maps stream in after the first view, and a streamed texture holds only its small mips until they are asked for: ask for all of
		// them and wait (a Shipping page read the first picture after the import and exported a blurred, dark map)
		{
			const double Now = FPlatformTime::Seconds();
			if (Job.StreamStart == 0.0)
			{
				Job.StreamStart = Now;
			}
			// (IsFullyStreamedIn is true for a texture whose streaming state is not set up yet: the resident mips of the GPU resource are the
			// truth, against the mips the cooked texture has)
			bool bAllIn = true;
			for (UTexture2D* Map : { Albedo, Normal, Cavity })
			{
				Map->SetForceMipLevelsToBeResident(10.f);
				bAllIn = Map->GetNumResidentMips() >= Map->GetNumMipsAllowed(false) && bAllIn;
			}
			if (!bAllIn)
			{
				if (Now - Job.StreamStart < 120.0)
				{
					Job.Text = FString::Printf(TEXT("loading the skin's maps at full resolution (%.0f s)"), Now - Job.StreamStart);
					return;
				}
				// (they would not load in two minutes: the maps are written as they are, and the message says so)
				Job.bMapsPartial = true;
			}

		}
		if (FPlatformTime::Seconds() < Job.NextReadAt)
		{
			return;
		}
		int32 W = 0, H = 0, W2 = 0, H2 = 0, W3 = 0, H3 = 0;
		if (!MwhReadback::ReadTexture(Albedo, Job.AlbedoSource, W, H) || !MwhReadback::ReadTexture(Normal, Job.NormalSource, W2, H2)
			|| !MwhReadback::ReadTexture(Cavity, Job.CavitySource, W3, H3))
		{
			FinishExport(TEXT("The skin's maps could not be read back from the graphics card."), true);
			return;
		}
		if (W != H || W != W2 || W != W3 || H != H2 || H != H3)
		{
			FinishExport(FString::Printf(TEXT("The skin's maps are not the same size (%dx%d, %dx%d, %dx%d)."), W, H, W2, H2, W3, H3), true);
			return;
		}
		Job.MapSize = W;
		// A Shipping page that exported soon after an import read the albedo without its detail (a smooth, dark picture: a detail ratio of 0.000,
		// then 0.440 a second later) although every mip was reported resident. How much fine detail a skin has is its own (0.22 for Aoi, 0.26 for
		// Ada, 0.44 natively), so no fixed share tells a partial read from a smooth skin: a read is taken once it has detail at all and two reads a
		// second apart agree (the maps stopped changing), or at once when it has as much detail as a full map shows. Up to a minute; a read that
		// still has no detail then is written as it is and the message says so.
		{
			const double Now = FPlatformTime::Seconds();
			const float Detail = MwhExport::DetailRatio(Job.AlbedoSource, W);
			const bool bMeasured = Detail >= 0.f;
			const bool bFlat = bMeasured && Detail < 0.05f;
			const bool bSteady = Job.LastDetail >= 0.f && FMath::Abs(Detail - Job.LastDetail) <= 0.02f * FMath::Max(Detail, Job.LastDetail);
			const bool bWait = bMeasured && (bFlat || (Detail < 0.25f && !bSteady));
			Job.LastDetail = Detail;
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EXPORT maps resident=%d,%d,%d of %d,%d,%d albedo_detail=%.3f seconds=%.1f%s"), Albedo->GetNumResidentMips(),
				Normal->GetNumResidentMips(), Cavity->GetNumResidentMips(), Albedo->GetNumMipsAllowed(false), Normal->GetNumMipsAllowed(false), Cavity->GetNumMipsAllowed(false),
				Detail, Now - Job.StreamStart, bWait ? TEXT(" (reading again)") : TEXT("")));
			if (bWait)
			{
				if (Now - Job.StreamStart < 60.0)
				{
					Job.NextReadAt = Now + 1.0;
					Job.Text = FString::Printf(TEXT("waiting for the skin's maps to load their detail (%.0f s)"), Now - Job.StreamStart);
					return;
				}
				Job.bMapsPartial = Job.bMapsPartial || bFlat;
			}
		}
		// the rest (the tone applied to the albedo, the normal's blue, the PNG files) is CPU work: off the game thread
		const TSharedPtr<FExportJob::FPngResult> Png = Job.Png;
		const int32 Size = Job.MapSize;
		TSharedPtr<TArray<FColor>> AlbedoSource = MakeShared<TArray<FColor>>(MoveTemp(Job.AlbedoSource));
		TSharedPtr<TArray<FColor>> NormalSource = MakeShared<TArray<FColor>>(MoveTemp(Job.NormalSource));
		TSharedPtr<TArray<FColor>> CavitySource = MakeShared<TArray<FColor>>(MoveTemp(Job.CavitySource));
		const FMwhSkinTone Tone = Job.Tone;
		Job.Text = FString::Printf(TEXT("making the %d px maps"), Size);
		// (the task holds what it writes: Png is shared with the job, which waits for its bDone)
		UE::Tasks::Launch(UE_SOURCE_LOCATION, [Png, Size, AlbedoSource, NormalSource, CavitySource, Tone]()
			{
				TArray<FColor> Albedo;
				MwhExport::BuildAlbedo(Tone, *AlbedoSource, Size, Albedo);
				MwhExport::RebuildNormal(*NormalSource);
				// (the cavity is one grey channel: red, copied to the others; EncodeOpaquePng sets every map's alpha)
				for (FColor& Pixel : *CavitySource)
				{
					Pixel.G = Pixel.B = Pixel.R;
				}
				Png->bOk = MwhExport::EncodeOpaquePng(Albedo, Size, Size, Png->Albedo) && MwhExport::EncodeOpaquePng(*NormalSource, Size, Size, Png->Normal)
					&& MwhExport::EncodeOpaquePng(*CavitySource, Size, Size, Png->Cavity);
				Png->bDone = true;
			});
		Job.Stage = EStage::Encode;
		return;
	}
	case EStage::Encode:
	{
		if (!Job.Png->bDone)
		{
			return;
		}
		if (!Job.Png->bOk)
		{
			FinishExport(TEXT("The skin's maps could not be written as PNG files."), true);
			return;
		}
		Job.Stage = EStage::Deliver;
		return;
	}
	case EStage::Deliver:
	{
		const FString& Name = Job.Name;
		TArray<MwhZip::FEntry> Files;
		// (moved in: the job ends here, and the maps and the DNAs are large)
		auto Add = [&Files](const FString& FileName, TArray<uint8>& Data) { Files.Add({ FileName, MoveTemp(Data) }); };
		FString ZipName;
		switch (Kind)
		{
		case EKind::Character:
			Add(Name + TEXT(".mwh"), Job.Mwh);
			break;
		case EKind::Dna:
			if (Job.Options.bDnaHead)
			{
				Add(Name + TEXT("_head.dna"), Job.Model->HeadDna);
			}
			if (Job.Options.bDnaBody)
			{
				Add(Name + TEXT("_body.dna"), Job.Model->BodyDna);
			}
			ZipName = Name + TEXT("_dna.zip");
			break;
		case EKind::Geometry:
			Add(Name + TEXT(".glb"), Job.Model->Glb);
			break;
		case EKind::Textures:
			Add(TEXT("Head_Basecolor.png"), Job.Png->Albedo);
			Add(TEXT("Head_Normal.png"), Job.Png->Normal);
			Add(TEXT("Head_Cavity.png"), Job.Png->Cavity);
			ZipName = Name + TEXT("_face_textures.zip");
			break;
		case EKind::Dcc:
		{
			// the Creator's DCC export layout (ExportManifest.json, head.dna, body.dna, Maps/), plus this port's own: the .mwh and the .glb
			Add(TEXT("head.dna"), Job.Model->HeadDna);
			Add(TEXT("body.dna"), Job.Model->BodyDna);
			Add(TEXT("Maps/Head_Basecolor.png"), Job.Png->Albedo);
			Add(TEXT("Maps/Head_Normal.png"), Job.Png->Normal);
			Add(TEXT("Maps/Head_Cavity.png"), Job.Png->Cavity);
			Add(Name + TEXT(".mwh"), Job.Mwh);
			Add(Name + TEXT(".glb"), Job.Model->Glb);
			TSharedRef<FJsonObject> Manifest = MakeShared<FJsonObject>();
			Manifest->SetStringField(TEXT("MetaHumanName"), CharacterName);
			Manifest->SetStringField(TEXT("ExportPluginVersion"), TEXT("MetaWebHuman 1"));
			Manifest->SetStringField(TEXT("ExportEngineVersion"), TEXT("5.9"));
			TSharedRef<FJsonObject> DnaObject = MakeShared<FJsonObject>();
			DnaObject->SetStringField(TEXT("Head"), TEXT("head.dna"));
			DnaObject->SetStringField(TEXT("Body"), TEXT("body.dna"));
			Manifest->SetObjectField(TEXT("Dna"), DnaObject);
			Manifest->SetStringField(TEXT("Thumbnail"), TEXT(""));
			TSharedRef<FJsonObject> Folders = MakeShared<FJsonObject>();
			Folders->SetStringField(TEXT("Maps"), TEXT("Maps"));
			Folders->SetStringField(TEXT("Masks"), TEXT("Masks"));
			Manifest->SetObjectField(TEXT("Folders"), Folders);
			TSharedRef<FJsonObject> FilesObject = MakeShared<FJsonObject>();
			FilesObject->SetArrayField(TEXT("Maps"), { MakeShared<FJsonValueString>(TEXT("Head_Basecolor.png")), MakeShared<FJsonValueString>(TEXT("Head_Cavity.png")),
				MakeShared<FJsonValueString>(TEXT("Head_Normal.png")) });
			FilesObject->SetArrayField(TEXT("Masks"), {});
			Manifest->SetObjectField(TEXT("Files"), FilesObject);
			// (this port's additions: the character file and the geometry that come with the package; the face texture index the maps were made for)
			Manifest->SetStringField(TEXT("MetaWebHumanCharacter"), Name + TEXT(".mwh"));
			Manifest->SetStringField(TEXT("MetaWebHumanGeometry"), Name + TEXT(".glb"));
			Manifest->SetNumberField(TEXT("FaceTextureIndex"), Job.MapIndex);
			Manifest->SetNumberField(TEXT("MapSize"), Job.MapSize);
			MwhZip::FEntry& Entry = Files.AddDefaulted_GetRef();
			Entry.Name = TEXT("ExportManifest.json");
			MwhIO::AppendUtf8(Entry.Data, MwhIO::PrettyJson(Manifest));
			ZipName = Name + TEXT("_dcc.zip");
			break;
		}
		}
		// one file as it is; several in one ZIP (a page that downloads many files at once is asked by the browser to allow it)
		TArray<TPair<FString, TArray<uint8>>> Outputs;
		if (Files.Num() == 1 && (ZipName.IsEmpty() || Kind == EKind::Dna))
		{
			Outputs.Add({ Files[0].Name, MoveTemp(Files[0].Data) });
		}
		else
		{
			TArray<uint8> Zip;
			if (!MwhZip::Write(Files, Zip, /*bDeflate*/ Kind != EKind::Textures))
			{
				FinishExport(TEXT("The files could not be packed."), true);
				return;
			}
			Outputs.Add({ ZipName.IsEmpty() ? Name + TEXT(".zip") : ZipName, MoveTemp(Zip) });
		}
		TArray<FString> Delivered;
		for (const TPair<FString, TArray<uint8>>& Output : Outputs)
		{
			bool bOk = false;
			if (!Job.Options.Directory.IsEmpty() || !MwhPage::CanTransferFiles())
			{
				const FString Directory = Job.Options.Directory.IsEmpty() ? FPaths::ProjectSavedDir() / TEXT("MwhIO/export") : Job.Options.Directory;
				IFileManager::Get().MakeDirectory(*Directory, true);
				const FString Path = Directory / Output.Key;
				bOk = FFileHelper::SaveArrayToFile(Output.Value, *Path);
				Delivered.Add(FString::Printf(TEXT("%s (%s)"), *FPaths::ConvertRelativePathToFull(Path), *MwhImport::SizeText(Output.Value.Num())));
			}
			else
			{
				bOk = MwhPage::Download(Output.Key, MwhIOImpl::MimeOf(Output.Key), Output.Value.GetData(), Output.Value.Num());
				Delivered.Add(FString::Printf(TEXT("%s (%s)"), *Output.Key, *MwhImport::SizeText(Output.Value.Num())));
			}
			if (!bOk)
			{
				FinishExport(FString::Printf(TEXT("%s could not be saved."), *Output.Key), true);
				return;
			}
		}
		FinishExport(FString::Printf(TEXT("Exported %s: %s.%s"), *CharacterName, *FString::Join(Delivered, TEXT(", ")),
			Job.bMapsPartial ? TEXT(" The skin's maps did not finish loading at full resolution: they are at lower detail. Export again in a moment for the full maps.") : TEXT("")), false);
		return;
	}
	}
}

// -------------------------------------------------------------------------------------------------------------------
// Script verbs (native runs and the test harness): mwh.import <path>... and mwh.export <kind> [<directory>]

bool AMwhSculptPlayerController::RunIOVerb(const FString& Verb, const TArray<FString>& Words)
{
	if (!IsViewReady() && (Verb == TEXT("import") || Verb == TEXT("export")))
	{
		// (the first view is not declared yet: the step waits, as a preset's does)
		Script.Insert(FString::Join(Words, TEXT(" ")), 0);
		return false;
	}
	if (Verb == TEXT("import"))
	{
		TArray<FMwhFile> Files;
		FString Skipped, Error;
		if (!MwhIOImpl::ReadLocalFiles(MakeArrayView(Words).RightChop(1), Files, Skipped, Error))
		{
			SetIOMessage(Error, true, true);
			return false;
		}
		ImportFiles(MoveTemp(Files), Skipped);
		return true;
	}
	if (Verb == TEXT("dnainfo"))
	{
		// a diagnostic: how a DNA file is labelled and where its head or body mesh lies, as the file reads it raw (the source system, preserved)
		// and as the import reads it (transformed to the engine's)
		TArray<uint8> Bytes;
		if (!Words.IsValidIndex(1) || !FFileHelper::LoadFileToArray(Bytes, *Words[1]))
		{
			return false;
		}
		for (const bool bTransform : { false, true })
		{
			FDNAConfig Config = FDNAConfig::Source(bTransform ? ECoordinateSystemTransformPolicy::Transform : ECoordinateSystemTransformPolicy::Preserve);
			Config.Layers = int32(EDNADataLayer::GeometryWithoutBlendShapes);
			const TSharedPtr<IDNAReader> Reader = LoadDNAFromBuffer(&Bytes, Config);
			if (!Reader.IsValid())
			{
				continue;
			}
			const FCoordinateSystem System = Reader->GetCoordinateSystem();
			FVector Lo(1e30), Hi(-1e30);
			const uint16 Mesh = 0;
			for (uint32 V = 0; V < Reader->GetVertexPositionCount(Mesh); ++V)
			{
				Lo = Lo.ComponentMin(Reader->GetVertexPosition(Mesh, V));
				Hi = Hi.ComponentMax(Reader->GetVertexPosition(Mesh, V));
			}
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_DNAINFO %s transform=%d axes=%d,%d,%d winding=%d mesh0=%s box x %.1f..%.1f y %.1f..%.1f z %.1f..%.1f"), *FPaths::GetCleanFilename(Words[1]),
				bTransform ? 1 : 0, int32(System.XAxis), int32(System.YAxis), int32(System.ZAxis), int32(Reader->GetFaceWindingOrder()), *Reader->GetMeshName(Mesh), Lo.X, Hi.X, Lo.Y, Hi.Y, Lo.Z, Hi.Z));
		}
		return true;
	}
	if (Verb == TEXT("docdump"))
	{
		// the character as the file would hold it, for the round trip checks: Saved/MwhIO/<name>_look.json, _wardrobe.json, _face.state, _body.state
		FMwhCharacterDocument Doc;
		if (!CaptureDocument(Doc))
		{
			return false;
		}
		const FString Name = Words.IsValidIndex(1) ? Words[1] : FString(TEXT("doc"));
		const FString Directory = FPaths::ProjectSavedDir() / TEXT("MwhIO");
		IFileManager::Get().MakeDirectory(*Directory, true);
		FFileHelper::SaveStringToFile(MwhCharacterFile::LookToJson(Doc.Look), *(Directory / (Name + TEXT("_look.json"))));
		FFileHelper::SaveStringToFile(MwhCharacterFile::WardrobeToJson(Doc.Wardrobe), *(Directory / (Name + TEXT("_wardrobe.json"))));
		FFileHelper::SaveArrayToFile(Doc.FaceState, *(Directory / (Name + TEXT("_face.state"))));
		FFileHelper::SaveArrayToFile(Doc.BodyState, *(Directory / (Name + TEXT("_body.state"))));
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_DOCDUMP %s face_state=%d body_state=%d -> %s"), *Name, Doc.FaceState.Num(), Doc.BodyState.Num(),
			*FPaths::ConvertRelativePathToFull(Directory)));
		return true;
	}
	if (Verb == TEXT("export"))
	{
		FExportOptions Options;
		const FString Kind = Words.IsValidIndex(1) ? Words[1].ToLower() : FString(TEXT("character"));
		Options.Directory = Words.IsValidIndex(2) ? Words[2] : FString();
		if (Kind == TEXT("dcc")) { Options.Kind = FExportOptions::EKind::Dcc; }
		else if (Kind == TEXT("dna")) { Options.Kind = FExportOptions::EKind::Dna; }
		else if (Kind == TEXT("geometry") || Kind == TEXT("glb")) { Options.Kind = FExportOptions::EKind::Geometry; }
		else if (Kind == TEXT("textures")) { Options.Kind = FExportOptions::EKind::Textures; }
		else { Options.Kind = FExportOptions::EKind::Character; }
		StartExport(Options);
		return true;
	}
	if (Verb == TEXT("share"))
	{
		// (the Make Link button: the link comes in a UE_RUN MWH_SHARE line)
		MakeShareLink();
		return true;
	}
	return false;
}

// -------------------------------------------------------------------------------------------------------------------
// A character as a link (MwhShareLink)

bool AMwhSculptPlayerController::ShareBase(int32 Index, FMwhCharacterDocument& OutBase) const
{
	OutBase = FMwhCharacterDocument();
	if (Index == INDEX_NONE)
	{
		// (the character the app starts with, as both ends have it before anything is applied)
		OutBase = StartDocument;
		OutBase.FaceState = StartFaceState;
		OutBase.BodyState = StartBodyState;
		OutBase.Wardrobe.bValid = true;
		// (its outfit as links made before the Sports Set was the default have it, none: such a link opens as it was made, bare, and a
		// link of a character in the Sports Set carries the item)
		OutBase.Wardrobe.Outfit = FMwhWornItem();
		// (not while the body is still coming: both ends take the body once it is there)
		const AMwhLiveFace* Face = GetFace();
		return !StartFaceState.IsEmpty() && (!StartBodyState.IsEmpty() || !Face || Face->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Loading);
	}
	const TObjectPtr<UMwhFacePreset>* Loaded = LoadedPresets.Find(Index);
	if (!Loaded || !*Loaded || PresetStatesOf != Index || !PresetLibrary || !PresetLibrary->Names.IsValidIndex(Index))
	{
		return false;
	}
	const UMwhFacePreset& Preset = **Loaded;
	OutBase.Name = PresetLibrary->Names[Index];
	// (the states as this build writes them once the preset is on: the preset's stored bytes may be of an older layout)
	OutBase.FaceState = PresetFaceState;
	OutBase.BodyState = PresetBodyState;
	OutBase.Look = Preset.Look;
	OutBase.Wardrobe = Preset.Wardrobe;
	OutBase.Wardrobe.bValid = true;
	OutBase.bHasLightRotation = Preset.bHasLightRotation;
	OutBase.LightRotation = Preset.LightRotation;
	return true;
}

void AMwhSculptPlayerController::TickShareLink()
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || !IsViewReady() || Face->GetStatus() != AMwhLiveFace::EStatus::Ready)
	{
		return;
	}
	// the bases: the start character's states before anything is applied, a preset's once it is on (the hold over, nothing edited yet)
	// (the body may come after the face: its state is taken once it is there)
	if (AppliedPreset == INDEX_NONE && !IsHolding())
	{
		if (StartFaceState.IsEmpty() && CaptureDocument(StartDocument))
		{
			StartFaceState = MoveTemp(StartDocument.FaceState);
			StartDocument.FaceState.Reset();
			StartDocument.BodyState.Reset();
		}
		if (StartBodyState.IsEmpty())
		{
			StartBodyState = Face->SerializeBody();
		}
	}
	if (AppliedPreset != INDEX_NONE && PresetStatesOf != AppliedPreset && !IsHolding())
	{
		// (a preset without a body of its own keeps the body the character had: the start character's is the one both ends know)
		const TObjectPtr<UMwhFacePreset>* Loaded = LoadedPresets.Find(AppliedPreset);
		PresetFaceState = Face->SerializeFace();
		PresetBodyState = Loaded && *Loaded && (*Loaded)->BodyState.IsEmpty() ? StartBodyState : Face->SerializeBody();
		PresetStatesOf = AppliedPreset;
	}
	// a link being opened: its preset is on, so its edits go on top (as the file they stand for)
	FMwhCharacterDocument Base;
	if (!OpeningShareCode.IsEmpty() && (OpeningSharePreset == INDEX_NONE || PresetStatesOf == OpeningSharePreset) && ShareBase(OpeningSharePreset, Base))
	{
		const FString Code = MoveTemp(OpeningShareCode);
		OpeningShareCode.Reset();
		const TSharedRef<FMwhCharacterDocument> Opened = MakeShared<FMwhCharacterDocument>();
		FString Why;
		if (!MwhShareLink::Decode(Code, Base, *Opened, Why))
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHARE open ok=0 why=%s"), *Why));
			ShowToast(FString::Printf(TEXT("This character link cannot be opened: %s."), *Why), 8.0);
		}
		else
		{
			// the link leaves out the face state's vertices (the model derives them from the rest): the face model writes the state again, as the
			// importer takes it only in the form the model writes
			const TSharedRef<bool> bRewritten = MakeShared<bool>(false);
			TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
			Face->RunModelJob([Opened, bRewritten](FMwhFaceModel& FaceModel, FMwhBodyModel*, FMwhFaceRig&) { *bRewritten = FaceModel.RewriteState(Opened->FaceState); },
				[Weak, Opened, bRewritten]()
				{
					if (AMwhSculptPlayerController* Self = Weak.Get())
					{
						Self->FinishOpeningShareLink(*Opened, *bRewritten);
					}
				});
		}
	}
	if (!PendingShareImport.IsEmpty() && !IsHolding() && !IsImporting() && !IsExporting())
	{
		ImportFiles(MoveTemp(PendingShareImport));
		PendingShareImport.Reset();
	}
	// Make Link: two frames on, so the panel has shown that the link is being made
	if (bShareMaking && GFrameCounter > ShareAskedFrame + 1)
	{
		bShareMaking = false;
		BuildShareLink();
	}
}

void AMwhSculptPlayerController::FinishOpeningShareLink(FMwhCharacterDocument& Opened, bool bFaceRewritten)
{
	FString Why = bFaceRewritten ? FString() : FString(TEXT("the link's face cannot be read (the link is cut short or changed)"));
	TArray<uint8> Bytes;
	if (!bFaceRewritten || !MwhCharacterFile::Pack(Opened, Bytes, Why))
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHARE open ok=0 why=%s"), *Why));
		ShowToast(FString::Printf(TEXT("This character link cannot be opened: %s."), *Why), 8.0);
		return;
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHARE open ok=1 name=%s"), *Opened.Name.Replace(TEXT(" "), TEXT("_"))));
	// (opened as the file it stands for: the importer's checks, its history entry and its status line)
	FMwhFile& File = PendingShareImport.AddDefaulted_GetRef();
	File.Name = (Opened.Name.IsEmpty() ? FString(TEXT("Character")) : Opened.Name) + TEXT(".mwh");
	File.Data = MoveTemp(Bytes);
}

void AMwhSculptPlayerController::MakeShareLink()
{
	ShareLink.Reset();
	ShareError.Reset();
	bShareMaking = true;
	ShareAskedFrame = GFrameCounter;
}

void AMwhSculptPlayerController::BuildShareLink()
{
	const double Start = FPlatformTime::Seconds();
	FMwhCharacterDocument Current, Base;
	const int32 Index = PresetLibrary && PresetLibrary->Presets.IsValidIndex(AppliedPreset) ? AppliedPreset : INDEX_NONE;
	ShareLink.Reset();
	ShareError.Reset();
	if (!CaptureDocument(Current) || !ShareBase(Index, Base))
	{
		ShareError = TEXT("the character is still being put together; try again in a moment");
		MwhPage::Line(TEXT("UE_RUN MWH_SHARE made ok=0 why=not_ready"));
		return;
	}
	// (against the last preset applied: what the visitor started from, so the link holds their edits)
	FString Code;
	if (!MwhShareLink::Encode(Current, Index == INDEX_NONE ? FString() : Base.Name, Base, Code, ShareError))
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHARE made ok=0 why=%s"), *ShareError));
		return;
	}
	const FString Address = MwhPage::PageAddress();
	ShareLink = (Address.IsEmpty() ? FString(TEXT("index.html")) : Address) + TEXT("#c=") + Code;
	ShareLinkEdits = CharacterEdits;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHARE made preset=%s chars=%d code=%d long=%d ms=%.0f link=%s"), Index == INDEX_NONE ? TEXT("-") : *Base.Name.Replace(TEXT(" "), TEXT("_")),
		ShareLink.Len(), Code.Len(), IsShareLinkLong() ? 1 : 0, (FPlatformTime::Seconds() - Start) * 1000.0, IsShareLinkLong() ? TEXT("-") : *ShareLink));
}

void AMwhSculptPlayerController::CopyShareLink()
{
	if (IsShareLinkCurrent() && !IsShareLinkLong())
	{
		MwhPage::CopyText(ShareLink);
		ShowToast(TEXT("Link copied: whoever opens it sees this character."), 3.0);
	}
}

void AMwhSculptPlayerController::OpenShareLink(const FString& Code)
{
	FString PresetName, Error;
	const bool bRead = MwhShareLink::PeekPreset(Code, PresetName, Error);
	const int32 Index = bRead && !PresetName.IsEmpty() ? FindPreset(PresetName) : INDEX_NONE;
	if (!bRead || (!PresetName.IsEmpty() && Index == INDEX_NONE))
	{
		if (Error.IsEmpty())
		{
			Error = FString::Printf(TEXT("the link starts from the preset %s, which this build does not have"), *PresetName);
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHARE open ok=0 why=%s"), *Error));
		ShowToast(FString::Printf(TEXT("This character link cannot be opened: %s."), *Error), 8.0);
		return;
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHARE open preset=%s chars=%d"), PresetName.IsEmpty() ? TEXT("-") : *PresetName.Replace(TEXT(" "), TEXT("_")), Code.Len()));
	// its preset first (as a visitor's pick: the hold keeps the frame until it is complete), then its edits (TickShareLink)
	OpeningShareCode = Code;
	OpeningSharePreset = Index;
	if (Index != INDEX_NONE)
	{
		ApplyPreset(Index);
	}
}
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
#include "Modules/ModuleManager.h"
#include "MwhBodyAppearance.h"
#include "MwhBodyTypes.h"
#include "MwhDnaIO.h"
#include "MwhExport.h"
#include "MwhExportMaps.h"
#include "MwhFaceAppearance.h"
#include "MwhFaceRig.h"
#include "MwhIOUtil.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhPageFolder.h"
#include "MwhPerf.h"
#include "MwhShareLink.h"
#include "MwhSkinMaps.h"
#include "MwhSkinSynthesis.h"
#include "MwhStage.h"
#include "MwhStateCheck.h"
#include "MwhTextureReadback.h"
#include "MwhZip.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Tasks/Task.h"
#include "UObject/StrongObjectPtr.h"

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
	EImportFrom From = EImportFrom::Files;
	/** From DNA's options as they were when it started */
	FDnaOptions Dna;
	/** From Template's: its options and files, and their meshes once they are matched (a model job's; it writes, the game thread reads after bMatchDone) */
	FTemplateOptions Template;
	FMwhTemplateFiles Meshes;
	struct FMatchResult
	{
		FMwhTemplateVertices Vertices;
		FString Error;
		bool bRan = false;
	};
	TSharedPtr<FMatchResult> Match;
	bool bMatchDone = false;
	/** The history step of the character link's preset this import goes on top of (0: no link) */
	int32 LinkStep = 0;
	enum class EStage : uint8 { WaitBody, Validate, Rig, Match, ReadHead, Body, BodyWait, Face, FaceWait, Tone, Apply };
	EStage Stage = EStage::WaitBody;
	FString Text = TEXT("starting");
	bool bValidateAsked = false;
	bool bValidateDone = false;
	FString ValidateError;
	/** The rigs that come along (Import Whole Rig, a character file that holds them) have been looked over, and what is wrong with them */
	bool bRigAsked = false;
	bool bRigDone = false;
	FString RigError;
	/** From DNA, Replace: with the files' own rigs */
	bool TakesRigs() const { return Plan.Kind != EMwhImportKind::Character && Plan.Kind != EMwhImportKind::Template && Plan.Kind != EMwhImportKind::Legacy && Dna.bReplace && Dna.bImportWholeRig; }
	/** The head's DNA file read before the body is fitted (a model job's; it writes, the game thread reads after bReadHeadDone) */
	struct FReadHead
	{
		FString Error;
		double Ms = 0.0;
	};
	TSharedPtr<FReadHead> ReadHead;
	bool bReadHeadDone = false;
	/** A head's DNA file is used after the body, or with it (Replace takes its neck only with the mesh) */
	bool ReadsHeadLater() const { return Plan.HeadDna.IsValid() && (!Dna.bReplace || Dna.bReplaceMesh); }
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
	/** The character's name, and as the files' names have it */
	FString Title;
	FString Name;
	double Start = 0.0;
	enum class EStage : uint8 { WaitFolder, WaitBody, Capture, Model, Textures, Encode, MoreMaps, Deliver, Pack, Folder };
	EStage Stage = EStage::WaitBody;
	/** An Undo or a Redo pressed before this still waits for its turn (one pressed later comes after the file) */
	bool bAfterHistory = false;
	FString Text = TEXT("starting");
	/** What the model task made (its thread writes it, the game thread reads it after Done) */
	struct FModelResult
	{
		std::atomic<bool> bDone{ false };
		FString Error;
		TArray<uint8> HeadDna;
		TArray<uint8> BodyDna;
		TArray<uint8> Glb;
		/** The Full Body's own file */
		TArray<uint8> GlbFullBody;
		/** The DCC export's masks */
		TArray<TPair<FString, TArray<uint8>>> Masks;
	};
	TSharedPtr<FModelResult> Model;
	bool bModelAsked = false;
	TArray<uint8> Mwh;
	/** The state of the character (CharacterState) its .mwh file holds; INDEX_NONE: no such file, or one taken in the middle of a drag */
	int32 CharacterState = INDEX_NONE;
	/** The unsaved character that had been left behind by then (LeftUnsaved) */
	int32 LeftBefore = INDEX_NONE;
	/** The maps: the albedo's high frequency, the normal and the cavity as read from the GPU, then the three PNG files */
	TArray<FColor> AlbedoSource, NormalSource, CavitySource;
	int32 MapSize = 0;
	/** The skin as it was when the character was taken (Capture), held until its maps are read */
	TStrongObjectPtr<UTexture2D> Albedo, Normal, Cavity;
	FMwhSkinTone Tone;
	int32 MapIndex = 0;
	/** The visitor's own maps in use (Texture & Material Overrides), by key: base colour, normal, cavity (empty: the character's own) */
	FString OwnKeys[3];
	/** The same for the wrinkle maps: the three colours, then the three normals */
	FString OwnWrinkles[6];
	struct FPngResult
	{
		std::atomic<bool> bDone{ false };
		bool bOk = false;
		TArray<uint8> Albedo, Normal, Cavity;
		/** (DCC) The base colour's pixels, for the map with the accents, the freckles and the makeup */
		TArray<FColor> Skin;
	};
	TSharedPtr<FPngResult> Png;
	/** The maps after those three, one after the other (a 4096 px map is 64 MB unpacked): the skin tone's U they are made for, what had to be fetched for
	 *  them, the list once it is there, the one being made, and the finished files (name without extension, bytes) */
	float ToneU = 0.5f;
	struct FFetched
	{
		bool bDone = false;
		TStrongObjectPtr<UMwhFaceAnimatedMaps> Animated;
		TStrongObjectPtr<UTexture2D> Eyelashes;
	};
	TSharedPtr<FFetched> Fetched;
	double MoreStart = 0.0;
	/** Since when every map of the list has all its mips (0: not yet) */
	double MoreInAt = 0.0;
	bool bMoreListed = false;
	TArray<MwhExport::FMap> More;
	int32 NextMap = 0;
	struct FOnePng
	{
		std::atomic<bool> bDone{ false };
		bool bOk = false;
		TArray<uint8> Bytes;
	};
	TSharedPtr<FOnePng> One;
	TArray<TPair<FString, TArray<uint8>>> Pictures;
	/** What could not be put in, for the message at the end */
	TArray<FString> Missing;
	/** The thumbnail: the frame as it was on screen, and the head's place in it, in heights of the frame (half size 0: the whole frame) */
	struct FThumb
	{
		bool bDone = false;
		TSharedPtr<TArray<FColor>> Pixels;
		int32 Width = 0;
		int32 Height = 0;
		FVector2D Centre = FVector2D::ZeroVector;
		double HalfSize = 0.0;
	};
	TSharedPtr<FThumb> Thumb;
	/** The files go into a folder the visitor picks, one by one */
	bool bToFolder = false;
	/** The files going into one ZIP, and the ZIP (a task's, as the maps are: 80 MB take a second) */
	struct FZipResult
	{
		std::atomic<bool> bDone{ false };
		bool bOk = false;
		TArray<MwhZip::FEntry> Files;
		TArray<uint8> Bytes;
	};
	TSharedPtr<FZipResult> Zip;
	/** What is handed over: a file, or the ZIP */
	TArray<TPair<FString, TArray<uint8>>> Outputs;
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

static TAutoConsoleVariable<int32> CVarReadHeadFirst(TEXT("mwh.Import.ReadHeadFirst"), 1,
	TEXT("Import of a head's DNA file with a body: 1: the head's file is read to its end before the body is fitted, so a damaged one is refused at once and nothing has changed; "
		"0: when the head's turn comes, after the body's fit (a failure then puts the body back)"),
	ECVF_Default);

/** How a DNA import (not the legacy one) aligns the head to the DNA's: 0 none, 1 translation, 2 rotation and translation, 3 scaling and translation, 4 all three */
static TAutoConsoleVariable<int32> CVarDnaAlignment(TEXT("mwh.Import.DnaAlignment"), -1,
	TEXT("DNA import: how the head is aligned to the DNA's (-1: as the Import panel's three Align boxes say; all three on: none for a head that already sits as a MetaHuman's does, else all three; 0 none, 1 translation, "
		"2 rotation and translation, 3 scaling and translation, 4 all three: the Creator's From DNA default)"),
	ECVF_Default);

namespace
{
	/** The three Align boxes (From DNA's, From Template's) as the solver's alignment, as the Creator maps them (UMetaHumanCharacterImportFromDNAProperties::
	 *  PostEditChangeProperty: without Translation nothing is aligned); all three: automatic, which leaves a head that sits in place as it is */
	template <typename OptionsType>
	uint8 AlignmentOf(const OptionsType& Options)
	{
		if (!Options.bAlignTranslation)
		{
			return 0;
		}
		return uint8(Options.bAlignScale && Options.bAlignRotation ? 255 : Options.bAlignRotation ? 2 : Options.bAlignScale ? 3 : 1);
	}

	/** What From Template did, for the message */
	FString DescribeTemplate(const FMwhTemplateFiles& Meshes, bool bReplaced, bool bBodyAsShown)
	{
		const TSharedPtr<const FMwhMeshFile>& Body = Meshes[EMwhTemplateSlot::Body];
		if (bReplaced)
		{
			return bBodyAsShown ? FString::Printf(TEXT("The body mesh in %s is the one on screen already: nothing was changed."), *Body->Name)
				: FString::Printf(TEXT("The body has the mesh of %s now. The face and the look are as they were."), *Body->Name);
		}
		TArray<FString> Lines;
		for (int32 Slot = 0; Slot < int32(EMwhTemplateSlot::Num); ++Slot)
		{
			const TSharedPtr<const FMwhMeshFile>& File = Meshes.Slots[Slot];
			if (File.IsValid() && !(EMwhTemplateSlot(Slot) == EMwhTemplateSlot::Body && bBodyAsShown))
			{
				Lines.Add(FString::Printf(TEXT("%s from %s"), MwhTemplate::SlotName(EMwhTemplateSlot(Slot)), *File->Name));
			}
		}
		FString Text = Lines.IsEmpty() ? FString() : FString::Printf(TEXT("Reshaped: %s. The look (skin, eyes, hair) is as it was."), *FString::Join(Lines, TEXT(", ")));
		if (bBodyAsShown)
		{
			Text += FString::Printf(TEXT("%sThe body in %s is the one on screen: it stayed as it is."), Text.IsEmpty() ? TEXT("") : TEXT("\n"), *Body->Name);
		}
		return Text;
	}
}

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
				if (Ext != TEXT("dna") && Ext != TEXT("json") && Ext != TEXT("mwh") && Ext != TEXT("zip") && !FMwhMeshFile::IsMeshName(File))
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
			if (TakeSkinMapFile(Files, Skipped))
			{
				break;
			}
			ImportFiles(MoveTemp(Files), Skipped, bOpeningKept ? EImportFrom::Kept : EImportFrom::Files);
			bOpeningKept = false;
			break;
		case MwhPage::EFilesState::Failed:
			bFilesReading = false;
			bOpeningKept = false;
			if (SkinMapPick != INDEX_NONE)
			{
				// (said in the tool the file was picked in)
				SkinMapPick = INDEX_NONE;
				SkinMapMessage = Progress;
			}
			else
			{
				ShowToast(TEXT("Nothing was imported: see the Import panel"), 4.0);
			}
			SetIOMessage(Progress, true, true);
			break;
		default:
			bFilesReading = false;
			break;
		}
		if (MwhPage::IsFileDragOver() && !IsImporting())
		{
			// (files dragged over the page are a drop of their own, not the answer of Mesh Fit's or a skin map's picker: the game is not told when that one was closed
			// without a choice)
			bDnaPick = false;
			SkinMapPick = INDEX_NONE;
			TemplatePick = EMwhTemplateSlot::Num;
			ShowToast(TEXT("Drop the files to import a MetaHuman"), 0.4);
		}
	}
	TickSkinMaps();
	if (AMwhLiveFace* Face = GetFace(); Face && BodyLetGoAt >= 0.0)
	{
		// a body whose read was let go: its failure is taken here, before an import or a hold that began since takes it for its own
		if (FPlatformTime::Seconds() - BodyLetGoAt > BodyLetGoSeconds)
		{
			BodyLetGoAt = -1.0;
		}
		else if (!Face->TakeBodyProblem().IsEmpty())
		{
			BodyLetGoAt = -1.0;
			// (not while that body is still to come: the failure is the one's before it)
			const bool bUndone = BodyPick.bUndone && Face->GetBodyRevision() == BodyPick.After && !Face->IsBodyChanging();
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_BODY_LET_GO undone=%d"), bUndone ? 1 : 0));
			if (bUndone)
			{
				TakeBackBodyPick();
				ShowToast(TEXT("Undo: Body Type"), 1.5);
			}
		}
	}
	TickImportJob();
	TickExportJob();
	// (a map of an opened file that is there and is no picture any more: found when it is unpacked)
	if (UMwhFaceAppearance* Appearance = GetFace() ? GetFace()->GetAppearance() : nullptr)
	{
		if (const TArray<FString> Damaged = Appearance->TakeOwnMapsDamaged(); !Damaged.IsEmpty())
		{
			const FString Names = FString::Join(Damaged, TEXT(", "));
			ShowToast(Damaged.Num() == 1 ? FString::Printf(TEXT("This skin map could not be read and is not shown: %s."), *Names)
				: FString::Printf(TEXT("These skin maps could not be read and are not shown: %s."), *Names), 8.0);
		}
	}
	// a body that was asked for (a preset's, a fixed one) and did not load: the one on screen stayed
	if (AMwhLiveFace* Face = GetFace(); Face && !ImportJob.IsValid())
	{
		if (const FString Problem = Face->TakeBodyProblem(); !Problem.IsEmpty())
		{
			if (BodyPick.Step != 0 && Face->IsBodyChanging() && Face->GetBodyRevision() == BodyPick.After)
			{
				// (the fixed body picked before the one that is coming now: not that one's failure, whose step stays)
				MwhPage::Line(TEXT("UE_RUN MWH_BODY_LEFT_FAILED"));
			}
			else if (IsHolding() && !IsHoldQuiet())
			{
				// (a character being put together: it is not complete, so its hold waits with the message and its Retry, as for its other pieces)
				bHoldBodyFailed = true;
			}
			else
			{
				TakeBackBodyPick();
				ShowToast(Problem, 8.0);
			}
		}
	}
	// Copy Link: said once the browser has answered
	if (bShareCopying)
	{
		switch (MwhPage::PollCopy())
		{
		case MwhPage::ECopyState::Copying:
			break;
		case MwhPage::ECopyState::Copied:
			bShareCopying = false;
			// (the maps are megabytes: a link has none)
			ShowToast(GetLook().SkinSettings.TextureMaterialOverrides.bEnableTextureOverrides && !GetLook().SkinSettings.TextureMaterialOverrides.Maps.IsEmpty()
				? TEXT("Link copied: it shows this character without your own skin maps. The character file has them.")
				: TEXT("Link copied: whoever opens it sees this character."), 3.0);
			break;
		default:
			bShareCopying = false;
			ShowToast(TEXT("The browser did not let the page copy the link. Click Copy Link again, or save the character file."), 6.0);
			break;
		}
	}
}

void AMwhSculptPlayerController::PickImportFiles(bool bFolder)
{
	if (!MwhPage::CanTransferFiles())
	{
		SetIOMessage(TEXT("Choosing files needs the web page. A native run takes paths (mwh.import <paths>)."), true, true);
		return;
	}
	bDnaPick = false;
	TemplatePick = EMwhTemplateSlot::Num;
	MwhPage::PickFiles(bFolder);
}

void AMwhSculptPlayerController::PickDnaFiles()
{
	PickImportFiles(/*bFolder*/ false);
	bDnaPick = MwhPage::CanTransferFiles();
}

void AMwhSculptPlayerController::ClearDnaFile(bool bBody)
{
	(bBody ? DnaFiles.Body : DnaFiles.Head).Reset();
	(bBody ? DnaFiles.BodyName : DnaFiles.HeadName).Reset();
}

void AMwhSculptPlayerController::KeepDnaFiles(const FMwhImportPlan& Plan, bool bPicked)
{
	const bool bDna = Plan.Kind == EMwhImportKind::Dna || Plan.Kind == EMwhImportKind::DccPackage;
	if (!bDna || !bPicked)
	{
		DnaFiles = FDnaFiles();
	}
	if (!bDna)
	{
		return;
	}
	if (Plan.HeadDna.IsValid())
	{
		DnaFiles.Head = Plan.HeadDna;
		DnaFiles.HeadName = Plan.HeadName.IsEmpty() ? FString(TEXT("head.dna")) : Plan.HeadName;
	}
	if (Plan.BodyDna.IsValid())
	{
		DnaFiles.Body = Plan.BodyDna;
		DnaFiles.BodyName = Plan.BodyName.IsEmpty() ? FString(TEXT("body.dna")) : Plan.BodyName;
	}
	DnaFiles.Name = Plan.Name;
	DnaFiles.bApplied = !bPicked;
}

bool AMwhSculptPlayerController::CanApplyDna() const
{
	// (Replace without the rig is the body's, and needs something to replace)
	return DnaOptions.bReplace && DnaOptions.bImportWholeRig ? DnaFiles.Head.IsValid() || DnaFiles.Body.IsValid()
		: DnaOptions.bReplace ? DnaFiles.Body.IsValid() && (DnaOptions.bReplaceMesh || DnaOptions.bReplaceBodyJoints)
		: DnaFiles.Head.IsValid() || (DnaFiles.Body.IsValid() && !DnaOptions.bIsolateHead);
}

void AMwhSculptPlayerController::ApplyDna()
{
	if (!CanApplyDna() || RefuseImport())
	{
		return;
	}
	FMwhImportPlan Plan;
	Plan.Kind = EMwhImportKind::Dna;
	Plan.Name = DnaFiles.Name;
	Plan.HeadDna = DnaFiles.Head;
	Plan.HeadName = DnaFiles.HeadName;
	Plan.BodyDna = DnaFiles.Body;
	Plan.BodyName = DnaFiles.BodyName;
	Plan.Summary = !Plan.BodyDna.IsValid() ? TEXT("a head DNA file") : !Plan.HeadDna.IsValid() ? TEXT("a body DNA file") : TEXT("a head and a body DNA file");
	DnaFiles.bApplied = true;
	StartImport(MoveTemp(Plan), EImportFrom::Files);
	// (Replace is Apply's: files dropped on the page are fitted)
	ImportJob->Dna.bReplace = DnaOptions.bReplace;
}

// -------------------------------------------------------------------------------------------------------------------
// Import

bool AMwhSculptPlayerController::RefuseImport()
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || !IsViewReady())
	{
		SetIOMessage(TEXT("The Creator is still starting up. Try again in a moment."), true, true);
		ShowToast(TEXT("The Creator is still starting up. Drop the files again in a moment."), 4.0);
		return true;
	}
	if (ImportJob.IsValid() || ExportJob.IsValid())
	{
		SetIOMessage(TEXT("Another import or export is still running. Wait for it to finish."), true, true);
		ShowToast(TEXT("Another import or export is still running."), 3.0);
		return true;
	}
	if (IsHolding())
	{
		// (a preset or a history step is being put together under the frozen frame: the import would start without its history entry)
		SetIOMessage(TEXT("The character is still being put together. Import the files again in a moment."), true, true);
		ShowToast(TEXT("The character is still being put together. Try again in a moment."), 3.0);
		return true;
	}
	return false;
}

void AMwhSculptPlayerController::ImportFiles(TArray<FMwhFile>&& Files, const FString& Skipped, EImportFrom From)
{
	const bool bForDna = bDnaPick && From == EImportFrom::Files;
	bDnaPick = false;
	const EMwhTemplateSlot ForSlot = TemplatePick;
	TemplatePick = EMwhTemplateSlot::Num;
	if (RefuseImport())
	{
		return;
	}
	const bool bHadFiles = Files.Num() > 0;
	// (meshes beside a MetaHuman's own files, as in the folder of an unpacked export, are left out, and that is said: one of them may be the very file that
	// was changed. The page takes them out itself and counts them, "glb x 1")
	bool bMeshesLeftOut = Skipped.Contains(TEXT("glb x ")) || Skipped.Contains(TEXT("obj x "));
	const FString MeshNote = TEXT("The mesh files (.glb, .obj) given with it were left out. To reshape the character to a mesh you changed, bring that file alone.");
	// From Template: mesh files, unless a MetaHuman's own file is with them (a download's folder can hold both)
	if (Files.ContainsByPredicate([](const FMwhFile& File) { return FMwhMeshFile::IsMeshName(File.Name); }))
	{
		auto IsCharacter = [](const FMwhFile& File)
		{
			const FString Ext = FPaths::GetExtension(File.Name).ToLower();
			return Ext == TEXT("mwh") || Ext == TEXT("dna") || Ext == TEXT("zip");
		};
		const bool bMeshes = !Files.ContainsByPredicate(IsCharacter);
		Files.RemoveAll([bMeshes](const FMwhFile& File) { return FMwhMeshFile::IsMeshName(File.Name) != bMeshes; });
		if (bMeshes)
		{
			ReadTemplateFiles(MoveTemp(Files), ForSlot, Skipped);
			return;
		}
		bMeshesLeftOut = true;
	}
	FMwhImportPlan Plan = MwhImport::Plan(MoveTemp(Files));
	if (!Plan.IsOk())
	{
		// (files the page left out of its list: Unreal assets, meshes)
		FString Why = Plan.Error;
		if (Skipped.Contains(TEXT("uasset")) || Skipped.Contains(TEXT("uexp")))
		{
			Why = MwhImport::UassetMessage();
		}
		else if (Skipped.Contains(TEXT("fbx")) || Skipped.Contains(TEXT("gltf")))
		{
			Why = MwhImport::MeshMessage();
		}
		else if (Skipped.Contains(TEXT("toobig")) || Skipped.Contains(TEXT("toomuch")) || Skipped.Contains(TEXT("toomany")))
		{
			// (the page names each file it left out for its size: "toobig: big.dna (650 MB) x 1"; and each it left out because the files
			// together are over what one import reads into memory: "toomuch: d.zip (900 MB) x 1"; and it counts those of a large folder that its
			// list had no room for: "toomany x 312")
			TArray<FString> Parts, Big, Over;
			int32 Many = 0;
			Skipped.ParseIntoArray(Parts, TEXT(", "));
			for (FString& Part : Parts)
			{
				if (Part.RemoveFromStart(TEXT("toomany x ")))
				{
					Many = FCString::Atoi(*Part);
					continue;
				}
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
					: FString::Printf(TEXT("%s is over 600 MB and was left out: a MetaHuman's DNA file is about 75 MB, its mesh file about 8 MB. Bring a smaller file."), *Names);
			}
			if (!Over.IsEmpty())
			{
				Why += FString::Printf(TEXT(" %s was left out: the files of one import may hold 1 GB in all. Import fewer files at a time."), *FString::Join(Over, TEXT(", ")));
			}
			if (Many > 0)
			{
				Why += FString::Printf(TEXT(" %d more files were not looked at: this folder holds more than one import reads. Pick the character's own folder."), Many);
			}
		}
		else if (!Skipped.IsEmpty() && !bHadFiles)
		{
			// (nothing the importer reads was among them: say what it does read)
			Why = MwhImport::UnreadableMessage();
		}
		if (bMeshesLeftOut)
		{
			Why += TEXT(" ") + MeshNote;
		}
		SetIOMessage(Why, true, true);
		ShowToast(TEXT("Nothing was imported: see the Import panel"), 4.0);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_IMPORT failed %s"), *Why));
		++ImportsFinished;
		return;
	}
	if (bMeshesLeftOut)
	{
		Plan.Notes.Add(MeshNote);
	}
	KeepDnaFiles(Plan, bForDna);
	if (bForDna && (Plan.Kind == EMwhImportKind::Dna || Plan.Kind == EMwhImportKind::DccPackage))
	{
		SetIOMessage(TEXT("Press Apply to fit the character to the DNA files."), false, true);
		return;
	}
	StartImport(MoveTemp(Plan), From);
}

void AMwhSculptPlayerController::StartImport(FMwhImportPlan&& Plan, EImportFrom From)
{
	SetIOMessage(FString(), false, true);
	const FString Label = Plan.Name;
	UE_LOGF(LogMwhIO, Display, "MWH import %ls: %ls", *Plan.Name, *Plan.Summary);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_IMPORT start %s kind=%d (%s)"), *Plan.Name, int32(Plan.Kind), *Plan.Summary));
	LeaveShareLink();
	ImportJob = MakeShared<FImportJob>();
	ImportJob->Plan = MoveTemp(Plan);
	ImportJob->Dna = DnaOptions;
	ImportJob->Dna.bReplace = false;
	if (ImportJob->Plan.Kind == EMwhImportKind::Template)
	{
		ImportJob->Template = TemplateOptions;
		ImportJob->Meshes = TemplateFiles;
	}
	ImportJob->Start = FPlatformTime::Seconds();
	ImportJob->StageStart = ImportJob->Start;
	DropHeldEdits();
	ImportJob->From = From;
	// (the history: the character as it is, before the import takes its place; Ctrl+Z comes back)
	const int32 TopBefore = UndoStack.IsEmpty() ? 0 : UndoStack.Last().Id;
	if (From == EImportFrom::MyPreset)
	{
		// (ApplyPreset made its step, or gave it the one of the preset it takes the place of)
		ImportJob->HistoryId = !UndoStack.IsEmpty() && UndoStack.Last().bWholeCharacter && UndoStack.Last().Label == FString::Printf(TEXT("Preset %s"), *Label) ? TopBefore : 0;
	}
	else
	{
		BeginEdit(From == EImportFrom::New ? FString(TEXT("New Character")) : From == EImportFrom::Mine ? FString::Printf(TEXT("Open %s"), *Label)
			: FString::Printf(TEXT("Import %s"), *Label), true, /*bWholeCharacter*/ true);
		ImportJob->HistoryId = !UndoStack.IsEmpty() && UndoStack.Last().Id != TopBefore ? UndoStack.Last().Id : 0;
	}
	if (ImportJob->HistoryId != 0 && !UndoStack.Last().View.bValid)
	{
		// (a character file brings how it is looked at: the way back holds what is on screen now)
		UndoStack.Last().View = CaptureView();
	}
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	BeginHold(Label, [Weak]()
		{
			if (AMwhSculptPlayerController* Self = Weak.Get(); Self && Self->ImportJob.IsValid())
			{
				Self->ImportJob->bStarted = true;
			}
		});
}

AMwhSculptPlayerController::EImportFrom AMwhSculptPlayerController::GetImportFrom() const
{
	return ImportJob.IsValid() ? ImportJob->From : EImportFrom::Files;
}

void AMwhSculptPlayerController::FinishImport(FString Message, bool bError)
{
	if (!ImportJob.IsValid())
	{
		return;
	}
	const bool bChanged = ImportJob->bChanged;
	const int32 HistoryId = ImportJob->HistoryId;
	const FString Name = ImportJob->Plan.Name;
	const bool bCharacterFile = ImportJob->Plan.Kind == EMwhImportKind::Character;
	const bool bReshaped = ImportJob->Plan.Kind == EMwhImportKind::Template;
	const EImportFrom From = ImportJob->From;
	const int32 LinkStep = ImportJob->LinkStep;
	const TArray<FString> MapsLost = bError ? TArray<FString>() : ImportJob->Plan.Document.MapsLost;
	const double Seconds = FPlatformTime::Seconds() - ImportJob->Start;
	ImportJob.Reset();
	++ImportsFinished;
	++CharacterEdits;
	if (bError)
	{
		// (what was changed before it failed is taken back, without a redo step; the hold ends by itself once the old character is back,
		// and the history keeps no entry for an import that did not happen. Only the import's own entry: one it did not push, a step
		// before it, stays)
		const bool bTakenBack = !UndoStack.IsEmpty() && HistoryId != 0 && UndoStack.Last().Id == HistoryId;
		if (bTakenBack)
		{
			const TSharedRef<const FHistoryEntry> Entry = MakeShared<const FHistoryEntry>(TakeBackLastStep());
			if (IsHolding())
			{
				// (the hold now puts the old character back, or still shows it: a Retry, or a preset picked before it ends, knows it)
				HoldEntry = Entry;
				HoldWardrobe.Reset();
				HoldBodyState.Reset();
				HoldStep = UndoStack.IsEmpty() ? 0 : UndoStack.Last().Id;
			}
			if (bChanged || bHoldChanged)
			{
				RestoreHistory(*Entry);   // (bHoldChanged: a preset that this one was picked over had begun to go on)
			}
			else if (AMwhLiveFace* Face = GetFace())
			{
				Face->ResumeWardrobeFetches();   // (let go for this pick: what the character wears is wanted again)
			}
		}
		const AMwhLiveFace* const Shown = GetFace();
		if ((bTakenBack || !bChanged) && Shown && Shown->GetStatus() == AMwhLiveFace::EStatus::Ready && !Message.Contains(TEXT("as it was")))
		{
			// (what is wrong with a DNA file comes without its full stop)
			Message += Message.EndsWith(TEXT(".")) ? TEXT(" The character is as it was.") : TEXT(". The character is as it was.");
		}
	}
	else
	{
		// (only now: an import that failed leaves the character its name)
		if (bReshaped)
		{
			// (a mesh reshapes the character there is: it keeps its name, and is no preset any more)
			AppliedPreset = INDEX_NONE;
		}
		else
		{
			TakeImportedName(Name, From);
		}
		// (a character opened from its file, or from a link, is there still; one fitted to a DNA is in no file yet, nor are the edits of an earlier
		// visit that kept them on this browser)
		TakeNewState(From == EImportFrom::Kept ? !bKeptFileUnsaved : bCharacterFile, From == EImportFrom::New || From == EImportFrom::MyPreset);
		if (From == EImportFrom::New || From == EImportFrom::Mine || From == EImportFrom::MyPreset)
		{
			MineState = From == EImportFrom::Mine ? CharacterState : MineState;
			Message.Reset();
		}
		else if (From == EImportFrom::Kept)
		{
			KeptName.Reset();
		}
		// (a character link is one step: undoing it brings the character before it back, not the link's preset without its edits)
		const int32 Steps = UndoStack.Num();
		if (LinkStep != 0 && HistoryId != 0 && Steps > 1 && UndoStack[Steps - 1].Id == HistoryId && UndoStack[Steps - 2].Id == LinkStep)
		{
			UndoStack[Steps - 2].Label = UndoStack[Steps - 1].Label;
			UndoStack.Pop();
		}
		if (IsHolding())
		{
			HoldStep = UndoStack.IsEmpty() ? 0 : UndoStack.Last().Id;
			bHoldChanged = true;
		}
	}
	const FString LostNames = FString::Join(MapsLost, TEXT(", "));
	const FString Lost = MapsLost.IsEmpty() ? FString() : MapsLost.Num() == 1 ? FString::Printf(TEXT("This skin map in the file could not be read and was left out: %s."), *LostNames)
		: FString::Printf(TEXT("These skin maps in the file could not be read and were left out: %s."), *LostNames);
	if (!Lost.IsEmpty() && !Message.IsEmpty())
	{
		Message += TEXT("\n") + Lost;
	}
	SetIOMessage(Message, bError, true);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_IMPORT %s seconds=%.2f"), bError ? TEXT("failed") : TEXT("done"), Seconds));
	if (!Lost.IsEmpty())
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_IMPORT_MAPS_LOST %d: %s"), MapsLost.Num(), *LostNames));
		ShowToast(Lost, 8.0);
	}
	else if (bError || From != EImportFrom::MyPreset)
	{
		ShowToast(bError ? FString(TEXT("The import failed: see the Import panel")) : From == EImportFrom::New ? FString(TEXT("New character"))
			: From == EImportFrom::Mine ? FString::Printf(TEXT("Opened %s"), *Name) : FString(TEXT("Imported")), 3.0);
	}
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
		const bool bReadHeadFirst = CVarReadHeadFirst.GetValueOnGameThread() != 0 && Job.ReadsHeadLater();
		if (Kind == EMwhImportKind::Character)
		{
			// (the states are tried on a copy before anything on screen changes: a damaged one is refused and the character stays)
			Go(EStage::Validate, TEXT("checking the character file"));
		}
		else if (Kind == EMwhImportKind::Legacy)
		{
			const bool bSetsBody = Job.Plan.Migration.BodyType != INDEX_NONE;
			Go(!bSetsBody ? EStage::Face : bReadHeadFirst ? EStage::ReadHead : EStage::Body, bSetsBody ? TEXT("setting the body") : TEXT("fitting the head"));
		}
		else if (Kind == EMwhImportKind::Template)
		{
			Go(EStage::Match, TEXT("matching the vertices"));
		}
		else if (Job.TakesRigs())
		{
			Go(EStage::Rig, TEXT("checking the rig"));
		}
		else
		{
			if (Job.Dna.bIsolateHead && !Job.Dna.bReplace && Job.Plan.HeadDna.IsValid())
			{
				Job.Plan.BodyDna.Reset();   // (Isolate Head from Body: the head alone)
			}
			const bool bFitsBody = Job.Plan.BodyDna.IsValid();
			Go(!bFitsBody ? EStage::Face : bReadHeadFirst ? EStage::ReadHead : EStage::Body, bFitsBody ? TEXT("fitting the body") : TEXT("fitting the head"));
		}
		return;
	}
	case EStage::Validate:
	{
		if (!Job.bValidateAsked)
		{
			Job.bValidateAsked = true;
			Face->ValidateStates(Job.Plan.Document.FaceState, Job.Plan.Document.BodyState, [WeakJob](const FString& Why, bool bBodyOwnShape)
				{
					if (const TSharedPtr<FImportJob> J = WeakJob.Pin())
					{
						if (bBodyOwnShape && !J->Plan.Document.BodyState.IsEmpty())
						{
							MwhPage::Line(TEXT("UE_RUN MWH_IMPORT_BODY own shape under a fixed type: read as blendable"));
							J->Plan.Document.BodyState.Last() = uint8(MwhBodyTypes::NumFixed);
						}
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
		if (Job.Plan.Document.HeadRig.IsValid() || Job.Plan.Document.BodyRig.IsValid())
		{
			Go(EStage::Rig, TEXT("checking the rig"));
			return;
		}
		Go(EStage::Apply, TEXT("putting the character on"));
		return;
	}
	case EStage::Rig:
	{
		// Import Whole Rig, or a character file with a rig in it: looked over before anything on screen changes
		const bool bFile = Kind == EMwhImportKind::Character;
		if (!Job.bRigAsked)
		{
			Job.bRigAsked = true;
			Face->CheckRigs(bFile ? Job.Plan.Document.HeadRig : Job.Plan.HeadDna, bFile ? Job.Plan.Document.BodyRig : Job.Plan.BodyDna, /*bSamePlace*/ !bFile, [WeakJob](const FString& Why)
				{
					if (const TSharedPtr<FImportJob> J = WeakJob.Pin())
					{
						J->RigError = Why;
						J->bRigDone = true;
					}
				});
			return;
		}
		if (!Job.bRigDone)
		{
			return;
		}
		if (!Job.RigError.IsEmpty())
		{
			MwhPage::Line(TEXT("UE_RUN MWH_IMPORT_RIG refused ") + Job.RigError);
			Fail(bFile ? FString(TEXT("The rig in this character file is damaged. Nothing was imported; the character on screen is as it was.")) : Job.RigError);
			return;
		}
		if (bFile)
		{
			Go(EStage::Apply, TEXT("putting the character on"));
			return;
		}
		Go(Job.Plan.BodyDna.IsValid() ? EStage::Body : EStage::Face, Job.Plan.BodyDna.IsValid() ? TEXT("fitting the body") : TEXT("fitting the head"));
		return;
	}
	case EStage::Match:
	{
		// From Template: the files' meshes in the MetaHuman's vertex order, before anything on screen changes
		if (!Job.Match.IsValid())
		{
			Job.Match = MakeShared<FImportJob::FMatchResult>();
			FMwhRigRequest Paths;
			Face->FillRigPaths(Paths);
			if (Job.Template.bReplace)
			{
				// (only the body, and the head for its neck)
				for (const EMwhTemplateSlot Part : { EMwhTemplateSlot::LeftEye, EMwhTemplateSlot::RightEye, EMwhTemplateSlot::Teeth })
				{
					Job.Meshes[Part].Reset();
				}
			}
			else if (Job.Template.bIsolateHead)
			{
				Job.Meshes[EMwhTemplateSlot::Body].Reset();
			}
			Face->RunModelJob([Match = Job.Match, Meshes = Job.Meshes, bByUvs = Job.Template.bMatchByUvs, Archetype = Paths.BodyArchetypeDna](FMwhFaceModel& FaceModel, FMwhBodyModel* BodyModel, FMwhFaceRig&)
				{
					MwhTemplate::FReferences References;
					Match->bRan = true;
					if (References.Read(FaceModel, BodyModel, Archetype, Meshes[EMwhTemplateSlot::Body].IsValid(), Match->Error))
					{
						MwhTemplate::Match(Meshes, References, bByUvs, Match->Vertices, Match->Error);
					}
				},
				[WeakJob]()
				{
					if (const TSharedPtr<FImportJob> J = WeakJob.Pin())
					{
						J->bMatchDone = true;
					}
				});
			return;
		}
		if (!Job.bMatchDone)
		{
			return;
		}
		if (!Job.Match->bRan || !Job.Match->Error.IsEmpty())
		{
			Fail(Job.Match->bRan ? Job.Match->Error : FString(TEXT("The face is not ready yet. Try again in a moment.")));
			return;
		}
		const bool bFitsBody = !Job.Match->Vertices[EMwhTemplateSlot::Body].IsEmpty() && !Job.Match->Vertices.bBodyAsShown;
		Go(bFitsBody ? EStage::Body : EStage::Face, bFitsBody ? TEXT("fitting the body") : TEXT("fitting the head"));
		return;
	}
	case EStage::ReadHead:
	{
		// A head's DNA file that comes with a body is read to its end first: the body's fit is the longest part of an import, and a head cut short was
		// refused only after it, with a changed body to put back. (Import Whole Rig looks both files over by itself: Rig)
		if (!Job.ReadHead.IsValid())
		{
			Job.ReadHead = MakeShared<FImportJob::FReadHead>();
			Face->RunModelJob([Read = Job.ReadHead, Bytes = Job.Plan.HeadDna](FMwhFaceModel&, FMwhBodyModel*, FMwhFaceRig&)
				{
					const double Start = FPlatformTime::Seconds();
					const TSharedPtr<IDNAReader> Head = MwhDna::ReadSource(*Bytes, /*bGeometryOnly*/ false, &Read->Error);
					if (Head.IsValid() && !MwhDna::IsHead(*Head))
					{
						Read->Error = FString::Printf(TEXT("This DNA file is not a MetaHuman head (%s)."), *MwhDna::Describe(*Head));
					}
					Read->Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
				},
				[WeakJob]()
				{
					if (const TSharedPtr<FImportJob> J = WeakJob.Pin())
					{
						J->bReadHeadDone = true;
					}
				});
			return;
		}
		if (!Job.bReadHeadDone)
		{
			return;
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_IMPORT_READ_HEAD ok=%d ms=%.0f"), Job.ReadHead->Error.IsEmpty() ? 1 : 0, Job.ReadHead->Ms));
		if (!Job.ReadHead->Error.IsEmpty())
		{
			Fail(Job.Plan.HeadName.IsEmpty() ? Job.ReadHead->Error : FString::Printf(TEXT("%s: %s"), *Job.Plan.HeadName, *Job.ReadHead->Error));
			return;
		}
		Go(EStage::Body, Kind == EMwhImportKind::Legacy ? TEXT("setting the body") : TEXT("fitting the body"));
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
			FMwhBodyRequest Request;
			if (Kind == EMwhImportKind::Template)
			{
				const FTemplateOptions& Options = Job.Template;
				const TArray<FVector3f>& HeadMesh = Job.Match->Vertices[EMwhTemplateSlot::Head];
				Request.TargetVertices = MakeShared<TArray<FVector3f>>(MoveTemp(Job.Match->Vertices[EMwhTemplateSlot::Body]));
				Request.bReplaceMesh = Options.bReplace;
				Request.bReplaceFitsHelpers = Options.bAutoRigHelperJoints;
				Request.bTargetInAPose = Options.bInAPose;
				Request.bDnaEstimateJoints = Options.bEstimateJoints;
				// (the head's neck goes with the body when it is replaced, and when the head is not aligned: then both stand as they were made)
				if (!HeadMesh.IsEmpty() && (Options.bReplace || !(Options.bAlignScale || Options.bAlignRotation || Options.bAlignTranslation)))
				{
					Request.NeckVertices = MakeShared<TArray<FVector3f>>(HeadMesh);
				}
			}
			else
			{
				Request.DnaBytes = Job.Plan.BodyDna;
				Request.bDnaEstimateJoints = Job.Dna.bEstimateJoints;
				if (Job.TakesRigs())
				{
					// (the model as near to it as it comes, then the file's mesh and joints to the point: the Creator's ImportBodyWholeRig)
					Request.bReplaceFitsFirst = true;
					Request.bReplaceMesh = true;
					Request.bReplaceJoints = true;
					Request.NeckDnaBytes = Job.Plan.HeadDna;
				}
				else if (Job.Dna.bReplace)
				{
					Request.bReplaceMesh = Job.Dna.bReplaceMesh;
					Request.bReplaceJoints = Job.Dna.bReplaceBodyJoints;
					Request.bReplaceFitsHelpers = Job.Dna.bAutoRigHelperJoints;
					Request.bReplaceTakesHelpers = Job.Dna.bImportHelperJoints;
					Request.NeckDnaBytes = Job.Dna.bReplaceMesh ? Job.Plan.HeadDna : nullptr;
				}
			}
			Face->ImportBody(MoveTemp(Request), [WeakJob](const FString& Error)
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
		// (a fixed body's file comes over the network the first time: without it the head would be fitted to the body before)
		if (Kind == EMwhImportKind::Legacy && Face->GetBodyType() != Job.Plan.Migration.BodyType)
		{
			const FString Problem = Face->TakeBodyProblem();
			Fail(Problem.IsEmpty() ? FString(TEXT("The character's body could not be loaded, so the import was stopped. Try again.")) : Problem);
			return;
		}
		Go(EStage::Face, TEXT("fitting the head"));
		return;
	}
	case EStage::Face:
	{
		const bool bHeadMesh = Kind == EMwhImportKind::Template && !Job.Match->Vertices[EMwhTemplateSlot::Head].IsEmpty();
		// (Replace without the rig is the body's: the head's file gave its neck, and the face stays)
		if (Kind == EMwhImportKind::Template ? !bHeadMesh || Job.Template.bReplace : !Job.Plan.HeadDna.IsValid() || (Job.Dna.bReplace && !Job.TakesRigs()))
		{
			Go(EStage::Apply, TEXT("finishing"));
			return;
		}
		if (Face->IsBusy())
		{
			return;
		}
		Job.bChanged = true;
		if (bHeadMesh)
		{
			// (the parts by their index in the face's DNA)
			const TSharedRef<TMap<int32, TArray<FVector3f>>> Parts = MakeShared<TMap<int32, TArray<FVector3f>>>();
			for (const TPair<EMwhTemplateSlot, int32>& Part : { TPair<EMwhTemplateSlot, int32>(EMwhTemplateSlot::Head, 0), TPair<EMwhTemplateSlot, int32>(EMwhTemplateSlot::Teeth, 1),
				TPair<EMwhTemplateSlot, int32>(EMwhTemplateSlot::LeftEye, 3), TPair<EMwhTemplateSlot, int32>(EMwhTemplateSlot::RightEye, 4) })
			{
				if (!Job.Match->Vertices[Part.Key].IsEmpty())
				{
					Parts->Add(Part.Value, Job.Match->Vertices[Part.Key]);
				}
			}
			// (a body brought into the A pose took its head along: the mesh's own place says nothing any more)
			const uint8 Boxes = AlignmentOf(Job.Template);
			const bool bReposed = !Job.Template.bInAPose && Job.Meshes[EMwhTemplateSlot::Body].IsValid();
			Face->ImportFaceMeshes(Parts, bReposed && (Boxes == 0 || Boxes == 255) ? uint8(4) : Boxes, /*bAdaptNeck*/ !Job.Template.bIsolateHead, [WeakJob](const FString& Error)
				{
					if (const TSharedPtr<FImportJob> J = WeakJob.Pin())
					{
						J->bFaceFitDone = true;
						J->FaceFitError = Error;
					}
				});
			Go(EStage::FaceWait, TEXT("fitting the head to the mesh"));
			return;
		}
		if (Job.TakesRigs())
		{
			// (where the file has it, neck and all, without the texture's fine shape: its rig is made for these very points)
			Face->ImportFaceDna(Job.Plan.HeadDna, /*Alignment*/ 0, /*bDropHighFrequency*/ true, INDEX_NONE, /*bAdaptNeck*/ false, [WeakJob](const FString& Error)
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
		// the legacy migration does not align the head (it was made on the same model); the Creator's From DNA aligns scale, rotation and translation
		Face->ImportFaceDna(Job.Plan.HeadDna, Kind == EMwhImportKind::Legacy ? uint8(0) : CVarDnaAlignment.GetValueOnGameThread() < 0 ? AlignmentOf(Job.Dna) : uint8(FMath::Clamp(CVarDnaAlignment.GetValueOnGameThread(), 0, 4)), /*bDropHighFrequency*/ false,
			Kind == EMwhImportKind::Legacy ? CVarLegacyVariant.GetValueOnGameThread() : INDEX_NONE, /*bAdaptNeck*/ Kind == EMwhImportKind::Legacy || !Job.Dna.bIsolateHead, [WeakJob](const FString& Error)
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
			Face->SetImportedRigs(Job.Plan.Document.HeadRig, Job.Plan.Document.BodyRig);
			HoldWardrobe = Job.Plan.Document.Wardrobe;   // (what a Retry puts on, if a piece of it does not arrive)
			HoldBodyState = Job.Plan.Document.BodyState;
			// (a character file brings its look: shown in Skin, as a preset is)
			ShowSkinMaterial();
			// (and how it was looked at: the lighting, the background, the framing ...; a file from before those leaves the view as it is)
			ApplyView(Job.Plan.Document.View);
			if (Job.Plan.Document.bHasLightRotation)
			{
				if (UMwhStageSubsystem* Stage = GetStage())
				{
					Stage->SetLightRotation(Job.Plan.Document.LightRotation);
				}
			}
			Message = FString::Printf(TEXT("Imported %s from %s."), *Job.Plan.Name, *Job.Plan.Summary);
			if (Job.Plan.Document.bRigsLeftOut)
			{
				Message += TEXT("\nThe rig it was imported with is too large for a browser to keep: it has one made here now.");
			}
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
				// (a file without a foundation colour of its own: the tone's)
				MwhSkinSynthesis::FollowSkinTone(*Model, nullptr, Doc.Look);
			}
			// (the underwear is the visitor's pick, as for a preset; the legacy file has none)
			const FMwhFaceLook& Current = Face->GetLook();
			Skin.UnderwearStyle = Current.SkinSettings.Skin.UnderwearStyle;
			Skin.bShowTopUnderwear = Current.SkinSettings.Skin.bShowTopUnderwear;
			Doc.Wardrobe = Migration.Wardrobe;
			// (it brings no garment: it wears the Sports Set, as a new character and a preset without clothes of their own do)
			if (Doc.Wardrobe.Outfit.Item.IsEmpty() && Doc.Wardrobe.Outfits.IsEmpty())
			{
				Doc.Wardrobe.Outfits.AddDefaulted_GetRef().Item = MwhUnderwear::SportsSetItem();
			}
			Face->LoadDocument(Doc);
			HoldWardrobe = Doc.Wardrobe;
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
			const TSharedPtr<const TArray<uint8>> HeadRig = Face->GetImportedHeadRig(), BodyRig = Face->GetImportedBodyRig();
			Face->ReapplyLookGeometry(/*bFittedHead*/ Job.bFaceFitDone, /*bOwnRig*/ Job.TakesRigs());
			// (a rig that came with a part this import did not touch stays that part's)
			Face->SetImportedRigs(Job.TakesRigs() && Job.Plan.HeadDna.IsValid() ? Job.Plan.HeadDna : HeadRig, Job.TakesRigs() && Job.Plan.BodyDna.IsValid() ? Job.Plan.BodyDna : BodyRig);
			// (one file changes its own part only)
			const TCHAR* Shapes = !Job.Plan.BodyDna.IsValid() ? TEXT("The face is the DNA's; the body and the look (skin, eyes, hair) are as they were.")
				: !Job.Plan.HeadDna.IsValid() ? TEXT("The body is the DNA's; the face and the look (skin, eyes, hair) are as they were.")
				: TEXT("The face and body shapes are the DNA's; the look (skin, eyes, hair) is as it was.");
			Message = FString::Printf(TEXT("Imported %s from %s.\n%s"), *Job.Plan.Name, *Job.Plan.Summary, Shapes);
			if (Kind == EMwhImportKind::Template)
			{
				Message = DescribeTemplate(Job.Meshes, Job.Template.bReplace, Job.Match->Vertices.bBodyAsShown);
			}
			else if (Job.TakesRigs())
			{
				const TCHAR* Parts = !Job.Plan.BodyDna.IsValid() ? TEXT("The head is") : !Job.Plan.HeadDna.IsValid() ? TEXT("The body is") : TEXT("The head and the body are");
				// (the head's neck is the file's, as in the Creator: FMwhFaceRequest::bAdaptNeck off)
				Message = FString::Printf(TEXT("%s the DNA's now, with its own rig. The look (skin, eyes, hair) is as it was.\nWhen you change the shape, the rig is made here again.%s"), Parts,
					Job.Plan.HeadDna.IsValid() ? TEXT("\nThe head no longer follows the body: after a change of the body the neck may not meet it.") : TEXT(""));
				// (at once, as the Creator shows it rigged after such an import)
				Face->Rig();
			}
			else if (Job.Dna.bReplace)
			{
				Message = FString::Printf(TEXT("The body has the %s of %s now. The face and the look are as they were."), Job.Dna.bReplaceMesh && Job.Dna.bReplaceBodyJoints ? TEXT("mesh and joints")
					: Job.Dna.bReplaceMesh ? TEXT("mesh") : TEXT("joints"), *Job.Plan.BodyName);
			}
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
	DescribeDocument(OutDocument);
	return true;
}

const TCHAR* AMwhSculptPlayerController::WhyNoExport(const FExportOptions& Options) const
{
	if ((Options.Kind == FExportOptions::EKind::Dna && !Options.bDnaHead && !Options.bDnaBody)
		|| (Options.Kind == FExportOptions::EKind::Geometry && !Options.bGeometryHead && !Options.bGeometryBody && !Options.bGeometryMerged))
	{
		return TEXT("Nothing is ticked: turn on at least one of the parts above.");
	}
	if (!IsViewReady())
	{
		return TEXT("The Creator is still starting up.");
	}
	return nullptr;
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
	if (const TCHAR* const Why = WhyNoExport(Options))
	{
		SetIOMessage(Why, true, false);
		return;
	}
	FModuleManager::Get().LoadModule(TEXT("ImageWrapper"));   // (loaded here: the tasks that write the PNG files may not)
	ExportJob = MakeShared<FExportJob>();
	ExportJob->Options = Options;
	ExportJob->Name = MwhExport::SafeFileName(CharacterName);
	ExportJob->bAfterHistory = IsHistoryQueued();
	ExportJob->Start = FPlatformTime::Seconds();
	ExportJob->Model = MakeShared<FExportJob::FModelResult>();
	ExportJob->Png = MakeShared<FExportJob::FPngResult>();
	if (Options.Kind == FExportOptions::EKind::Dcc && !Options.bCompressInZip)
	{
		ExportJob->bToFolder = true;
		if (Options.Directory.IsEmpty() && MwhPage::CanSaveToFolder())
		{
			// (now, while the browser still takes the click for the visitor's own)
			MwhPage::PickSaveFolder();
			ExportJob->Stage = FExportJob::EStage::WaitFolder;
		}
		else if (Options.Directory.IsEmpty() && MwhPage::CanTransferFiles())
		{
			ExportJob->bToFolder = false;
			ExportJob->Options.bCompressInZip = true;
		}
	}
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
	const bool bSave = ExportJob->Options.Kind == FExportOptions::EKind::Character;
	// (the browser's folder dialog closed without a folder: the visitor's own choice, no failure)
	const bool bNoFolder = bError && ExportJob->Stage == FExportJob::EStage::WaitFolder;
	const FString FileName = ExportJob->Name + TEXT(".mwh");
	if (!bError && ExportJob->CharacterState != INDEX_NONE)
	{
		SavedStates.Add(ExportJob->CharacterState);
		if (!IsComparing() && LeftUnsaved == ExportJob->LeftBefore)
		{
			// (one left behind before this character was saved is not asked for any more: with the star gone, the question would come without a reason
			// on screen. Compare's two are both the visitor's; and edits made while a package was being written, then left for a preset, are in no file)
			LeftUnsaved = INDEX_NONE;
		}
	}
	if (ExportJob->bToFolder)
	{
		MwhPage::ReleaseSaveFolder();
	}
	// (a model task or an encode still running writes into results this job owns: they stay alive until it is done)
	ExportJob.Reset();
	SetIOMessage(Message, bError && !bNoFolder, false);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EXPORT %s seconds=%.2f"), bNoFolder ? TEXT("no folder") : bError ? TEXT("failed") : TEXT("done"), Seconds));
	ShowToast(bSave ? (bError ? FString(TEXT("The character was not saved: see the Export panel")) : FString::Printf(TEXT("Saved %s"), *FileName))
		: FString(bNoFolder ? TEXT("Nothing was exported") : bError ? TEXT("The export failed: see the Export panel") : TEXT("Exported")), 3.0);
}

void AMwhSculptPlayerController::DropWaitingExport()
{
	if (ExportJob.IsValid() && ExportJob->Stage <= FExportJob::EStage::Capture)
	{
		FinishExport(TEXT("Another character was picked before this one was saved. Nothing was written."), true);
	}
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
	// (what the message adds to the files' names: what is not in them, or not in full)
	auto Notes = [&Job]()
	{
		FString Out = Job.Missing.IsEmpty() ? FString() : FString::Printf(TEXT(" Not in it, because it could not be loaded: %s."), *FString::Join(Job.Missing, TEXT(", ")));
		if (Job.bMapsPartial)
		{
			Out += TEXT(" Some maps did not finish loading at full resolution: they are at lower detail. Export again in a moment for the full maps.");
		}
		return Out;
	};
	// the DNAs and the file need the face and the body as they are: nothing queued, the body there
	const bool bNeedsBody = bNeedsModel || bNeedsDocument;

	switch (Job.Stage)
	{
	case EStage::WaitFolder:
	{
		Job.Text = TEXT("choose a folder for the files");
		const MwhPage::EFolderState Folder = MwhPage::PollSaveFolder();
		if (Folder == MwhPage::EFolderState::Asking)
		{
			return;
		}
		if (Folder != MwhPage::EFolderState::Ready)
		{
			FinishExport(TEXT("No folder was chosen. Nothing was written."), true);
			return;
		}
		// (the time in the dialog is the visitor's: the wait for the skin's maps below begins now)
		Job.Start = FPlatformTime::Seconds();
		Job.Stage = EStage::WaitBody;
		return;
	}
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
		// (an edit or an Undo pressed before Save that still waits for its turn is part of the character, as one on its way to the models is)
		Job.bAfterHistory = Job.bAfterHistory && IsHistoryQueued();
		if (Face->IsBusy() || IsHistoryBusy() || Job.bAfterHistory || WaitingEdit || (bNeedsMaps && IsSkinLoading() && FPlatformTime::Seconds() - Job.Start < 60.0))
		{
			return;
		}
		// Everything is taken in this one tick, with nothing on its way: the file, the skin's maps and tone, and the models' job, which runs before
		// any edit asked for later. The visitor may go on: the package is the character of this moment
		Job.Stage = EStage::Capture;
	}
	[[fallthrough]];
	case EStage::Capture:
	{
		Job.Title = CharacterName;
		Job.Name = MwhExport::SafeFileName(CharacterName);
		if (bNeedsMaps)
		{
			UTexture2D *Albedo = nullptr, *Normal = nullptr, *Cavity = nullptr;
			const UMwhFaceAppearance* Appearance = Face->GetAppearance();
			if (!Appearance || !Appearance->GetShownMaps(Albedo, Normal, Cavity, Job.Tone, Job.MapIndex))
			{
				FinishExport(TEXT("The skin's textures are not loaded yet. Wait for the face to finish loading, then try again."), true);
				return;
			}
			const FMwhTextureMaterialOverrides& Overrides = GetLook().SkinSettings.TextureMaterialOverrides;
			const int32 OwnMaps[3] = { MwhSkinMaps::FaceColor, MwhSkinMaps::FaceNormal, MwhSkinMaps::FaceCavity };
			for (int32 Index = 0; Index < 3; ++Index)
			{
				const FMwhSkinMapOverride* Own = Overrides.bEnableTextureOverrides ? MwhSkinMaps::Of(Overrides, OwnMaps[Index]) : nullptr;
				Job.OwnKeys[Index] = Own ? Own->Key : FString();
			}
			for (int32 Index = 0; Index < 6; ++Index)
			{
				const int32 Wrinkle = Index < 3 ? MwhSkinMaps::FaceColorCM1 + Index : MwhSkinMaps::FaceNormalWM1 + Index - 3;
				const FMwhSkinMapOverride* Own = Overrides.bEnableTextureOverrides ? MwhSkinMaps::Of(Overrides, Wrinkle) : nullptr;
				Job.OwnWrinkles[Index] = Own ? Own->Key : FString();
			}
			Job.Albedo.Reset(Albedo);
			Job.Normal.Reset(Normal);
			Job.Cavity.Reset(Cavity);
			CaptureMoreMaps(Job);
		}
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
			Job.CharacterState = IsPointerDown() ? INDEX_NONE : CharacterState;
			Job.LeftBefore = LeftUnsaved;
			if (Kind == EKind::Character)
			{
				KeepSaved(Job.Mwh, Job.CharacterState);
			}
		}
		Job.Stage = EStage::Model;
	}
	[[fallthrough]];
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
			const bool bFullBody = Kind == EKind::Geometry && Options.bGeometryMerged;
			const bool bMasks = Kind == EKind::Dcc;
			FMwhRigRequest Paths;
			Face->FillRigPaths(Paths);
			const TSharedPtr<FExportJob::FModelResult> Result = Job.Model;
			const FString Name = Job.Name;
			Face->RunModelJob(
				[Result, Paths, bDna, bGeometry, bHeadDna, bBodyDna, bFullBody, bMasks, Parts, Name](FMwhFaceModel& FaceModel, FMwhBodyModel* Body, FMwhFaceRig& Rig)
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
						// the shapes only (the state's DNA aligned with the body, the body's)
						if (!FMwhFaceRig::BuildShapeDnas(Paths, FaceModel, Body, FaceDna, BodyDna, Error))
						{
							Result->Error = Error.IsEmpty() ? TEXT("The meshes could not be read.") : Error;
							return;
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
						if ((GlbParts.bHead || GlbParts.bBody) && !MwhExport::BuildGlb(FaceDna.Get(), BodyDna.Get(), GlbParts, Name, Result->Glb, Error))
						{
							Result->Error = Error;
							return;
						}
						if (bFullBody)
						{
							GlbParts.bHead = GlbParts.bBody = GlbParts.bMerged = true;
							if (!MwhExport::BuildGlb(FaceDna.Get(), BodyDna.Get(), GlbParts, Name + TEXT("_FullBody"), Result->GlbFullBody, Error))
							{
								Result->Error = Error;
								return;
							}
						}
					}
					if (bMasks)
					{
						MwhExport::ReadDccMasks(Result->Masks);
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
		UTexture2D* const Albedo = Job.Albedo.Get();
		UTexture2D* const Normal = Job.Normal.Get();
		UTexture2D* const Cavity = Job.Cavity.Get();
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
		const TArray<FString> OwnKeys(Job.OwnKeys, 3);
		UE::Tasks::Launch(UE_SOURCE_LOCATION, [Png, Size, AlbedoSource, NormalSource, CavitySource, Tone, OwnKeys, bKeepSkin = Kind == EKind::Dcc]()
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
				if (bKeepSkin)
				{
					Png->Skin = MoveTemp(Albedo);
				}
				// (the visitor's own maps go out as they came in)
				TArray<uint8>* const Made[3] = { &Png->Albedo, &Png->Normal, &Png->Cavity };
				for (int32 Index = 0; Index < 3; ++Index)
				{
					TArray<uint8> Own;
					if (!OwnKeys[Index].IsEmpty() && MwhSkinMaps::AsPng(OwnKeys[Index], Own))
					{
						*Made[Index] = MoveTemp(Own);
					}
				}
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
		for (MwhExport::FMap& Map : Job.More)
		{
			if (Map.Bake.IsValid() && Map.Bake->Values->Kind == MwhExport::EBake::Head)
			{
				MwhExport::SetHeadSkin(*Map.Bake, MoveTemp(Job.Png->Skin), Job.MapSize);
			}
		}
		Job.Stage = EStage::MoreMaps;
		return;
	}
	case EStage::MoreMaps:
	{
		if (MakeMoreMaps(Job))
		{
			Job.Stage = EStage::Deliver;
		}
		return;
	}
	case EStage::Deliver:
	{
		const FString& Name = Job.Name;
		TArray<MwhZip::FEntry> Files;
		// (moved in: the job ends here, and the maps and the DNAs are large)
		// (a PNG and a .mwh are packed already: the ZIP stores them)
		auto Add = [&Files](const FString& FileName, TArray<uint8>& Data) { Files.Add({ FileName, MoveTemp(Data), FileName.EndsWith(TEXT(".png")) || FileName.EndsWith(TEXT(".mwh")) }); };
		FString ZipName;
		switch (Kind)
		{
		case EKind::Character:
			Add(Name + TEXT(".mwh"), Job.Mwh);
			break;
		case EKind::Dna:
			if (Job.Options.bDnaHead)
			{
				Add(Name + TEXT("_Head.dna"), Job.Model->HeadDna);
			}
			if (Job.Options.bDnaBody)
			{
				Add(Name + TEXT("_Body.dna"), Job.Model->BodyDna);
			}
			ZipName = Name + TEXT("_dna.zip");
			break;
		case EKind::Geometry:
			if (Job.Options.bGeometryHead || Job.Options.bGeometryBody)
			{
				Add(Name + (!Job.Options.bGeometryBody ? TEXT("_Head") : !Job.Options.bGeometryHead ? TEXT("_Body") : TEXT("")) + TEXT(".glb"), Job.Model->Glb);
			}
			if (Job.Options.bGeometryMerged)
			{
				Add(Name + TEXT("_FullBody.glb"), Job.Model->GlbFullBody);
			}
			ZipName = Name + TEXT("_geometry.zip");
			break;
		case EKind::Textures:
			// (the Creator's Save Face Textures: a file per map, the character's name before the map's)
			Add(Name + TEXT("_Basecolor.png"), Job.Png->Albedo);
			Add(Name + TEXT("_Normal.png"), Job.Png->Normal);
			Add(Name + TEXT("_Cavity.png"), Job.Png->Cavity);
			for (TPair<FString, TArray<uint8>>& Picture : Job.Pictures)
			{
				Add(Name + TEXT("_") + Picture.Key + TEXT(".png"), Picture.Value);
			}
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
			TArray<FString> MapFiles = { TEXT("Head_Basecolor.png"), TEXT("Head_Normal.png"), TEXT("Head_Cavity.png") };
			FString ThumbnailFile;
			for (TPair<FString, TArray<uint8>>& Picture : Job.Pictures)
			{
				const FString File = Picture.Key + TEXT(".png");
				if (Picture.Key == Name)
				{
					ThumbnailFile = File;
					Add(File, Picture.Value);
					continue;
				}
				MapFiles.Add(File);
				Add(TEXT("Maps/") + File, Picture.Value);
			}
			MapFiles.Sort();
			TArray<FString> MaskFiles;
			for (TPair<FString, TArray<uint8>>& Mask : Job.Model->Masks)
			{
				MaskFiles.Add(Mask.Key);
				Add(TEXT("Masks/") + Mask.Key, Mask.Value);
			}
			if (MaskFiles.IsEmpty())
			{
				Job.Missing.Add(TEXT("the masks"));
			}
			Add(Name + TEXT(".mwh"), Job.Mwh);
			Add(Name + TEXT(".glb"), Job.Model->Glb);
			auto Strings = [](const TArray<FString>& Values)
			{
				TArray<TSharedPtr<FJsonValue>> Out;
				for (const FString& Value : Values)
				{
					Out.Add(MakeShared<FJsonValueString>(Value));
				}
				return Out;
			};
			// (the Creator's keys, whose first letter its converter writes small)
			TSharedRef<FJsonObject> Manifest = MakeShared<FJsonObject>();
			Manifest->SetStringField(TEXT("metaHumanName"), Job.Title);
			Manifest->SetStringField(TEXT("exportPluginVersion"), TEXT("MetaWebHuman 1"));
			Manifest->SetStringField(TEXT("exportEngineVersion"), TEXT("5.9"));
			Manifest->SetStringField(TEXT("exportedAt"), FDateTime::Now().ToString());
			TSharedRef<FJsonObject> DnaObject = MakeShared<FJsonObject>();
			DnaObject->SetStringField(TEXT("head"), TEXT("head.dna"));
			DnaObject->SetStringField(TEXT("body"), TEXT("body.dna"));
			Manifest->SetObjectField(TEXT("dna"), DnaObject);
			Manifest->SetStringField(TEXT("thumbnail"), ThumbnailFile);
			TSharedRef<FJsonObject> Folders = MakeShared<FJsonObject>();
			Folders->SetStringField(TEXT("maps"), TEXT("Maps"));
			Folders->SetStringField(TEXT("masks"), TEXT("Masks"));
			Manifest->SetObjectField(TEXT("folders"), Folders);
			TSharedRef<FJsonObject> FilesObject = MakeShared<FJsonObject>();
			FilesObject->SetArrayField(TEXT("maps"), Strings(MapFiles));
			FilesObject->SetArrayField(TEXT("masks"), Strings(MaskFiles));
			Manifest->SetObjectField(TEXT("files"), FilesObject);
			// (this port's additions: the character file and the geometry that come with the package; the face texture index the maps were made for)
			Manifest->SetStringField(TEXT("MetaWebHumanCharacter"), Name + TEXT(".mwh"));
			Manifest->SetStringField(TEXT("MetaWebHumanGeometry"), Name + TEXT(".glb"));
			Manifest->SetNumberField(TEXT("FaceTextureIndex"), Job.MapIndex);
			Manifest->SetNumberField(TEXT("MapSize"), Job.MapSize);
			MwhZip::FEntry& Entry = Files.AddDefaulted_GetRef();
			Entry.Name = TEXT("ExportManifest.json");
			MwhIO::AppendUtf8(Entry.Data, MwhIO::PrettyJson(Manifest));
			// (Archive Name, else the character's name)
			ZipName = Job.Options.ArchiveName.TrimStartAndEnd();
			ZipName.RemoveFromEnd(TEXT(".zip"));
			ZipName = (ZipName.IsEmpty() ? Name : MwhExport::SafeFileName(ZipName)) + TEXT(".zip");
			break;
		}
		}
		// one file as it is; several in one ZIP (a page that downloads many files at once is asked by the browser to allow it)
		if (Job.bToFolder)
		{
			for (MwhZip::FEntry& File : Files)
			{
				Job.Outputs.Add({ Name / File.Name, MoveTemp(File.Data) });
			}
		}
		else if (Files.Num() == 1 && (ZipName.IsEmpty() || Kind == EKind::Dna || Kind == EKind::Geometry))
		{
			Job.Outputs.Add({ Files[0].Name, MoveTemp(Files[0].Data) });
		}
		else
		{
			Job.Text = TEXT("packing the files");
			Job.Outputs.Add({ ZipName.IsEmpty() ? Name + TEXT(".zip") : ZipName, TArray<uint8>() });
			Job.Zip = MakeShared<FExportJob::FZipResult>();
			Job.Zip->Files = MoveTemp(Files);
			UE::Tasks::Launch(UE_SOURCE_LOCATION, [Zip = Job.Zip]()
				{
					Zip->bOk = MwhZip::Write(Zip->Files, Zip->Bytes, /*bDeflate*/ true);
					Zip->Files.Empty();
					Zip->bDone = true;
				});
		}
		Job.Stage = EStage::Pack;
		return;
	}
	case EStage::Pack:
	{
		if (Job.Zip.IsValid())
		{
			if (!Job.Zip->bDone)
			{
				return;
			}
			if (!Job.Zip->bOk)
			{
				FinishExport(TEXT("The files could not be packed."), true);
				return;
			}
			Job.Outputs[0].Value = MoveTemp(Job.Zip->Bytes);
		}
		if (Job.bToFolder && Job.Options.Directory.IsEmpty() && MwhPage::CanTransferFiles())
		{
			for (TPair<FString, TArray<uint8>>& Output : Job.Outputs)
			{
				MwhPage::SaveToFolder(Output.Key, Output.Value.GetData(), Output.Value.Num());
				Output.Value.Empty();
			}
			Job.Text = TEXT("writing the files");
			Job.Stage = EStage::Folder;
			return;
		}
		TArray<FString> Delivered;
		for (const TPair<FString, TArray<uint8>>& Output : Job.Outputs)
		{
			bool bOk = false;
			if (!Job.Options.Directory.IsEmpty() || !MwhPage::CanTransferFiles())
			{
				const FString Directory = Job.Options.Directory.IsEmpty() ? FPaths::ProjectSavedDir() / TEXT("MwhIO/export") : Job.Options.Directory;
				const FString Path = Directory / Output.Key;
				IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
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
		if (Job.bToFolder)
		{
			Delivered = { FString::Printf(TEXT("%d files in the folder %s"), Job.Outputs.Num(), *Job.Name) };
		}
		FinishExport(FString::Printf(TEXT("Exported %s: %s.%s"), *Job.Title, *FString::Join(Delivered, TEXT(", ")), *Notes()), false);
		return;
	}
	case EStage::Folder:
	{
		int32 Failed = 0;
		if (MwhPage::FilesBeingSaved(Failed) > 0)
		{
			return;
		}
		if (Failed > 0)
		{
			FinishExport(FString::Printf(TEXT("%d of the %d files could not be written into the folder."), Failed, Job.Outputs.Num()), true);
			return;
		}
		FinishExport(FString::Printf(TEXT("Exported %s: %d files in the folder %s.%s"), *Job.Title, Job.Outputs.Num(), *Job.Name, *Notes()), false);
		return;
	}
	}
}

void AMwhSculptPlayerController::CaptureMoreMaps(FExportJob& Job)
{
	AMwhLiveFace* Face = GetFace();
	Job.ToneU = Face->GetLook().SkinSettings.Skin.U;
	Job.Fetched = MakeShared<FExportJob::FFetched>();
	Face->GetAppearance()->WithExportMaps(Job.MapIndex, [Fetched = Job.Fetched](UMwhFaceAnimatedMaps* Animated, UTexture2D* Eyelashes)
		{
			Fetched->Animated.Reset(Animated);
			Fetched->Eyelashes.Reset(Eyelashes);
			Fetched->bDone = true;
		});
	if (Job.Options.Kind != FExportOptions::EKind::Dcc)
	{
		return;
	}
	auto AddNormal = [&Job](const TCHAR* Name, UTexture2D* Texture)
	{
		if (Texture)
		{
			MwhExport::FMap& Map = Job.More.AddDefaulted_GetRef();
			Map.Name = Name;
			Map.Kind = MwhExport::EMap::Normal;
			Map.Texture.Reset(Texture);
		}
		else
		{
			Job.Missing.Add(Name);
		}
	};
	UTexture2D *Eyes = nullptr, *Teeth = nullptr;
	Face->GetAppearance()->GetEyeAndTeethNormals(Eyes, Teeth);
	const UMwhBodyAppearance* Body = Face->GetBodyAppearance();
	AddNormal(TEXT("Body_Normal"), Body ? Body->GetNormalMap() : nullptr);
	AddNormal(TEXT("Eyes_Normal"), Eyes);
	AddNormal(TEXT("Teeth_Normal"), Teeth);
	const TArray<TObjectPtr<UTexture2D>>& OwnMaps = Face->GetAppearance()->GetOwnMaps();
	auto AddBake = [&Job, &OwnMaps](const TCHAR* Name, MwhExport::EBake Kind, const UMaterialInstanceDynamic* Material)
	{
		FString Lacks;
		if (const TSharedPtr<MwhExport::FBake> Bake = MwhExport::CaptureBake(Kind, Material, Job.Options.bBakeMakeup, Lacks))
		{
			if (UTexture2D* const Skin = Kind == MwhExport::EBake::Head && OwnMaps.IsValidIndex(MwhSkinMaps::FaceColor) ? OwnMaps[MwhSkinMaps::FaceColor].Get() : nullptr)
			{
				MwhExport::SetOwnHeadSkin(*Bake, Skin);
			}
			MwhExport::FMap& Map = Job.More.AddDefaulted_GetRef();
			Map.Name = Name;
			Map.Bake = Bake;
		}
		else
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EXPORT bake %s not made: %s is not there"), Name, *Lacks));
			Job.Missing.Add(Kind == MwhExport::EBake::Head ? TEXT("the accents, freckles and makeup of Head_Basecolor") : Name);
		}
	};
	AddBake(TEXT("Head_Basecolor"), MwhExport::EBake::Head, Face->GetAppearance()->GetHeadMaterial());
	AddBake(TEXT("Body_Basecolor"), MwhExport::EBake::Body, Body ? Body->GetMaterial() : nullptr);
	AddBake(TEXT("Eyes_Color"), MwhExport::EBake::Eyes, Face->GetAppearance()->GetEyeMaterial());
	AddBake(TEXT("Teeth_Color"), MwhExport::EBake::Teeth, Face->GetAppearance()->GetTeethMaterial());
	AddBake(TEXT("Head_SRMF"), MwhExport::EBake::HeadSrmf, Face->GetAppearance()->GetHeadMaterial());
	AddBake(TEXT("Body_SRMF"), MwhExport::EBake::BodySrmf, Body ? Body->GetMaterial() : nullptr);

	// the thumbnail: the head as it stands on screen now (half its height is about 14 cm; with the hair 18)
	Job.Thumb = MakeShared<FExportJob::FThumb>();
	const FVector Head = Face->GetFaceCenter();
	FVector2D At, Above;
	int32 ViewX = 0, ViewY = 0;
	GetViewportSize(ViewX, ViewY);
	if (ViewX > 0 && ViewY > 0 && ProjectWorldLocationToScreen(Head, At, false) && ProjectWorldLocationToScreen(Head + FVector(0.0, 0.0, 18.0), Above, false))
	{
		// (a head too small for a picture of its own, or beside the frame: the whole frame)
		const double Half = FMath::Abs(At.Y - Above.Y) / ViewY;
		if (Half > 0.04 && At.X > 0.0 && At.X < ViewX && At.Y > 0.0 && At.Y < ViewY)
		{
			Job.Thumb->Centre = At / double(ViewY);
			Job.Thumb->HalfSize = Half;
		}
	}
	const TSharedPtr<FExportJob::FThumb> Thumb = Job.Thumb;
	if (!AskPicture([Thumb](const TSharedRef<TArray<FColor>>& Pixels, int32 Width, int32 Height)
		{
			Thumb->Pixels = Pixels;
			Thumb->Width = Width;
			Thumb->Height = Height;
			Thumb->bDone = true;
		}))
	{
		Thumb->bDone = true;
	}
}

bool AMwhSculptPlayerController::MakeMoreMaps(FExportJob& Job)
{
	const double Now = FPlatformTime::Seconds();
	if (Job.MoreStart == 0.0)
	{
		Job.MoreStart = Now;
	}
	const bool bDcc = Job.Options.Kind == FExportOptions::EKind::Dcc;
	if (!Job.bMoreListed)
	{
		if (Job.Fetched.IsValid() && !Job.Fetched->bDone && Now - Job.MoreStart < 90.0)
		{
			Job.Text = FString::Printf(TEXT("fetching the wrinkle maps (%.0f s)"), Now - Job.MoreStart);
			return false;
		}
		Job.bMoreListed = true;
		const UMwhFaceAnimatedMaps* Animated = Job.Fetched.IsValid() ? Job.Fetched->Animated.Get() : nullptr;
		const UMwhSkinModel* Model = GetSkinModel();
		// (in the package a face map is a head's, "Head_Normal"; as a face texture it has the character's name before it)
		const FString Prefix = bDcc ? TEXT("Head_") : TEXT("");
		int32 Found = 0;
		for (int32 Index = 0; Index < 3; ++Index)
		{
			MwhExport::FMap Color;
			Color.Name = FString::Printf(TEXT("%sBasecolor_Animated_CM%d"), *Prefix, Index + 1);
			Color.Kind = MwhExport::EMap::Animated;
			if (!Job.OwnWrinkles[Index].IsEmpty())
			{
				Color.OwnKey = Job.OwnWrinkles[Index];
				Job.More.Add(MoveTemp(Color));
				++Found;
			}
			else if (Animated && Model && Animated->ColorHF.IsValidIndex(Index) && Animated->ColorHF[Index] && MwhSkinSynthesis::ComputeAnimated(*Model, *Animated, Index, Job.ToneU, Color.Tone))
			{
				Color.Texture.Reset(Animated->ColorHF[Index]);
				Job.More.Add(MoveTemp(Color));
				++Found;
			}
			const FString& OwnNormal = Job.OwnWrinkles[3 + Index];
			if (!OwnNormal.IsEmpty() || (Animated && Animated->NormalDelta.IsValidIndex(Index) && Animated->NormalDelta[Index]))
			{
				MwhExport::FMap& Normal = Job.More.AddDefaulted_GetRef();
				Normal.Name = FString::Printf(TEXT("%sNormal_Animated_WM%d"), *Prefix, Index + 1);
				Normal.OwnKey = OwnNormal;
				if (OwnNormal.IsEmpty())
				{
					Normal.Texture.Reset(Animated->NormalDelta[Index]);
				}
				++Found;
			}
		}
		if (Found < 6)
		{
			Job.Missing.Add(Found == 0 ? TEXT("the wrinkle maps") : TEXT("some of the wrinkle maps"));
		}
		if (bDcc)
		{
			if (UTexture2D* Eyelashes = Job.Fetched.IsValid() ? Job.Fetched->Eyelashes.Get() : nullptr)
			{
				MwhExport::FMap& Map = Job.More.AddDefaulted_GetRef();
				Map.Name = TEXT("Eyelashes_Color");
				Map.Kind = MwhExport::EMap::Eyelashes;
				Map.Texture.Reset(Eyelashes);
			}
			else
			{
				Job.Missing.Add(TEXT("Eyelashes_Color"));
			}
		}
	}
	if (Job.One.IsValid())
	{
		if (!Job.One->bDone)
		{
			return false;
		}
		// (after the maps of the list comes the thumbnail, with the character's name)
		const bool bThumbnail = !Job.More.IsValidIndex(Job.NextMap);
		const bool bHeadColour = !bThumbnail && Job.More[Job.NextMap].Name == TEXT("Head_Basecolor");
		if (Job.One->bOk && bHeadColour)
		{
			// (in the place of the skin's own map, which stays where this one could not be made)
			Job.Png->Albedo = MoveTemp(Job.One->Bytes);
		}
		else if (Job.One->bOk)
		{
			Job.Pictures.Emplace(bThumbnail ? Job.Name : Job.More[Job.NextMap].Name, MoveTemp(Job.One->Bytes));
		}
		else
		{
			Job.Missing.Add(bThumbnail ? FString(TEXT("the thumbnail")) : bHeadColour ? FString(TEXT("the accents, freckles and makeup of Head_Basecolor")) : Job.More[Job.NextMap].Name);
		}
		Job.One.Reset();
		++Job.NextMap;
		return false;
	}
	if (Job.NextMap > Job.More.Num())
	{
		return true;
	}
	if (Job.NextMap == Job.More.Num())
	{
		if (!Job.Thumb.IsValid())
		{
			return true;
		}
		// (a frame that never comes, in a hidden tab, is given up by TickSaving after three seconds)
		if (!Job.Thumb->bDone && IsPicturePending())
		{
			return false;
		}
		Job.Text = TEXT("making the thumbnail");
		Job.One = MakeShared<FExportJob::FOnePng>();
		UE::Tasks::Launch(UE_SOURCE_LOCATION, [One = Job.One, Pixels = Job.Thumb->Pixels, Width = Job.Thumb->Width, Height = Job.Thumb->Height, Centre = Job.Thumb->Centre,
			HalfSize = Job.Thumb->HalfSize]()
			{
				TArray<FColor> Square;
				int32 Size = 0;
				const FVector2D Middle = HalfSize > 0.0 ? Centre * double(Height) : FVector2D(Width * 0.5, Height * 0.5);
				One->bOk = Pixels.IsValid() && MwhExport::CutSquare(*Pixels, Width, Height, Middle, (HalfSize > 0.0 ? HalfSize : 0.5) * Height, 1024, Square, Size)
					&& MwhExport::EncodeOpaquePng(Square, Size, Size, One->Bytes);
				One->bDone = true;
			});
		return false;
	}

	// every map in full first, and a second for them to reach the graphics card (as the skin's own maps need, see Textures)
	if (Job.MoreInAt == 0.0)
	{
		bool bAllIn = true;
		for (const MwhExport::FMap& Map : Job.More)
		{
			auto Ask = [&bAllIn](UTexture2D* Texture)
			{
				if (Texture)
				{
					// (long enough for all of them to be read one after the other)
					Texture->SetForceMipLevelsToBeResident(90.f);
					// (one that is not streamed, as a visitor's own, is there in full)
					bAllIn = (!Texture->IsStreamable() || Texture->GetNumResidentMips() >= Texture->GetNumMipsAllowed(false)) && bAllIn;
				}
			};
			Ask(Map.Texture.Get());
			if (Map.Bake.IsValid())
			{
				for (const TStrongObjectPtr<UTexture2D>& Layer : Map.Bake->Textures)
				{
					Ask(Layer.Get());
				}
			}
		}
		if (!bAllIn && Now - Job.MoreStart < 150.0)
		{
			Job.Text = TEXT("loading the other maps at full resolution");
			return false;
		}
		// (they would not load in that time: they are read as they are, and the message says so)
		Job.bMapsPartial = Job.bMapsPartial || !bAllIn;
		Job.MoreInAt = Now;
	}
	if (Now - Job.MoreInAt < 1.0)
	{
		return false;
	}
	const MwhExport::FMap& Map = Job.More[Job.NextMap];
	Job.Text = FString::Printf(TEXT("making %s (%d of %d)"), *Map.Name, Job.NextMap + 1, Job.More.Num());
	if (!Map.OwnKey.IsEmpty())
	{
		Job.One = MakeShared<FExportJob::FOnePng>();
		UE::Tasks::Launch(UE_SOURCE_LOCATION, [One = Job.One, Key = Map.OwnKey]()
			{
				One->bOk = MwhSkinMaps::AsPng(Key, One->Bytes);
				One->bDone = true;
			});
		return false;
	}
	if (Map.Bake.IsValid())
	{
		// (one texture a tick, then the formula over them all)
		bool bFailed = false;
		if (!MwhExport::ReadBakeLayer(*Map.Bake, bFailed))
		{
			return false;
		}
		const TSharedRef<MwhExport::FBakeValues> Values = Map.Bake->Values;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EXPORT bake %s %d px read=%d"), *Map.Name, Values->Size, bFailed ? 0 : 1));
		Job.One = MakeShared<FExportJob::FOnePng>();
		if (bFailed)
		{
			Job.One->bDone = true;
			return false;
		}
		UE::Tasks::Launch(UE_SOURCE_LOCATION, [One = Job.One, Values]()
			{
				One->bOk = MwhExport::MakeBake(*Values, One->Bytes);
				One->bDone = true;
			});
		return false;
	}
	TArray<FColor> Read;
	int32 Width = 0, Height = 0;
	const bool bRead = MwhReadback::ReadTexture(Map.Texture.Get(), Read, Width, Height);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EXPORT map %s %dx%d read=%d mips=%d of %d"), *Map.Name, Width, Height, bRead ? 1 : 0, Map.Texture->GetNumResidentMips(),
		Map.Texture->GetNumMipsAllowed(false)));
	Job.One = MakeShared<FExportJob::FOnePng>();
	if (!bRead)
	{
		Job.One->bDone = true;
		return false;
	}
	UE::Tasks::Launch(UE_SOURCE_LOCATION, [One = Job.One, Kind = Map.Kind, Tone = Map.Tone, Pixels = MakeShared<TArray<FColor>>(MoveTemp(Read)), Width, Height]()
		{
			One->bOk = MwhExport::EncodeMap(Kind, Tone, *Pixels, Width, Height, One->Bytes);
			One->bDone = true;
		});
	return false;
}

// -------------------------------------------------------------------------------------------------------------------
// Script verbs (native runs and the test harness): mwh.import <path>... and mwh.export <kind> [<directory>]

bool AMwhSculptPlayerController::RunIOVerb(const FString& Verb, const TArray<FString>& Words)
{
	if (!IsViewReady() && (Verb == TEXT("import") || Verb == TEXT("export") || Verb == TEXT("save") || Verb == TEXT("newcharacter") || Verb == TEXT("mine") || Verb == TEXT("picture")))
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
	if (Verb == TEXT("dnaapply"))
	{
		auto On = [&Words](int32 Index, bool bDefault) { return Words.IsValidIndex(Index) ? FCString::Atoi(*Words[Index]) != 0 : bDefault; };
		DnaOptions.bAlignScale = On(1, true);
		DnaOptions.bAlignRotation = On(2, true);
		DnaOptions.bAlignTranslation = On(3, true);
		DnaOptions.bEstimateJoints = On(4, false);
		DnaOptions.bIsolateHead = On(5, false);
		ApplyDna();
		return true;
	}
	if (Verb == TEXT("dnareplace"))
	{
		auto On = [&Words](int32 Index, bool bDefault) { return Words.IsValidIndex(Index) ? FCString::Atoi(*Words[Index]) != 0 : bDefault; };
		DnaOptions.bReplace = true;
		DnaOptions.bImportWholeRig = false;
		DnaOptions.bReplaceMesh = On(1, true);
		DnaOptions.bReplaceBodyJoints = On(2, true);
		DnaOptions.bAutoRigHelperJoints = On(3, true);
		DnaOptions.bImportHelperJoints = On(4, true);
		ApplyDna();
		DnaOptions.bReplace = false;
		DnaOptions.bImportWholeRig = true;
		return true;
	}
	if (Verb == TEXT("dnawholerig"))
	{
		DnaOptions.bReplace = true;
		DnaOptions.bImportWholeRig = true;
		ApplyDna();
		DnaOptions.bReplace = false;
		return true;
	}
	if (Verb == TEXT("templateapply"))
	{
		auto On = [&Words](int32 Index, bool bDefault) { return Words.IsValidIndex(Index) ? FCString::Atoi(*Words[Index]) != 0 : bDefault; };
		TemplateOptions = FTemplateOptions();
		TemplateOptions.bReplace = On(1, false);
		TemplateOptions.bMatchByUvs = On(2, true);
		TemplateOptions.bAlignScale = On(3, true);
		TemplateOptions.bAlignRotation = On(4, true);
		TemplateOptions.bAlignTranslation = On(5, true);
		TemplateOptions.bInAPose = On(6, true);
		TemplateOptions.bEstimateJoints = On(7, false);
		TemplateOptions.bIsolateHead = On(8, false);
		ApplyTemplate();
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
		if (Kind == TEXT("dcc") || Kind == TEXT("dccmakeup")) { Options.Kind = FExportOptions::EKind::Dcc; Options.bBakeMakeup = Kind == TEXT("dccmakeup"); }
		else if (Kind == TEXT("dna")) { Options.Kind = FExportOptions::EKind::Dna; }
		else if (Kind == TEXT("geometry") || Kind == TEXT("glb")) { Options.Kind = FExportOptions::EKind::Geometry; }
		else if (Kind == TEXT("textures")) { Options.Kind = FExportOptions::EKind::Textures; }
		else { Options.Kind = FExportOptions::EKind::Character; }
		// (the tools' options as words after the directory: head, body, fullbody pick those parts alone; folder: no ZIP; archive=<name>)
		const TArray<FString> Extra(Words.GetData() + FMath::Min(3, Words.Num()), FMath::Max(0, Words.Num() - 3));
		if (Extra.Contains(TEXT("head")) || Extra.Contains(TEXT("body")) || Extra.Contains(TEXT("fullbody")))
		{
			Options.bDnaHead = Options.bGeometryHead = Extra.Contains(TEXT("head"));
			Options.bDnaBody = Options.bGeometryBody = Extra.Contains(TEXT("body"));
			Options.bGeometryMerged = Extra.Contains(TEXT("fullbody"));
		}
		Options.bCompressInZip = !Extra.Contains(TEXT("folder"));
		for (const FString& Word : Extra)
		{
			if (Word.StartsWith(TEXT("archive=")))
			{
				Options.ArchiveName = Word.Mid(8);
			}
		}
		StartExport(Options);
		return true;
	}
	if (Verb == TEXT("save"))
	{
		// (the Save button and Ctrl+S)
		SaveCharacter();
		return true;
	}
	if (Verb == TEXT("mine"))
	{
		return StartLibraryStep(Words);
	}
	if (Verb == TEXT("newcharacter"))
	{
		NewCharacter();
		return true;
	}
	if (Verb == TEXT("picture"))
	{
		TakePicture();
		return true;
	}
	if (Verb == TEXT("compare"))
	{
		if (Words.IsValidIndex(1) && Words[1] == TEXT("stop"))
		{
			StopComparing();
		}
		else
		{
			Compare();
		}
		return true;
	}
	if (Verb == TEXT("viewdump"))
	{
		// (what the character's file keeps of the view)
		const FMwhViewSettings View = CaptureView();
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_VIEW env=%s background=%s material=%s camera=%s quality=%s overlay=%d bones=%d,%d light=%.2f"), *View.Environment,
			*View.Background.ToString().Replace(TEXT(" "), TEXT("")), *View.PreviewMaterial, *View.Camera, *View.Quality, View.bOverlay ? 1 : 0, View.bFaceBones ? 1 : 0,
			View.bBodyBones ? 1 : 0, GetLightRotation()));
		return true;
	}
	if (Verb == TEXT("name"))
	{
		// (the name's box, with underscores for spaces; without a word it only reports)
		if (Words.IsValidIndex(1))
		{
			SetCharacterName(Words[1].Replace(TEXT("_"), TEXT(" ")));
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_NAME %s unsaved=%d own=%d ask=%d"), *CharacterName.Replace(TEXT(" "), TEXT("_")), IsUnsaved() ? 1 : 0, IsOwnName() ? 1 : 0,
			bShownAsk ? 1 : 0));
		return true;
	}
	if (Verb == TEXT("share"))
	{
		if (Words.IsValidIndex(1) && Words[1] == TEXT("open"))
		{
			// (the last link made, pasted into the address bar; "new": by a visitor who has not had its preset on yet)
			if (Words.IsValidIndex(2) && Words[2] == TEXT("new"))
			{
				ShareBases.Reset();
			}
			FString Address, Code;
			ShareLink.Split(TEXT("#c="), &Address, &Code);
			OpenShareLink(Code);
			return true;
		}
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
		OutBase.Wardrobe.Outfits.Reset();
		// (not before the body is there: both ends have it, and a link made without it would open nowhere)
		return bStartDocumentTaken && !StartFaceState.IsEmpty() && !StartBodyState.IsEmpty();
	}
	const TObjectPtr<UMwhFacePreset>* Loaded = LoadedPresets.Find(Index);
	const FShareBase* States = FindShareBase(Index);
	if (!Loaded || !*Loaded || !States || !PresetLibrary || !PresetLibrary->Names.IsValidIndex(Index))
	{
		return false;
	}
	const UMwhFacePreset& Preset = **Loaded;
	OutBase.Name = PresetLibrary->Names[Index];
	// (the states as this build writes them once the preset is on: the preset's stored bytes may be of an older layout)
	OutBase.FaceState = States->FaceState;
	OutBase.BodyState = States->BodyState;
	OutBase.Look = Preset.Look;
	OutBase.Wardrobe = Preset.Wardrobe;
	OutBase.Wardrobe.bValid = true;
	OutBase.bHasLightRotation = Preset.bHasLightRotation;
	OutBase.LightRotation = Preset.LightRotation;
	return true;
}

const AMwhSculptPlayerController::FShareBase* AMwhSculptPlayerController::FindShareBase(int32 Preset) const
{
	return ShareBases.FindByPredicate([Preset](const FShareBase& Base) { return Base.Preset == Preset; });
}

void AMwhSculptPlayerController::TakeStartDocument()
{
	const AMwhLiveFace* Face = GetFace();
	if (Face && !bStartDocumentTaken)
	{
		bStartDocumentTaken = true;
		StartDocument.Name = CharacterName;
		StartDocument.Look = Face->GetLook();
		StartDocument.Wardrobe = Face->GetWardrobe();
		StartDocument.Wardrobe.bValid = true;
		StartDocument.bHasLightRotation = true;
		StartDocument.LightRotation = GetLightRotation();
	}
}

void AMwhSculptPlayerController::TakeStartStates()
{
	AMwhLiveFace* Face = GetFace();
	if (!Face)
	{
		return;
	}
	const FMwhStepCost Cost(TEXT("start_states"));
	// what the first view shows, before anything is applied
	const bool bStartShown = AppliedPreset == INDEX_NONE && !IsHolding();
	if (bStartShown)
	{
		TakeStartDocument();
	}
	// (the models' states are read only while no task may be replacing them)
	if (StartFaceState.IsEmpty() && bStartShown && !Face->HasWorkInFlight())
	{
		StartFaceState = Face->SerializeFace();
	}
	// the body the app starts with, as the live face read it when it came in: on a slow connection that is after the first view, when another
	// character may be on screen already. The face's state holds the normals of the body it sits on: a face read before that body gets them now
	// (one that could not be read before another character came is the one read then)
	TArray<uint8> FaceOnBody;
	if (StartBodyState.IsEmpty() && (!StartFaceState.IsEmpty() || !bStartShown) && Face->TakeStartBodyStates(FaceOnBody, StartBodyState))
	{
		if (StartFaceState.IsEmpty())
		{
			StartFaceState = MoveTemp(FaceOnBody);
		}
		else
		{
			MwhStateCheck::TakeBodyNormals(StartFaceState, FaceOnBody);
		}
	}
}

void AMwhSculptPlayerController::TakeShareBase(int32 Preset)
{
	AMwhLiveFace* Face = GetFace();
	const TObjectPtr<UMwhFacePreset>* Loaded = LoadedPresets.Find(Preset);
	if (!Face || AppliedPreset != Preset || !Loaded || !*Loaded || Face->HasWorkInFlight() || Face->IsBodyEditing())
	{
		return;
	}
	const FMwhStepCost Cost(TEXT("share_base"));
	const int32 Known = ShareBases.IndexOfByPredicate([Preset](const FShareBase& Other) { return Other.Preset == Preset; });
	if (Known != INDEX_NONE)
	{
		// (a preset's states are the same every time it is put on: only its place among the newest changes)
		FShareBase Base = MoveTemp(ShareBases[Known]);
		ShareBases.RemoveAt(Known);
		AddShareBase(MoveTemp(Base));
		return;
	}
	// (a preset without a body of its own keeps the body the character had: the start character's is the one both ends know)
	TakeStartStates();
	// (beside a piece of the preset that did not load, edits are taken under its hold, RefuseEditWhileHolding: a face or a body changed there is not the
	// preset's own. What is worn, the light and the name are in neither state)
	int32 State = CharacterState;
	for (int32 Index = UndoStack.Num() - 1; Index >= 0 && !LibraryStates.Contains(State); --Index)
	{
		const FHistoryEntry& Edit = UndoStack[Index];
		// (another eyelash style is in the face's state, and its step is one of what is worn: ChangeLook)
		if ((!Edit.bWardrobe && !Edit.bEnvironment && !Edit.bCamera && !Edit.bName)
			|| Edit.Look.HeadModelSettings.Eyelashes.Type != Face->GetLook().HeadModelSettings.Eyelashes.Type)
		{
			return;
		}
		State = Edit.State;
	}
	const TArray<uint8>& OwnBody = (*Loaded)->BodyState;
	const bool bOwnBody = !OwnBody.IsEmpty();
	const uint8 OwnType = bOwnBody ? OwnBody.Last() : 0;
	// (read on the models' task, between this preset and whatever is asked for next: 3.5 MB of states took a frame here as the preset came on)
	const TSharedRef<FShareBase> Read = MakeShared<FShareBase>();
	Read->Preset = Preset;
	PendingShareBase = Preset;
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	Face->RunModelJob([Read, bOwnBody](FMwhFaceModel& FaceModel, FMwhBodyModel* PresetBody, FMwhFaceRig&)
		{
			Read->FaceState = FaceModel.SerializeCommitted();
			if (bOwnBody && PresetBody)
			{
				Read->BodyState = PresetBody->SerializeCommitted();
			}
		},
		[Weak, Read, bOwnBody, OwnType]()
		{
			AMwhSculptPlayerController* Self = Weak.Get();
			if (!Self)
			{
				return;
			}
			Self->PendingShareBase = INDEX_NONE;
			if (!bOwnBody)
			{
				Read->BodyState = Self->StartBodyState;
			}
			// (a preset on a fixed body whose file did not load stands on the body before it: not what others get. A body state ends with its type)
			if (Read->FaceState.IsEmpty() || Read->BodyState.IsEmpty() || (bOwnBody && int32(OwnType) < MwhBodyTypes::NumFixed && Read->BodyState.Last() != OwnType))
			{
				return;
			}
			Self->AddShareBase(MoveTemp(*Read));
		});
}

void AMwhSculptPlayerController::AddShareBase(FShareBase&& Base)
{
	// (3.5 MB each: a link of a character that came from an older preset, by Undo, is made against the closest one kept and is longer)
	constexpr int32 MostBases = 8;
	if (ShareBases.Num() >= MostBases)
	{
		ShareBases.RemoveAt(0);
	}
	ShareBases.Add(MoveTemp(Base));
}

void AMwhSculptPlayerController::TickShareLink()
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || !IsFirstViewDone() || Face->GetStatus() != AMwhLiveFace::EStatus::Ready)
	{
		return;
	}
	// the bases: the start character's here (before one shown early goes into the models), a preset's as its hold ends (EndHold)
	TakeStartStates();
	const bool bBodyFailed = Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Failed;
	if (!OpeningShareCode.IsEmpty() && bBodyFailed)
	{
		// (no character can be put together without it: said now, not waited for)
		OpeningShareCode.Reset();
		MwhPage::Line(TEXT("UE_RUN MWH_SHARE open ok=0 why=no_body"));
		ShowToast(TEXT("This character link cannot be opened: the body could not be loaded. Reload the page and try again."), 8.0);
	}
	else if (!OpeningShareCode.IsEmpty() && OpeningSharePreset != INDEX_NONE && AppliedPreset == OpeningSharePreset && !IsHolding() && !FindShareBase(OpeningSharePreset)
		&& PendingShareBase != OpeningSharePreset)
	{
		// (its preset was put on and is not whole, so there is nothing to open the link against: the fixed body it stands on did not load, TakeShareBase.
		//  Kept, the link would wait without a word and come out over a later pick of that preset)
		OpeningShareCode.Reset();
		MwhPage::Line(TEXT("UE_RUN MWH_SHARE open ok=0 why=preset_not_whole"));
		ShowToast(TEXT("This character link cannot be opened: its preset did not load completely. Reload the page and try again."), 8.0);
	}
	// a link being opened: its preset is on, so its edits go on top (as the file they stand for)
	FMwhCharacterDocument Base;
	if (!OpeningShareCode.IsEmpty() && ShareBase(OpeningSharePreset, Base))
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
			const int32 Serial = OpeningShareSerial;
			bOpeningShareRewrite = true;
			Face->RunModelJob([Opened, bRewritten](FMwhFaceModel& FaceModel, FMwhBodyModel*, FMwhFaceRig&) { *bRewritten = FaceModel.RewriteState(Opened->FaceState); },
				[Weak, Opened, bRewritten, Serial]()
				{
					AMwhSculptPlayerController* Self = Weak.Get();
					if (Self && Self->OpeningShareSerial == Serial)
					{
						Self->bOpeningShareRewrite = false;
						Self->FinishOpeningShareLink(*Opened, *bRewritten);
					}
				});
		}
	}
	if (!PendingShareImport.IsEmpty() && !IsHolding() && !IsImporting() && !IsExporting())
	{
		TArray<FMwhFile> Files = MoveTemp(PendingShareImport);
		PendingShareImport.Reset();
		ImportFiles(MoveTemp(Files));
		if (ImportJob.IsValid())
		{
			ImportJob->LinkStep = OpeningShareStep;
		}
	}
	// Make Link: two frames on, so the panel has shown that the link is being made; and once the last change is in the models (an edit, a rig or a
	// fit on its way: some seconds at most). Before that they hold the shape from before it, and their task may be replacing it as it is read
	if (bShareMaking && GFrameCounter > ShareAskedFrame + 1)
	{
		const bool bWaits = Face->HasWorkInFlight() || Face->IsDragging() || Face->IsBlending() || Face->IsBodyEditing() || PendingFaceBlend.IsSet() || IsHolding()
			|| IsImporting() || !bStartDocumentTaken || StartFaceState.IsEmpty() || StartBodyState.IsEmpty();
		if (bBodyFailed || (bWaits && FPlatformTime::Seconds() - ShareAskedAt > 60.0))
		{
			bShareMaking = false;
			ShareError = bBodyFailed ? TEXT("the body could not be loaded. Reload the page and try again") : TEXT("the character is still being put together; try again in a moment");
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHARE made ok=0 why=%s"), bBodyFailed ? TEXT("no_body") : TEXT("not_ready")));
		}
		else if (!bWaits)
		{
			bShareMaking = false;
			BuildShareLink();
		}
	}
}

void AMwhSculptPlayerController::LeaveShareLink()
{
	if (OpeningShareCode.IsEmpty() && !bOpeningShareRewrite && PendingShareImport.IsEmpty())
	{
		return;
	}
	OpeningShareCode.Reset();
	OpeningSharePreset = INDEX_NONE;
	bOpeningShareRewrite = false;
	++OpeningShareSerial;
	PendingShareImport.Reset();
	MwhPage::Line(TEXT("UE_RUN MWH_SHARE open left (another character was chosen)"));
	ShowToast(TEXT("The character link was left: you chose another character before it was open. Open the link again to see it."), 6.0);
}

void AMwhSculptPlayerController::FinishOpeningShareLink(FMwhCharacterDocument& Opened, bool bFaceRewritten)
{
	FString Why = bFaceRewritten ? FString() : FString(TEXT("the link's face cannot be read (the link is cut short or changed)"));
	TArray<uint8> Bytes;
	Opened.View = FMwhViewSettings();   // (a link holds no view: the one on screen stays)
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
	ShareAskedAt = FPlatformTime::Seconds();
	if (AMwhLiveFace* Face = GetFace())
	{
		Face->LoadBody();   // (only if nothing asked for it yet: a link holds the body too)
	}
}

int32 AMwhSculptPlayerController::ClosestShareBase(const FMwhCharacterDocument& Shown) const
{
	// (counted as a link writes a state: the 32-bit words that differ, and what one is longer than the other)
	auto Differing = [](const TArray<uint8>& A, const TArray<uint8>& B)
	{
		const uint32* WordsA = reinterpret_cast<const uint32*>(A.GetData());
		const uint32* WordsB = reinterpret_cast<const uint32*>(B.GetData());
		const int32 Shared = FMath::Min(A.Num(), B.Num()) / 4;
		int32 Count = FMath::Abs(A.Num() - B.Num()) / 4;
		for (int32 Word = 0; Word < Shared; ++Word)
		{
			Count += WordsA[Word] != WordsB[Word] ? 1 : 0;
		}
		return Count;
	};
	int32 Closest = INDEX_NONE;
	int32 Fewest = Differing(Shown.FaceState, StartFaceState) + Differing(Shown.BodyState, StartBodyState);
	for (const FShareBase& Base : ShareBases)
	{
		const int32 Count = Differing(Shown.FaceState, Base.FaceState) + Differing(Shown.BodyState, Base.BodyState);
		if (Count < Fewest)
		{
			Fewest = Count;
			Closest = Base.Preset;
		}
	}
	return Closest;
}

void AMwhSculptPlayerController::BuildShareLink()
{
	const double Start = FPlatformTime::Seconds();
	FMwhCharacterDocument Current, Base;
	const bool bCaptured = CaptureDocument(Current);
	// (against the last preset applied: what the visitor started from, so the link holds their edits alone. A character that came from a link or a file has
	//  none, and an older preset's own states are not kept: against the preset it is closest to among those that are, or the start character)
	const int32 Index = PresetLibrary && PresetLibrary->Presets.IsValidIndex(AppliedPreset) && FindShareBase(AppliedPreset) ? AppliedPreset
		: bCaptured ? ClosestShareBase(Current) : INDEX_NONE;
	ShareLink.Reset();
	ShareError.Reset();
	if (!bCaptured || !ShareBase(Index, Base))
	{
		ShareError = TEXT("the character is still being put together; try again in a moment");
		MwhPage::Line(TEXT("UE_RUN MWH_SHARE made ok=0 why=not_ready"));
		return;
	}
	FString Code;
	if (!MwhShareLink::Encode(Current, Index == INDEX_NONE ? FString() : Base.Name, Base, Code, ShareError))
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHARE made ok=0 why=%s"), *ShareError));
		return;
	}
	const FString Address = MwhPage::PageAddress();
	ShareLink = (Address.IsEmpty() ? FString(TEXT("index.html")) : Address) + TEXT("#c=") + Code;
	ShareLinkEdits = CharacterEdits;
	if (Current.HeadRig.IsValid() || Current.BodyRig.IsValid())
	{
		ShowToast(TEXT("The link carries the shape, not the rig it was imported with. A .mwh file keeps both."), 5.0);
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SHARE made preset=%s chars=%d code=%d long=%d ms=%.0f link=%s"), Index == INDEX_NONE ? TEXT("-") : *Base.Name.Replace(TEXT(" "), TEXT("_")),
		ShareLink.Len(), Code.Len(), IsShareLinkLong() ? 1 : 0, (FPlatformTime::Seconds() - Start) * 1000.0, IsShareLinkLong() ? TEXT("-") : *ShareLink));
}

void AMwhSculptPlayerController::CopyShareLink()
{
	if (IsShareLinkCurrent() && !IsShareLinkLong())
	{
		// (the browser answers a moment later: TickIO says how it went)
		MwhPage::CopyText(ShareLink);
		bShareCopying = true;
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
	// its preset first (as a visitor's pick: the hold keeps the frame until it is complete), then its edits (TickShareLink); its edits alone when the
	// preset was on before and its states are known
	OpeningShareCode = Code;
	OpeningSharePreset = Index;
	bOpeningShareRewrite = false;
	++OpeningShareSerial;
	OpeningShareStep = 0;
	PendingShareImport.Reset();
	if (AMwhLiveFace* Face = GetFace())
	{
		Face->LoadBody();   // (only if nothing asked for it yet)
	}
	if (Index != INDEX_NONE && !FindShareBase(Index))
	{
		const int32 TopBefore = UndoStack.IsEmpty() ? 0 : UndoStack.Last().Id;
		ApplyPreset(Index);
		OpeningShareStep = !UndoStack.IsEmpty() && UndoStack.Last().Id != TopBefore ? UndoStack.Last().Id : 0;
	}
}
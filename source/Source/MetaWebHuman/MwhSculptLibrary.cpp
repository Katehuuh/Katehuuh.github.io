// My Characters and My Presets (MwhCharacterLibrary.h, Docs/IMPORT_EXPORT.md): what the panel does with the characters a visitor saved. The Creator has
// assets for them: its Content Browser opens, renames, duplicates and deletes them, and New Preset in its Blend tool makes one of the character as it is.
#include "MwhSculptPlayerController.h"

#include "Async/Async.h"
#include "Camera/CameraActor.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "MwhBodyModel.h"
#include "MwhExport.h"
#include "MwhFaceModel.h"
#include "MwhFaceRig.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "Tasks/Task.h"

namespace MwhMine
{
	/** The pictures' side (a tile is 112 units, 224 pixels at 4K) */
	constexpr int32 PictureSize = 256;
	/** What a portrait shows round the eyes (cm), and the least it may have in pixels to be one */
	constexpr double PortraitCm = 36.0;
	constexpr double LeastPortrait = 64.0;
	/** What the view must show round the eyes for one, in parts of its side: up to the forehead (6 cm), down past the chin (11 cm), the ears (9 cm) */
	constexpr double PortraitAbove = 0.17;
	constexpr double PortraitBelow = 0.3;
	constexpr double PortraitBeside = 0.25;
	/** How much of the crown and of the soles may lie outside the view (cm): the Creator's Body framing cuts that much off a slim body */
	constexpr double BodyCutCm = 5.0;
	/** How often a tile's picture is tried */
	constexpr int32 PictureTries = 3;
	/** How long New Preset waits for the character to be whole (s) */
	constexpr double PresetPatience = 30.0;

	const TCHAR* const FileTail = TEXT(".mwh");
	const TCHAR* const FaceTail = TEXT(".face.png");
	const TCHAR* const BodyTail = TEXT(".body.png");
	const TCHAR* const LineTail = TEXT(".json");
}

// -------------------------------------------------------------------------------------------------------------------
// A preset by its number: one of the shipped library's, or a saved character

FString AMwhSculptPlayerController::GetPresetName(int32 Index) const
{
	if (const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.FindIndex(Index))
	{
		return Mine->Name;
	}
	return PresetLibrary && PresetLibrary->Names.IsValidIndex(Index) ? PresetLibrary->Names[Index] : FString();
}

bool AMwhSculptPlayerController::IsPreset(int32 Index) const
{
	return (PresetLibrary && PresetLibrary->Presets.IsValidIndex(Index)) || MyCharacters.FindIndex(Index).IsValid();
}

UTexture2D* AMwhSculptPlayerController::GetMyPicture(int32 Id, bool bBody) const
{
	const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.Find(Id);
	if (!Mine.IsValid())
	{
		return nullptr;
	}
	return FMwhCharacterLibrary::TextureOf((bBody && Mine->Body.IsValid()) || !Mine->Face.IsValid() ? Mine->Body : Mine->Face);
}

void AMwhSculptPlayerController::WithMyFile(int32 Id, TFunction<void(const TSharedPtr<const TArray<uint8>>&)> Then)
{
	const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.Find(Id);
	if (!Mine.IsValid() || Mine->File.IsValid())
	{
		Then(Mine.IsValid() ? Mine->File : nullptr);
		return;
	}
	const bool bAsked = MyFilesWanted.Contains(Id);
	MyFilesWanted.FindOrAdd(Id).Add(MoveTemp(Then));
	if (!bAsked)
	{
		MwhPage::AskLibraryEntry(Mine->FileKey + MwhMine::FileTail);
	}
}

void AMwhSculptPlayerController::TickMyFiles()
{
	TArray<int32> Ids;
	MyFilesWanted.GetKeys(Ids);
	for (const int32 Id : Ids)
	{
		const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.Find(Id);
		TArray<uint8> Bytes;
		const MwhPage::EEntryState State = !Mine.IsValid() ? MwhPage::EEntryState::Missing : Mine->File.IsValid() ? MwhPage::EEntryState::Ready
			: MwhPage::PollLibraryEntry(Mine->FileKey + MwhMine::FileTail, Bytes);
		if (State == MwhPage::EEntryState::Reading)
		{
			continue;
		}
		if (Mine.IsValid() && !Bytes.IsEmpty())
		{
			Mine->File = MakeShared<const TArray<uint8>>(MoveTemp(Bytes));
		}
		if (State == MwhPage::EEntryState::Missing)
		{
			ShowToast(FString::Printf(TEXT("%s could not be read: its data is no longer on this browser."), Mine.IsValid() ? *Mine->Name : TEXT("The character")), 5.0);
		}
		// (taken out first: what waits for the file may ask for another)
		const TArray<TFunction<void(const TSharedPtr<const TArray<uint8>>&)>> Waiting = MyFilesWanted.FindAndRemoveChecked(Id);
		const TSharedPtr<const TArray<uint8>> File = Mine.IsValid() ? Mine->File : nullptr;
		for (const TFunction<void(const TSharedPtr<const TArray<uint8>>&)>& Then : Waiting)
		{
			Then(File);
		}
	}
}

void AMwhSculptPlayerController::WithMyPreset(int32 Index, TFunction<void(UMwhFacePreset*)> Then)
{
	if (const TObjectPtr<UMwhFacePreset>* Loaded = LoadedPresets.Find(Index))
	{
		Then(*Loaded);
		return;
	}
	const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.FindIndex(Index);
	if (!Mine.IsValid())
	{
		return;
	}
	const bool bAsked = MyPresetsWanted.Contains(Index);
	MyPresetsWanted.FindOrAdd(Index).Add(MoveTemp(Then));
	if (bAsked)
	{
		return;
	}
	WithMyFile(Mine->Id, [this, Index](const TSharedPtr<const TArray<uint8>>& File)
		{
			TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
			UE::Tasks::Launch(UE_SOURCE_LOCATION, [Weak, Index, File]()
				{
					const TSharedRef<FMwhCharacterDocument> Document = MakeShared<FMwhCharacterDocument>();
					FString Error;
					const bool bOk = File.IsValid() && MwhCharacterFile::Unpack(*File, *Document, Error);
					AsyncTask(ENamedThreads::GameThread, [Weak, Index, Document, bOk]()
						{
							if (AMwhSculptPlayerController* Self = Weak.Get())
							{
								Self->TakeMyPreset(Index, *Document, bOk);
							}
						});
				});
		});
}

void AMwhSculptPlayerController::TakeMyPreset(int32 Index, FMwhCharacterDocument& Document, bool bOk)
{
	TArray<TFunction<void(UMwhFacePreset*)>> Waiting;
	MyPresetsWanted.RemoveAndCopyValue(Index, Waiting);
	const FString Name = GetPresetName(Index);
	if (!bOk)
	{
		// (what waits for it goes on without it, as with a preset whose download failed: WithPreset)
		if (BlendSlots.Contains(Index))
		{
			FailedBlendPresets.Add(Index);
		}
		WantedBodyPreset = WantedBodyPreset == Index ? INDEX_NONE : WantedBodyPreset;
		if (PresetBlend.IsSet() && PresetBlend->Index == Index)
		{
			PresetBlend.Reset();
		}
		ShowToast(FString::Printf(TEXT("%s could not be read."), Name.IsEmpty() ? TEXT("The preset") : *Name), 5.0);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_MINE preset_failed index=%d"), Index));
		return;
	}
	UMwhFacePreset* Preset = NewObject<UMwhFacePreset>(this);
	Preset->DisplayName = Name;
	Preset->FaceState = MoveTemp(Document.FaceState);
	Preset->BodyState = MoveTemp(Document.BodyState);
	Preset->Look = Document.Look;
	Preset->Wardrobe = Document.Wardrobe;
	Preset->bHasLightRotation = Document.bHasLightRotation;
	Preset->LightRotation = Document.LightRotation;
	LoadedPresets.Add(Index, Preset);
	FailedBlendPresets.Remove(Index);
	DropSparePresets(Index);
	for (const TFunction<void(UMwhFacePreset*)>& Then : Waiting)
	{
		Then(Preset);
	}
}

// -------------------------------------------------------------------------------------------------------------------
// Opened, or put on as a preset

void AMwhSculptPlayerController::OpenMyCharacter(int32 Id)
{
	PutOnMine(Id, /*bAsPreset*/ false);
}

void AMwhSculptPlayerController::PutOnMine(int32 Id, bool bAsPreset)
{
	// (a preset is picked over whatever is being put together, as a shipped one: ApplyPreset asks what it has to)
	if (!bAsPreset && RefuseImport())
	{
		return;
	}
	const int32 Ask = ++PutOnAsked;
	WithMyFile(Id, [this, Id, Ask, bAsPreset](const TSharedPtr<const TArray<uint8>>& File)
		{
			if (Ask != PutOnAsked)
			{
				return;   // (clicked twice, or another one after it, while its file was read)
			}
			const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.Find(Id);
			const AMwhLiveFace* Face = GetFace();
			// (a file that had to be read first: something else may have begun meanwhile)
			if (!File.IsValid() || !Mine.IsValid() || !Face || (!bAsPreset && RefuseImport()))
			{
				return;
			}
			TArray<FMwhFile> Files;
			FMwhFile& One = Files.AddDefaulted_GetRef();
			One.Name = Mine->Name + MwhMine::FileTail;
			One.Data = *File;
			FMwhImportPlan Plan = MwhImport::Plan(MoveTemp(Files));
			if (!Plan.IsOk())
			{
				ShowToast(FString::Printf(TEXT("%s could not be opened: %s"), *Mine->Name, *Plan.Error), 5.0);
				return;
			}
			// (it may have been renamed since its file was written)
			Plan.Name = Mine->Name;
			Plan.Document.Name = Mine->Name;
			if (bAsPreset)
			{
				// (a preset brings its preview material; the light, the lighting and the camera stay as they are, as with the Creator's InitializeFromPreset)
				FMwhViewSettings View = CaptureView();
				if (Plan.Document.View.bValid)
				{
					View.PreviewMaterial = Plan.Document.View.PreviewMaterial;
				}
				Plan.Document.View = View;
				Plan.Document.bHasLightRotation = false;
				Plan.Document.Wardrobe.bAlwaysUseHairCards = Face->GetWardrobe().bAlwaysUseHairCards;
				ApplyPreset(Mine->Index, &Plan);
				return;
			}
			KeepDnaFiles(Plan, /*bPicked*/ false);
			ImportingMine = Id;
			StartImport(MoveTemp(Plan), EImportFrom::Mine);
		});
}

void AMwhSculptPlayerController::DropWaitingPick()
{
	++PutOnAsked;
	if (IsViewReady())
	{
		QueuedPreset = INDEX_NONE;   // (before that, the start's own preset goes on under a pick that waits for the view)
	}
}

void AMwhSculptPlayerController::TakeImportedName(const FString& Name, EImportFrom From)
{
	const TSharedPtr<FMwhSavedCharacter> Mine = From == EImportFrom::Mine || From == EImportFrom::MyPreset ? MyCharacters.Find(ImportingMine)
		: From == EImportFrom::Kept ? MyCharacters.FindKey(KeptMine) : TSharedPtr<FMwhSavedCharacter>();
	AppliedPreset = From == EImportFrom::MyPreset && Mine.IsValid() ? Mine->Index : INDEX_NONE;
	if (From == EImportFrom::MyPreset && IsOwnName())
	{
		return;   // (as with a shipped preset: the character stays the one it was, by its name and in My Characters)
	}
	CharacterName = Name;
	bNameOfMyPreset = From == EImportFrom::MyPreset;
	MineId = From != EImportFrom::MyPreset && Mine.IsValid() ? Mine->Id : 0;
}

// -------------------------------------------------------------------------------------------------------------------
// Saved, and New Preset

void AMwhSculptPlayerController::KeepSaved(const TArray<uint8>& File, int32 State)
{
	const TSharedPtr<const TArray<uint8>> Bytes = MakeShared<const TArray<uint8>>(File);
	TSharedPtr<FMwhSavedCharacter> Mine = MineId != 0 ? MyCharacters.Find(MineId) : nullptr;
	FString FileBefore;
	const bool bAgain = Mine.IsValid() && Mine->bListed;
	if (bAgain)
	{
		const int32 IndexBefore = Mine->Index;
		FileBefore = MyCharacters.IsFileShared(*Mine) ? FString() : Mine->FileKey;
		MyCharacters.SetFile(*Mine, Bytes);
		Mine->Name = MyCharacters.UniqueName(CharacterName, Mine->Id);
		for (int32& Slot : BlendSlots)
		{
			if (Slot == IndexBefore)
			{
				Slot = Mine->Index;
				WithPreset(Slot, [](UMwhFacePreset*) {});
			}
		}
	}
	else
	{
		DropDeletedCharacters();
		Mine = MyCharacters.Add(CharacterName, Bytes);
		MineId = Mine->Id;
		KeptState = INDEX_NONE;   // (the copy the autosave keeps is written once more: it says which saved character it is)
	}
	MineState = State;
	StoreMyFile(*Mine, FileBefore);
	WantPicture(Mine->Id);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_MINE saved id=%d again=%d name=%s bytes=%d"), Mine->Id, bAgain ? 1 : 0, *Mine->Name.Replace(TEXT(" "), TEXT("_")), File.Num()));
}

FString AMwhSculptPlayerController::SuggestPresetName() const
{
	return MyCharacters.UniqueName(CharacterName, 0, CharacterName);
}

void AMwhSculptPlayerController::NewPreset(const FString& Name)
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || !IsViewReady())
	{
		ShowToast(TEXT("The Creator is still starting up. Try again in a moment."), 3.0);
		return;
	}
	if (IsMakingPreset() || RefuseEditWhileHolding())
	{
		return;
	}
	const FString Wanted = Name.TrimStartAndEnd().Left(MaxNameLength);
	PresetToMake = Wanted.IsEmpty() ? SuggestPresetName() : Wanted;
	PresetAskedAt = FPlatformTime::Seconds();
	TickNewPreset();
}

void AMwhSculptPlayerController::TickNewPreset()
{
	if (!PresetToMake.IsSet() || bPresetUnderWay)
	{
		return;
	}
	if (PresetMade.IsValid())
	{
		if (!IsHolding())
		{
			FinishNewPreset();
		}
		return;
	}
	AMwhLiveFace* Face = GetFace();
	if (!Face || !IsCharacterSettled() || IsHistoryBusy() || IsPointerDown() || IsImporting() || IsExporting())
	{
		if (FPlatformTime::Seconds() - PresetAskedAt > MwhMine::PresetPatience)
		{
			PresetToMake.Reset();
			ShowToast(TEXT("The preset was not saved: the character is still being put together. Try again in a moment."), 5.0);
		}
		return;
	}
	// (as the autosave takes the character: the shapes on the models' task, the file on another)
	const TSharedRef<FMwhCharacterDocument> Document = MakeShared<FMwhCharacterDocument>();
	Document->Look = Face->GetLook();
	Document->Wardrobe = Face->GetWardrobe();
	Document->Wardrobe.bValid = true;
	// (the rig it was imported with too, as a saved character has it)
	Document->HeadRig = Face->GetImportedHeadRig();
	Document->BodyRig = Face->GetImportedBodyRig();
	DescribeDocument(*Document);
	Document->Name = PresetToMake.GetValue();
	const bool bBody = Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Ready;
	const int32 State = CharacterState;
	bPresetUnderWay = true;
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	Face->RunModelJob([Document, bBody](FMwhFaceModel& FaceModel, FMwhBodyModel* BodyModel, FMwhFaceRig&)
		{
			Document->FaceState = FaceModel.SerializeCommitted();
			if (bBody && BodyModel)
			{
				Document->BodyState = BodyModel->SerializeCommitted();
			}
		},
		[Weak, Document, State]()
		{
			AMwhSculptPlayerController* Self = Weak.Get();
			if (!Self)
			{
				return;
			}
			if (State != Self->CharacterState)
			{
				Self->bPresetUnderWay = false;   // (an edit came meanwhile: the look and the shapes may be of two moments; the next tick takes it again)
				return;
			}
			UE::Tasks::Launch(UE_SOURCE_LOCATION, [Weak, Document, State]()
				{
					const TSharedRef<TArray<uint8>> Bytes = MakeShared<TArray<uint8>>();
					FString Error;
					const bool bOk = MwhCharacterFile::Pack(*Document, *Bytes, Error);
					AsyncTask(ENamedThreads::GameThread, [Weak, Bytes, Error, State, bOk]()
						{
							AMwhSculptPlayerController* Controller = Weak.Get();
							if (!Controller)
							{
								return;
							}
							Controller->bPresetUnderWay = false;
							if (!bOk)
							{
								Controller->PresetToMake.Reset();
								Controller->ShowToast(FString::Printf(TEXT("The preset could not be saved: %s."), *Error), 5.0);
								return;
							}
							Controller->PresetMade = Bytes;
							Controller->PresetMadeState = State;
							Controller->TickNewPreset();
						});
				});
		});
}

void AMwhSculptPlayerController::FinishNewPreset()
{
	DropDeletedCharacters();
	const TSharedRef<FMwhSavedCharacter> Mine = MyCharacters.Add(PresetToMake.GetValue(), PresetMade);
	Mine->bPreset = true;
	PresetToMake.Reset();
	PresetMade.Reset();
	// (the step's other side: it is not there)
	FMwhLibraryStep Back;
	Back.Id = Mine->Id;
	Back.Name = Mine->Name;
	Back.bListed = false;
	Back.bPreset = true;
	PushLibraryStep(FString::Printf(TEXT("New Preset %s"), *Mine->Name), Back);
	StoreMyFile(*Mine, FString());
	if (CharacterState == PresetMadeState)
	{
		WantPicture(Mine->Id);
	}
	ShowToast(FString::Printf(TEXT("%s is in My Presets"), *Mine->Name), 3.0);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_MINE new_preset id=%d index=%d name=%s bytes=%d"), Mine->Id, Mine->Index, *Mine->Name.Replace(TEXT(" "), TEXT("_")), Mine->File->Num()));
}

// -------------------------------------------------------------------------------------------------------------------
// Renamed, copied, deleted: each a step of the history

void AMwhSculptPlayerController::PushLibraryStep(const FString& Label, const FMwhLibraryStep& Back, bool bCharacterName)
{
	FHistoryEntry Entry = CaptureHistory(Label, /*bGeometry*/ false, /*bWholeCharacter*/ false);
	Entry.Library = Back;
	Entry.bName = bCharacterName;
	PushHistory(MoveTemp(Entry));
}

FMwhLibraryStep AMwhSculptPlayerController::TakeLibraryStep(const FMwhLibraryStep& Step)
{
	const FMwhLibraryStep Back = MyCharacters.Take(Step);
	if (Step.Id != 0)
	{
		StoreMyLine(Step.Id);
	}
	return Back;
}

void AMwhSculptPlayerController::ChangeMine(const FString& Label, const FMwhLibraryStep& To)
{
	const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.Find(To.Id);
	if (!Mine.IsValid() || RefuseEditWhileHolding())
	{
		return;
	}
	// (it is the character on screen: both are renamed, in one step, or the next Save would give the entry the old name again)
	const bool bCharacterName = To.Id == MineId && !To.Name.Equals(Mine->Name, ESearchCase::CaseSensitive);
	FMwhLibraryStep Back;
	Back.Id = Mine->Id;
	Back.Name = Mine->Name;
	Back.bListed = Mine->bListed;
	Back.bPreset = Mine->bPreset;
	PushLibraryStep(Label, Back, bCharacterName);
	TakeLibraryStep(To);
	if (bCharacterName)
	{
		CharacterName = Mine->Name;
		bNameOfMyPreset = false;
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_MINE changed id=%d name=%s listed=%d preset=%d"), Mine->Id, *Mine->Name.Replace(TEXT(" "), TEXT("_")), Mine->bListed ? 1 : 0,
		Mine->bPreset ? 1 : 0));
}

void AMwhSculptPlayerController::RenameMyCharacter(int32 Id, const FString& Name)
{
	const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.Find(Id);
	const FString Wanted = Name.TrimStartAndEnd().Left(MaxNameLength);
	if (!Mine.IsValid() || Wanted.IsEmpty() || Wanted.Equals(Mine->Name, ESearchCase::CaseSensitive))
	{
		return;
	}
	FMwhLibraryStep To;
	To.Id = Id;
	To.Name = MyCharacters.UniqueName(Wanted, Id);
	To.bPreset = Mine->bPreset;
	ChangeMine(FString::Printf(TEXT("Rename %s"), *Mine->Name), To);
}

void AMwhSculptPlayerController::SetMyPreset(int32 Id, bool bPreset)
{
	const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.Find(Id);
	if (!Mine.IsValid() || Mine->bPreset == bPreset)
	{
		return;
	}
	FMwhLibraryStep To;
	To.Id = Id;
	To.Name = Mine->Name;
	To.bPreset = bPreset;
	ChangeMine(bPreset ? FString::Printf(TEXT("Add %s to My Presets"), *Mine->Name) : FString::Printf(TEXT("Remove %s from My Presets"), *Mine->Name), To);
}

void AMwhSculptPlayerController::DeleteMyCharacter(int32 Id)
{
	const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.Find(Id);
	if (!Mine.IsValid() || !Mine->bListed)
	{
		return;
	}
	FMwhLibraryStep To;
	To.Id = Id;
	To.Name = Mine->Name;
	To.bListed = false;
	To.bPreset = Mine->bPreset;
	ChangeMine(FString::Printf(TEXT("Delete %s"), *Mine->Name), To);
	if (!Mine->bListed)
	{
		ShowToast(FString::Printf(TEXT("%s is deleted. Undo brings it back"), *Mine->Name), 4.0);
	}
}

void AMwhSculptPlayerController::DuplicateMyCharacter(int32 Id)
{
	const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.Find(Id);
	if (!Mine.IsValid() || RefuseEditWhileHolding())
	{
		return;
	}
	DropDeletedCharacters();
	// (the copy has the same file and pictures: nothing is read or written but its line)
	const TSharedRef<FMwhSavedCharacter> Copy = MyCharacters.Add(Mine->Name, Mine->File);
	Copy->FileKey = Mine->FileKey;
	Copy->Face = Mine->Face;
	Copy->Body = Mine->Body;
	FMwhLibraryStep Back;
	Back.Id = Copy->Id;
	Back.Name = Copy->Name;
	Back.bListed = false;
	PushLibraryStep(FString::Printf(TEXT("Duplicate %s"), *Mine->Name), Back);
	StoreMyLine(Copy->Id);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_MINE copy id=%d of=%d name=%s"), Copy->Id, Id, *Copy->Name.Replace(TEXT(" "), TEXT("_"))));
}

void AMwhSculptPlayerController::DownloadMyCharacter(int32 Id)
{
	WithMyFile(Id, [this, Id](const TSharedPtr<const TArray<uint8>>& File)
		{
			const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.Find(Id);
			if (!File.IsValid() || !Mine.IsValid())
			{
				return;
			}
			TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
			UE::Tasks::Launch(UE_SOURCE_LOCATION, [Weak, File, Name = Mine->Name]()
				{
					// (written again under the name it has now)
					const FString FileName = MwhExport::SafeFileName(Name) + MwhMine::FileTail;
					FMwhCharacterDocument Document;
					TArray<uint8> Bytes;
					FString Error;
					bool bOk = MwhCharacterFile::Unpack(*File, Document, Error);
					Document.Name = Name;
					bOk = bOk && MwhCharacterFile::Pack(Document, Bytes, Error);
					if (bOk && MwhPage::CanTransferFiles())
					{
						bOk = MwhPage::Download(FileName, TEXT("application/zip"), Bytes.GetData(), Bytes.Num());
					}
					else if (bOk)
					{
						const FString Directory = FPaths::ProjectSavedDir() / TEXT("MwhIO/export");
						IFileManager::Get().MakeDirectory(*Directory, true);
						bOk = FFileHelper::SaveArrayToFile(Bytes, *(Directory / FileName));
					}
					AsyncTask(ENamedThreads::GameThread, [Weak, FileName, bOk]()
						{
							if (AMwhSculptPlayerController* Self = Weak.Get())
							{
								Self->ShowToast(bOk ? FString::Printf(TEXT("Saved %s"), *FileName) : FString::Printf(TEXT("%s could not be saved. Try again."), *FileName), 3.0);
							}
						});
				});
		});
}

void AMwhSculptPlayerController::DropDeletedCharacters()
{
	MyCharacters.DropDeleted([this](const FMwhSavedCharacter& Mine)
		{
			bool bNamed = BlendSlots.Contains(Mine.Index) || MyFilesWanted.Contains(Mine.Id)
				|| PictureItems.ContainsByPredicate([&Mine](const FMwhPictureWish& Wish) { return Wish.Id == Mine.Id; });
			for (const TArray<FHistoryEntry>* Stack : { &UndoStack, &RedoStack, &ClearedRedo })
			{
				bNamed = bNamed || Stack->ContainsByPredicate([&Mine](const FHistoryEntry& Entry) { return Entry.Library.Id == Mine.Id; });
			}
			return bNamed;
		});
}

// -------------------------------------------------------------------------------------------------------------------
// The store on this browser

void AMwhSculptPlayerController::StoreMyLine(int32 Id)
{
	const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.Find(Id);
	if (!Mine.IsValid() || !MwhPage::KeepsCharacters())
	{
		return;
	}
	if (Mine->bListed)
	{
		MwhPage::KeepLibraryEntry(Mine->Key + MwhMine::LineTail, FMwhCharacterLibrary::LineOf(*Mine));
	}
	else
	{
		// (its file stays: Undo needs it. The next visits let it go: Web/mwh-storage.js, readLibrary)
		MwhPage::DropLibraryEntry(Mine->Key + MwhMine::LineTail);
	}
}

void AMwhSculptPlayerController::StoreMyPictures(const FMwhSavedCharacter& Mine)
{
	if (!MwhPage::KeepsCharacters())
	{
		return;
	}
	if (Mine.Face.IsValid())
	{
		MwhPage::KeepLibraryEntry(Mine.FileKey + MwhMine::FaceTail, Mine.Face->Png);
	}
	if (Mine.Body.IsValid())
	{
		MwhPage::KeepLibraryEntry(Mine.FileKey + MwhMine::BodyTail, Mine.Body->Png);
	}
}

void AMwhSculptPlayerController::StoreMyFile(const FMwhSavedCharacter& Mine, const FString& FileBefore)
{
	if (!MwhPage::KeepsCharacters() || !Mine.File.IsValid())
	{
		return;
	}
	// (the file first, then the line that names it, then the file before it goes: at no moment is there a line without its file. The pictures as they are
	// by then: written from the task, the ones before could land over the new ones)
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	UE::Tasks::Launch(UE_SOURCE_LOCATION, [Weak, FileKey = Mine.FileKey, File = Mine.File, FileBefore]()
		{
			const bool bKept = MwhPage::KeepLibraryEntry(FileKey + MwhMine::FileTail, *File);
			AsyncTask(ENamedThreads::GameThread, [Weak, FileKey, FileBefore, bKept]()
				{
					AMwhSculptPlayerController* Self = Weak.Get();
					if (!Self || !bKept)
					{
						return;
					}
					// (a copy made meanwhile has the same file, and its line waited for it; one saved again since has another, which comes after this one)
					for (const TSharedRef<FMwhSavedCharacter>& C : Self->MyCharacters.All())
					{
						if (C->FileKey == FileKey)
						{
							Self->StoreMyLine(C->Id);
							Self->StoreMyPictures(*C);
						}
					}
					if (!FileBefore.IsEmpty())
					{
						for (const TCHAR* Tail : { MwhMine::FileTail, MwhMine::FaceTail, MwhMine::BodyTail })
						{
							MwhPage::DropLibraryEntry(FileBefore + Tail);
						}
					}
				});
		});
}

// -------------------------------------------------------------------------------------------------------------------
// The pictures: cut out of a frame of the view, as soon as the head is in it

void AMwhSculptPlayerController::WantPicture(int32 Id)
{
	PictureWishes.RemoveAll([Id](const FMwhPictureWish& Wish) { return Wish.Id == Id; });
	FMwhPictureWish& Wish = PictureWishes.AddDefaulted_GetRef();
	Wish.Id = Id;
	Wish.State = CharacterState;
}

void AMwhSculptPlayerController::WantPictureAgain()
{
	for (FMwhPictureWish& Item : PictureItems)
	{
		// (saved once more meanwhile: that wish stands)
		if (++Item.Tries < MwhMine::PictureTries && !PictureWishes.ContainsByPredicate([&Item](const FMwhPictureWish& Wish) { return Wish.Id == Item.Id; }))
		{
			PictureWishes.Add(Item);
		}
	}
	PictureItems.Reset();
}

bool AMwhSculptPlayerController::FindHeadInView(FVector2D& OutMiddle, double& OutSide) const
{
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	const AMwhLiveFace* Face = GetFace();
	if (!Face || !OrbitCamera || SizeX <= 0 || SizeY <= 0)
	{
		return false;
	}
	const FVector Eyes = Face->GetEyesCenter();
	// (the character faces +Y; from the side or from behind it is no portrait)
	const FVector Front = Face->GetActorTransform().TransformVectorNoScale(FVector(0.0, 1.0, 0.0));
	float Depth = 0.f;
	if (FVector::DotProduct((OrbitCamera->GetActorLocation() - Eyes).GetSafeNormal(), Front) < 0.5 || !ProjectToScreen(Eyes, OutMiddle, Depth))
	{
		return false;
	}
	const double Right = double(VisibleWidth()), Bottom = double(SizeY);
	OutSide = MwhMine::PortraitCm * PixelsPerCmAt(Depth);
	// (the whole face, not the whole square: that one is moved into the view below. The Body framing has the eyes 7 to 11 cm under its upper edge)
	const double Beside = OutSide * MwhMine::PortraitBeside;
	if (OutSide < MwhMine::LeastPortrait || OutMiddle.X < Beside || OutMiddle.X > Right - Beside || OutMiddle.Y < OutSide * MwhMine::PortraitAbove
		|| OutMiddle.Y > Bottom - OutSide * MwhMine::PortraitBelow)
	{
		// (a close-up shows less than a portrait round the eyes: they only have to be in its middle)
		if (OutSide < Bottom || OutMiddle.X < Right * 0.3 || OutMiddle.X > Right * 0.7 || OutMiddle.Y < Bottom * 0.3 || OutMiddle.Y > Bottom * 0.7)
		{
			return false;
		}
	}
	OutSide = FMath::Min3(OutSide, Right, Bottom);
	OutMiddle.X = FMath::Clamp(OutMiddle.X, OutSide * 0.5, Right - OutSide * 0.5);
	OutMiddle.Y = FMath::Clamp(OutMiddle.Y, OutSide * 0.5, Bottom - OutSide * 0.5);
	return true;
}

bool AMwhSculptPlayerController::FindBodyInView(FVector2D& OutMiddle, double& OutSide) const
{
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	const AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetBodyStatus() != AMwhLiveFace::EBodyStatus::Ready || SizeX <= 0 || SizeY <= 0)
	{
		return false;
	}
	// (in view: the crown and the soles. The square has the hair and some floor as well, as far as the view has them)
	const FVector Eyes = Face->GetEyesCenter();
	const double Floor = Face->GetActorLocation().Z;
	const double Right = double(VisibleWidth()), Bottom = double(SizeY);
	FVector2D Crown, Soles, Top, Feet;
	float Depth = 0.f;
	if (!ProjectToScreen(FVector(Eyes.X, Eyes.Y, Face->GetHeadBounds().Max.Z), Crown, Depth) || !ProjectToScreen(Eyes + FVector(0.0, 0.0, 20.0), Top, Depth)
		|| !ProjectToScreen(FVector(Eyes.X, Eyes.Y, Floor - 3.0), Feet, Depth) || !ProjectToScreen(FVector(Eyes.X, Eyes.Y, Floor), Soles, Depth))
	{
		return false;
	}
	const double Cut = MwhMine::BodyCutCm * PixelsPerCmAt(Depth);
	OutSide = FMath::Min3((Feet.Y - Top.Y) * 1.04, Right, Bottom);
	if (Crown.Y < -Cut || Soles.Y > Bottom + Cut || Soles.Y - Crown.Y < MwhMine::LeastPortrait || OutSide < Soles.Y - Crown.Y - 2.0 * Cut)
	{
		return false;   // (the last: a narrow window, the square would show the trunk alone)
	}
	OutMiddle.X = FMath::Clamp((Top.X + Feet.X) * 0.5, OutSide * 0.5, Right - OutSide * 0.5);
	OutMiddle.Y = FMath::Clamp((Top.Y + Feet.Y) * 0.5, OutSide * 0.5, Bottom - OutSide * 0.5);
	return true;
}

void AMwhSculptPlayerController::TickMyPicture()
{
	// (another character, or an edited one: no picture of the saved one can be had any more)
	PictureWishes.RemoveAll([this](const FMwhPictureWish& Wish) { return Wish.State != CharacterState || !MyCharacters.Find(Wish.Id).IsValid(); });
	if (PictureWishes.IsEmpty())
	{
		return;
	}
	FVector2D Middle = FVector2D::ZeroVector;
	double Side = 0.0;
	// (a script's recording has the frames for itself: a frame read back goes to one of the two)
	const bool bRecording = ScriptStep.IsSet() && ScriptStep->Verb == TEXT("record");
	// (a framing's glide ends first: on its way from the face to the whole body the face is in view and the feet are not, and the tile would have no body)
	const bool bGliding = !bAbsoluteCamera && (FMath::Abs(FMath::FindDeltaAngleDegrees(ViewYaw, Yaw)) > 1.f || FMath::Abs(ViewDistance - Distance) > 0.02f * Distance
		|| !ViewTarget.Equals(Target, 1.0));
	if (IsTakingPicture() || IsHolding() || bRecording || bGliding || !IsCharacterSettled() || !FindHeadInView(Middle, Side))
	{
		return;
	}
	PictureItems = MoveTemp(PictureWishes);
	PictureWishes.Reset();
	AskForFrame();
}

void AMwhSculptPlayerController::KeepPicture(int32 Width, int32 Height, const TArray<FColor>& Pixels)
{
	int32 SizeX = 0, SizeY = 0;
	GetViewportSize(SizeX, SizeY);
	FVector2D Middle = FVector2D::ZeroVector;
	double Side = 0.0;
	if (Width <= 0 || Height <= 0 || SizeX <= 0 || Pixels.Num() != Width * Height || !FindHeadInView(Middle, Side))
	{
		WantPictureAgain();
		return;
	}
	TArray<int32> Ids;
	for (const FMwhPictureWish& Item : PictureItems)
	{
		Ids.Add(Item.Id);
	}
	PictureItems.Reset();
	struct FCut
	{
		TArray<FColor> Pixels;
		int32 Size = 0;
	};
	const double Scale = double(Width) / double(SizeX);
	const TSharedRef<FCut> FaceCut = MakeShared<FCut>();
	const TSharedRef<FCut> BodyCut = MakeShared<FCut>();
	FaceCut->Pixels = FMwhCharacterLibrary::CutSquare(Pixels, Width, Height, Middle * Scale, Side * Scale, MwhMine::PictureSize, FaceCut->Size);
	if (FindBodyInView(Middle, Side))
	{
		BodyCut->Pixels = FMwhCharacterLibrary::CutSquare(Pixels, Width, Height, Middle * Scale, Side * Scale, MwhMine::PictureSize, BodyCut->Size);
	}
	FModuleManager::Get().LoadModule(TEXT("ImageWrapper"));   // (loaded here: the task may not)
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	UE::Tasks::Launch(UE_SOURCE_LOCATION, [Weak, Ids = MoveTemp(Ids), FaceCut, BodyCut]()
		{
			auto PictureOf = [](FCut& Cut)
			{
				TSharedPtr<FMwhCharacterPicture> Picture = MakeShared<FMwhCharacterPicture>();
				return Cut.Size > 0 && MwhExport::EncodeOpaquePng(Cut.Pixels, Cut.Size, Cut.Size, Picture->Png) ? Picture : TSharedPtr<FMwhCharacterPicture>();
			};
			const TSharedPtr<FMwhCharacterPicture> Face = PictureOf(*FaceCut);
			const TSharedPtr<FMwhCharacterPicture> Body = PictureOf(*BodyCut);
			AsyncTask(ENamedThreads::GameThread, [Weak, Ids, Face, Body]()
				{
					AMwhSculptPlayerController* Self = Weak.Get();
					if (!Self || !Face.IsValid())
					{
						return;
					}
					for (const int32 Id : Ids)
					{
						const TSharedPtr<FMwhSavedCharacter> Mine = Self->MyCharacters.Find(Id);
						if (!Mine.IsValid())
						{
							continue;
						}
						// (a view of the head alone leaves the body's picture as it is)
						Mine->Face = Face;
						Mine->Body = Body.IsValid() ? Body : Mine->Body;
						MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_MINE picture id=%d face=%d body=%d"), Id, Face->Png.Num(), Body.IsValid() ? Body->Png.Num() : 0));
						Self->StoreMyPictures(*Mine);
					}
				});
		});
}

// -------------------------------------------------------------------------------------------------------------------

void AMwhSculptPlayerController::TickStoreNotice()
{
	const MwhPage::EStoreState State = StoreNoticeLeft > 0.0 ? MwhPage::StoreState() : MwhPage::EStoreState::Good;
	if (State == MwhPage::EStoreState::Good)
	{
		return;
	}
	const FString Text = State == MwhPage::EStoreState::Full ? TEXT("This browser's storage is full: press Save to keep your character as a file.")
		: TEXT("This browser could not keep your character: press Save to get it as a file.");
	if (IsToastShown())
	{
		// (Save's own toast comes at the same moment: this one waits for it, and comes back after one that took its place)
		StoreNoticeLeft -= GetToast() == Text ? FApp::GetDeltaTime() : 0.0;
		return;
	}
	if (StoreNoticeLeft >= 10.0)
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_STORE %s"), State == MwhPage::EStoreState::Full ? TEXT("full") : TEXT("refused")));
	}
	else if (StoreNoticeLeft < 1.0)
	{
		StoreNoticeLeft = 0.0;
		return;
	}
	ShowToast(Text, StoreNoticeLeft);
}

void AMwhSculptPlayerController::TickLibrary()
{
	if (!IsViewReady())
	{
		return;
	}
	TickStoreNotice();
	if (!bLibraryTaken)
	{
		bLibraryTaken = true;
		TArray<TArray<uint8>> Parts;
		if (MwhPage::TakeKeptLibrary(Parts))
		{
			int32 Taken = 0;
			for (int32 Index = 0; Index + 2 < Parts.Num(); Index += 3)
			{
				Taken += MyCharacters.AddKept(Parts[Index], MoveTemp(Parts[Index + 1]), MoveTemp(Parts[Index + 2])) ? 1 : 0;
			}
			MyCharacters.SortKept();
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_MINE kept=%d"), Taken));
		}
	}
	TickMyFiles();
	TickNewPreset();
	TickMyPicture();
	// (the tiles are made again when the list changes, once the visitor's hand is off the panel; a new picture shows by itself)
	if (MyCharacters.GetRevision() != ShownLibraryRevision && (!PanelWidget.IsValid() || !PanelWidget->IsInUse()))
	{
		ShownLibraryRevision = MyCharacters.GetRevision();
		if (PanelWidget.IsValid() && (Panel == EMwhPanel::Presets || Panel == EMwhPanel::Blend || Panel == EMwhPanel::Characters))
		{
			PanelWidget->Refresh();
		}
	}
}

bool AMwhSculptPlayerController::StartLibraryStep(const TArray<FString>& Words)
{
	// mwh.mine <what> [<name>] [<more>]: what the tiles and their menu do, by a character's name (underscores for spaces)
	const FString What = Words.IsValidIndex(1) ? Words[1].ToLower() : FString(TEXT("list"));
	const FString Name = Words.IsValidIndex(2) ? Words[2] : FString();
	if (What == TEXT("new"))
	{
		NewPreset(Name.Replace(TEXT("_"), TEXT(" ")));
		return true;
	}
	const TSharedPtr<FMwhSavedCharacter> Mine = MyCharacters.FindName(Name);
	const int32 Id = Mine.IsValid() ? Mine->Id : 0;
	const FString More = Words.IsValidIndex(3) ? Words[3] : FString();
	if (What != TEXT("list") && Id == 0)
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_MINE none is called %s"), *Name));
		return true;
	}
	if (What == TEXT("open")) { OpenMyCharacter(Id); }
	else if (What == TEXT("apply")) { ApplyPreset(Mine->Index); }
	else if (What == TEXT("blend")) { BlendToPreset(Mine->Index, EPresetPart::Both); }
	else if (What == TEXT("slot")) { SetBlendSlot(FCString::Atoi(*More), Mine->Index); }
	else if (What == TEXT("rename")) { RenameMyCharacter(Id, More.Replace(TEXT("_"), TEXT(" "))); }
	else if (What == TEXT("duplicate")) { DuplicateMyCharacter(Id); }
	else if (What == TEXT("delete")) { DeleteMyCharacter(Id); }
	else if (What == TEXT("preset")) { SetMyPreset(Id, More != TEXT("0")); }
	else if (What == TEXT("file")) { DownloadMyCharacter(Id); }
	for (const TSharedRef<FMwhSavedCharacter>& C : MyCharacters.All())
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_MINE id=%d index=%d name=%s listed=%d preset=%d file=%d face=%d body=%d open=%d as_saved=%d"), C->Id, C->Index,
			*C->Name.Replace(TEXT(" "), TEXT("_")), C->bListed ? 1 : 0, C->bPreset ? 1 : 0, C->File.IsValid() ? C->File->Num() : 0, C->Face.IsValid() ? C->Face->Png.Num() : 0,
			C->Body.IsValid() ? C->Body->Png.Num() : 0, C->Id == MineId ? 1 : 0, IsMyCharacterAsSaved(C->Id) ? 1 : 0));
	}
	// (what a tile's picture could be of now, and how many wait for one)
	FVector2D Middle = FVector2D::ZeroVector;
	double HeadSide = 0.0, BodySide = 0.0;
	const bool bHead = FindHeadInView(Middle, HeadSide);
	const FVector2D HeadAt = Middle;
	const bool bBody = FindBodyInView(Middle, BodySide);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_MINE view head=%d at=%.0f,%.0f side=%.0f body=%d at=%.0f,%.0f side=%.0f settled=%d waiting=%d"), bHead ? 1 : 0, HeadAt.X, HeadAt.Y,
		HeadSide, bBody ? 1 : 0, Middle.X, Middle.Y, BodySide, IsCharacterSettled() ? 1 : 0, PictureWishes.Num()));
	return true;
}

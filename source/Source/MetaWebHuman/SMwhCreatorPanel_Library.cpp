// The Creator panel's saved characters: New Preset and the visitor's tiles of My Presets (the Presets and the Blend tool), and My Characters (the head
// row's Open), which stands for the Creator's Content Browser: opening, renaming, copying and deleting them

#include "Containers/Ticker.h"
#include "Engine/Texture2D.h"
#include "Framework/Application/SlateApplication.h"
#include "MwhPage.h"
#include "MwhUiImages.h"
#include "SMwhCreatorPanelPrivate.h"
#include "Widgets/Input/SEditableTextBox.h"

#define LOCTEXT_NAMESPACE "MwhCreatorPanel"

namespace MwhMyTiles
{
	/** The keyboard into a text box that has just been made or shown: a moment later, once a menu that closed has given the keys back to the picture */
	void FocusSoon(const TSharedRef<SEditableTextBox>& Box)
	{
		TWeakPtr<SEditableTextBox> Weak = Box;
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Weak](float)
			{
				const TSharedPtr<SEditableTextBox> Pinned = Weak.Pin();
				if (Pinned.IsValid() && FSlateApplication::IsInitialized())
				{
					FSlateApplication::Get().SetKeyboardFocus(Pinned.ToSharedRef(), EFocusCause::SetDirectly);
				}
				return false;
			}), 0.05f);
	}
}

TArray<MwhUi::FMenuItem> SMwhCreatorPanel::MyMenu(int32 Id, bool bGallery)
{
	const TWeakObjectPtr<AMwhSculptPlayerController> Weak = Controller;
	const TSharedPtr<FMwhSavedCharacter> Mine = Weak.IsValid() ? Weak->GetMyCharacters().Find(Id) : nullptr;
	TArray<MwhUi::FMenuItem> Items;
	if (!Mine.IsValid())
	{
		return Items;
	}
	auto Add = [&Items](const FText& Label, TFunction<void()> Do)
	{
		MwhUi::FMenuItem& Item = Items.AddDefaulted_GetRef();
		Item.Label = Label;
		Item.OnPicked = FSimpleDelegate::CreateLambda([Do]() { Do(); });
	};
	if (bGallery)
	{
		Add(LOCTEXT("MineOpen", "Open"), [Weak, Id]() { if (Weak.IsValid()) { Weak->OpenMyCharacter(Id); } });
	}
	Add(LOCTEXT("MineRename", "Rename"), [WeakPanel = TWeakPtr<SMwhCreatorPanel>(SharedThis(this)), Id]()
		{
			if (const TSharedPtr<SMwhCreatorPanel> Panel = WeakPanel.Pin())
			{
				Panel->RenamingId = Id;
				Panel->Refresh();
			}
		});
	if (bGallery)
	{
		Add(LOCTEXT("MineDuplicate", "Duplicate"), [Weak, Id]() { if (Weak.IsValid()) { Weak->DuplicateMyCharacter(Id); } });
	}
	const bool bPreset = Mine->bPreset;
	Add(bPreset ? LOCTEXT("MineNoPreset", "Remove from My Presets") : LOCTEXT("MinePreset", "Add to My Presets"),
		[Weak, Id, bPreset]() { if (Weak.IsValid()) { Weak->SetMyPreset(Id, !bPreset); } });
	if (bGallery)
	{
		Add(LOCTEXT("MineFile", "Save as File"), [Weak, Id]() { if (Weak.IsValid()) { Weak->DownloadMyCharacter(Id); } });
	}
	Add(LOCTEXT("MineDelete", "Delete"), [Weak, Id]() { if (Weak.IsValid()) { Weak->DeleteMyCharacter(Id); } });
	return Items;
}

TSharedRef<SWidget> SMwhCreatorPanel::MyTile(const TSharedRef<FMwhSavedCharacter>& Mine, TFunction<void(int32)> OnPick, TFunction<bool(int32)> IsSelected,
	const FMwhPresetTileActions& Actions, bool bGallery)
{
	constexpr float Tile = 112.f;
	const int32 Index = Mine->Index;
	auto ShowsBody = [this, Mine, Index]() { return bPresetBodies != BodyTiles.Contains(Index) && Mine->Body.IsValid(); };
	const TFunction<void(const FVector2f&)> OpenItsMenu = Actions.OnMenu ? TFunction<void(const FVector2f&)>([OnMenu = Actions.OnMenu, Index](const FVector2f& At) { OnMenu(Index, At); })
		: TFunction<void(const FVector2f&)>([this, Mine, bGallery](const FVector2f& At) { MwhUi::OpenMenu(AsShared(), At, MyMenu(Mine->Id, bGallery)); });
	const TSharedRef<SOverlay> Whole = SNew(SOverlay)
		+ SOverlay::Slot()
		[
			SNew(SMwhButton).FontSize(8.5f).ImageSize(FVector2D(Tile, Tile)).MinWidth(Tile + 16.f)
			.Text_Lambda([Mine, Cache = MakeShared<MwhUi::TCachedText<FString>>()]() { return Cache->Get(Mine->Name, [&Mine]() { return FText::FromString(Mine->Name); }); })
			.Image_Lambda([this, Mine, ShowsBody]() -> UTexture2D* { return Controller.IsValid() ? Controller->GetMyPicture(Mine->Id, ShowsBody()) : nullptr; })
			.ImageCaption(LOCTEXT("MineNoPicture", "No picture"))
			.Badge_Lambda([this, Index]() { return Controller.IsValid() && Controller->GetLoadingPreset() == Index ? LOCTEXT("MineLoading", "loading") : FText::GetEmpty(); })
			.Selected_Lambda([IsSelected, Index]() { return IsSelected(Index); })
			.OnClicked_Lambda([this, OnPick, Index]()
				{
					// (the second click of a double click, while the first one's character is on its way)
					if (Controller.IsValid() && Controller->GetLoadingPreset() != Index)
					{
						OnPick(Index);
					}
				})
			.OnDoubleClicked(Actions.OnDoubleClick ? FSimpleDelegate::CreateLambda([OnDouble = Actions.OnDoubleClick, Index]() { OnDouble(Index); }) : FSimpleDelegate())
			.OnMenu(FMwhMenuAt::CreateLambda([OpenItsMenu](const FVector2f& At) { OpenItsMenu(At); }))
			.Tip(Actions.Tip)
			.OnDragDetected(Actions.bDraggable ? FOnDragDetected::CreateLambda([Index](const FGeometry&, const FPointerEvent&)
				{
					return FReply::Handled().BeginDragDrop(FMwhPresetDragDrop::New(Index));
				}) : FOnDragDetected())
		]
		// (the menu for those who do not try a right click)
		+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Top).Padding(FMargin(3.f, 3.f, 0.f, 0.f))
		[
			SNew(SMwhButton).Text(LOCTEXT("MineMore", "...")).FontSize(9.f).MinWidth(22.f)
			.Tip(bGallery ? LOCTEXT("MineMoreTip", "Rename, duplicate, save as a file or delete it") : LOCTEXT("MineMorePresetTip", "Rename it, take it out of My Presets or delete it"))
			.OnClicked_Lambda([OpenItsMenu]()
				{
					const FVector2f At = FSlateApplication::Get().GetCursorPos();
					OpenItsMenu(At);
				})
		]
		+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Top).Padding(FMargin(0.f, 3.f, 3.f, 0.f))
		[
			SNew(SBox).WidthOverride(22.f).HeightOverride(22.f)
			.Visibility_Lambda([Mine]() { return Mine->Body.IsValid() ? EVisibility::Visible : EVisibility::Collapsed; })
			[
				SNew(SMwhButton).ImageSize(FVector2D(16.0, 16.0)).MinWidth(22.f)
				.Tip(LOCTEXT("MineThumbnailTip", "Show the head or the body on this tile"))
				.Image_Lambda([]() { return MwhUiImages::Get(TEXT("Icons/ThumbnailType")); })
				.Selected_Lambda([ShowsBody]() { return !ShowsBody(); })
				.OnClicked_Lambda([this, Index]() { if (BodyTiles.Contains(Index)) { BodyTiles.Remove(Index); } else { BodyTiles.Add(Index); } })
			]
		];
	if (RenamingId == Mine->Id)
	{
		const TSharedRef<SEditableTextBox> Box = SNew(SEditableTextBox).Style(&MwhCreatorPanel::TextBoxStyle()).Font(MwhUi::Font(9.f)).Text(FText::FromString(Mine->Name))
			.MaximumLength(AMwhSculptPlayerController::MaxNameLength).SelectAllTextWhenFocused(true).RevertTextOnEscape(true)
			.OnTextCommitted_Lambda([this, Id = Mine->Id](const FText& Text, ETextCommit::Type Commit)
				{
					if (RenamingId != Id)
					{
						return;
					}
					RenamingId = 0;   // (the box goes with it: its visibility)
					if (Commit != ETextCommit::OnCleared && Controller.IsValid())
					{
						Controller->RenameMyCharacter(Id, Text.ToString());
					}
					if (Commit != ETextCommit::OnUserMovedFocus)
					{
						MwhUi::ReturnKeysToViewport();
					}
				});
		// (Esc lets the name go at once: the text box itself takes the first one to drop its selection, the second to put its text back, and stays open)
		Box->SetOnKeyDownHandler(FOnKeyDown::CreateLambda([this](const FGeometry&, const FKeyEvent& Event)
			{
				if (Event.GetKey() != EKeys::Escape)
				{
					return FReply::Unhandled();
				}
				RenamingId = 0;
				MwhUi::ReturnKeysToViewport();
				return FReply::Handled();
			}));
		Whole->AddSlot().HAlign(HAlign_Fill).VAlign(VAlign_Bottom)
			[
				SNew(SBox).Visibility_Lambda([this, Id = Mine->Id]() { return RenamingId == Id ? EVisibility::Visible : EVisibility::Collapsed; })
				[
					Box
				]
			];
		MwhMyTiles::FocusSoon(Box);
	}
	return Whole;
}

TSharedRef<SWidget> SMwhCreatorPanel::MyPresetGrid(TFunction<void(int32)> OnPick, TFunction<bool(int32)> IsSelected, const FMwhPresetTileActions& Actions)
{
	const TSharedRef<SWrapBox> Wrap = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4.0, 4.0));
	if (Controller.IsValid())
	{
		for (const TSharedRef<FMwhSavedCharacter>& Mine : Controller->GetMyCharacters().All())
		{
			if (Mine->bListed && Mine->bPreset)
			{
				Wrap->AddSlot()
					[
						SNew(SBox)
						.Visibility_Lambda([this, Mine]() { return LibrarySearch().IsEmpty() || Mine->Name.Contains(LibrarySearch(), ESearchCase::IgnoreCase) ? EVisibility::Visible : EVisibility::Collapsed; })
						[
							MyTile(Mine, OnPick, IsSelected, Actions, /*bGallery*/ false)
						]
					];
			}
		}
	}
	return Wrap;
}

TSharedRef<SWidget> SMwhCreatorPanel::NewPresetRow()
{
	const TWeakObjectPtr<AMwhSculptPlayerController> Weak = Controller;
	const TSharedRef<SEditableTextBox> Box = SNew(SEditableTextBox).Style(&MwhCreatorPanel::TextBoxStyle()).Font(MwhUi::Font(10.f)).Text(FText::FromString(NewPresetName))
		.MaximumLength(AMwhSculptPlayerController::MaxNameLength).SelectAllTextWhenFocused(true)
		.HintText(LOCTEXT("NewPresetHint", "Name of the preset"))
		.OnTextChanged_Lambda([this](const FText& Text) { NewPresetName = Text.ToString(); });
	auto Save = [this]()
	{
		bNamingPreset = false;
		// (its tile is the first of My Presets: the section opens, and no search hides it)
		Folded.Remove(FoldId(EMwhPanel::Blend, LOCTEXT("MyPresets", "My Presets").ToString(), /*bSmall*/ true));
		BlendSearch.Reset();
		if (Controller.IsValid())
		{
			Controller->NewPreset(NewPresetName);
		}
		MwhUi::ReturnKeysToViewport();
	};
	Box->SetOnKeyDownHandler(FOnKeyDown::CreateLambda([this, Save](const FGeometry&, const FKeyEvent& Event)
		{
			if (Event.GetKey() == EKeys::Enter)
			{
				Save();
				return FReply::Handled();
			}
			if (Event.GetKey() == EKeys::Escape)
			{
				bNamingPreset = false;
				MwhUi::ReturnKeysToViewport();
				return FReply::Handled();
			}
			return FReply::Unhandled();
		}));
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SBox).Visibility_Lambda([this]() { return bNamingPreset ? EVisibility::Collapsed : EVisibility::Visible; })
			[
				SNew(SMwhButton).FontSize(9.f)
				.Text_Lambda([Weak, Making = LOCTEXT("NewPresetMaking", "Saving..."), Plain = LOCTEXT("NewPreset", "+  New Preset")]() { return Weak.IsValid() && Weak->IsMakingPreset() ? Making : Plain; })
				.Tip(LOCTEXT("NewPresetTip", "Save the character as it is now as a preset of your own: it comes first in My Presets, to start from or to blend towards."))
				.Enabled_Lambda([Weak]() { return Weak.IsValid() && Weak->IsViewReady() && !Weak->IsMakingPreset() && !Weak->IsHolding(); })
				.OnClicked_Lambda([this, Box]()
					{
						if (Controller.IsValid())
						{
							NewPresetName = Controller->SuggestPresetName();
							Box->SetText(FText::FromString(NewPresetName));
							bNamingPreset = true;
							MwhMyTiles::FocusSoon(Box);
						}
					})
			]
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SHorizontalBox).Visibility_Lambda([this]() { return bNamingPreset ? EVisibility::Visible : EVisibility::Collapsed; })
			+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
			[
				Box
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4.f, 0.f, 0.f, 0.f)
			[
				SNew(SMwhButton).Text(LOCTEXT("NewPresetSave", "Save")).FontSize(9.f).Tip(LOCTEXT("NewPresetSaveTip", "Save the preset under this name (Enter)"))
				.OnClicked_Lambda(Save)
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4.f, 0.f, 0.f, 0.f)
			[
				SNew(SMwhButton).Text(LOCTEXT("NewPresetCancel", "Cancel")).FontSize(9.f).Tip(LOCTEXT("NewPresetCancelTip", "Save no preset (Esc)"))
				.OnClicked_Lambda([this]() { bNamingPreset = false; MwhUi::ReturnKeysToViewport(); })
			]
		];
}

void SMwhCreatorPanel::ToggleCharacters()
{
	if (!Controller.IsValid())
	{
		return;
	}
	const bool bOpen = Controller->GetPanel() == EMwhPanel::Characters;
	if (!bOpen)
	{
		BeforeCharacters = Controller->GetPanel();
	}
	Controller->SetPanel(bOpen ? BeforeCharacters : EMwhPanel::Characters);
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildCharacters()
{
	const TWeakObjectPtr<AMwhSculptPlayerController> Weak = Controller;
	const TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	int32 Num = 0;
	const TSharedRef<SWrapBox> Wrap = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4.0, 4.0));
	FMwhPresetTileActions Actions;
	Actions.Tip = LOCTEXT("MineTip", "Click to open it in place of the character on screen. Undo brings that one back.");
	auto Pick = [Weak](int32 Index)
	{
		const TSharedPtr<FMwhSavedCharacter> Mine = Weak.IsValid() ? Weak->GetMyCharacters().FindIndex(Index) : nullptr;
		// (the one on screen as its file has it is open. IsUnsaved does not say so: a preset put on it is a state that needs no saving either)
		if (Mine.IsValid() && !Weak->IsMyCharacterAsSaved(Mine->Id))
		{
			Weak->OpenMyCharacter(Mine->Id);
		}
	};
	auto IsOpen = [Weak](int32 Index)
	{
		const TSharedPtr<FMwhSavedCharacter> Mine = Weak.IsValid() ? Weak->GetMyCharacters().FindIndex(Index) : nullptr;
		return Mine.IsValid() && Mine->Id == Weak->GetMyCharacter();
	};
	if (Controller.IsValid())
	{
		for (const TSharedRef<FMwhSavedCharacter>& Mine : Controller->GetMyCharacters().All())
		{
			if (!Mine->bListed)
			{
				continue;
			}
			++Num;
			Wrap->AddSlot()
				[
					SNew(SBox)
					.Visibility_Lambda([this, Mine]() { return CharacterSearch.IsEmpty() || Mine->Name.Contains(CharacterSearch, ESearchCase::IgnoreCase) ? EVisibility::Visible : EVisibility::Collapsed; })
					[
						MyTile(Mine, Pick, IsOpen, Actions, /*bGallery*/ true)
					]
				];
		}
	}
	Box->AddSlot().AutoHeight()
		[
			Hint(Num > 0 ? LOCTEXT("MineHint", "The characters you saved. Click one to open it.")
				: LOCTEXT("MineEmpty", "No character is saved yet. Save (Ctrl+S) puts the one on screen here, with its picture; New Preset in Head & Body > Blend adds one to blend from."))
		];
	Box->AddSlot().AutoHeight()
		[
			Hint(MwhPage::KeepsCharacters() ? LOCTEXT("MineKept", "They stay on this browser until you delete them here, or with the downloaded data on the start page.")
				: LOCTEXT("MineVisit", "They last until this page is closed. To keep one, use its file (Save as File), or tick the box on the start page next time."))
		];
	Box->AddSlot().AutoHeight().HAlign(HAlign_Left).Padding(2.f, 2.f, 2.f, 6.f)
		[
			SNew(SMwhButton).Text(LOCTEXT("MineOpenFile", "Open File")).FontSize(9.f)
			.Tip(LOCTEXT("MineOpenFileTip", "Open a character file (.mwh) from your computer"))
			.Enabled_Lambda([Weak]() { return Weak.IsValid() && Weak->IsViewReady() && !Weak->IsImporting() && !Weak->IsExporting(); })
			.OnClicked_Lambda([Weak]() { if (Weak.IsValid()) { Weak->PickImportFiles(false); } })
		];
	if (Num > 0)
	{
		Box->AddSlot().AutoHeight().Padding(0.f, 2.f)
			[
				SearchBox(LOCTEXT("MineSearch", "Search"), [this]() -> FString& { return CharacterSearch; })
			];
		Box->AddSlot().AutoHeight()
			[
				SNew(SBox).Padding(FMargin(2.f, 2.f, 2.f, 6.f))
				.Visibility_Lambda([this]()
					{
						const bool bAny = CharacterSearch.IsEmpty() || (Controller.IsValid() && Controller->GetMyCharacters().All().ContainsByPredicate([this](const TSharedRef<FMwhSavedCharacter>& C)
							{
								return C->bListed && C->Name.Contains(CharacterSearch, ESearchCase::IgnoreCase);
							}));
						return bAny ? EVisibility::Collapsed : EVisibility::Visible;
					})
				[
					SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
					.Text_Lambda([this]() { return FText::Format(LOCTEXT("MineNoMatch", "No character is called \"{0}\"."), FText::FromString(CharacterSearch)); })
				]
			];
	}
	Box->AddSlot().AutoHeight().Padding(0.f, 4.f)[Wrap];
	return Box;
}

#undef LOCTEXT_NAMESPACE

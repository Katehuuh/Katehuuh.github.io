// The Creator panel's Presets tool, and the preset library it shares with the Blend tool (the search, the Thumbnail Type, the tiles)

#include "Engine/Texture2D.h"
#include "MwhUiImages.h"
#include "SMwhCreatorPanelPrivate.h"

#define LOCTEXT_NAMESPACE "MwhCreatorPanel"

TSharedRef<SWidget> SMwhCreatorPanel::PresetGrid(TFunction<void(int32)> OnPick, TFunction<bool(int32)> IsSelected, float Tile, bool bLegacy, bool bDraggable) const
{
	// (a draggable tile starts a preset drag once the pointer moves with the button down: the blend slots take it)
	const FOnDragDetected NoDrag;
	TSharedRef<SWrapBox> Wrap = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4.0, 4.0));
	const UMwhPresetLibrary* Library = Controller.IsValid() ? Controller->GetPresetLibrary() : nullptr;
	if (!Library)
	{
		return Hint(LOCTEXT("NoPresets", "The preset library is not in this build."));
	}
	const int32 First = bLegacy ? (Library->LegacyStart == INDEX_NONE ? Library->Names.Num() : Library->LegacyStart) : 0;
	const int32 Last = bLegacy ? Library->Names.Num() : Library->NumCreator();
	for (int32 Index = First; Index < Last; ++Index)
	{
		const FString Name = Library->Names[Index];
		// the Creator's thumbnail types: a tile shows the face or the body (the library's choice, flipped by the head icon on a tile); only the
		// Creator's own presets carry a body picture (Tools/ui_assets.py cuts them out of the preset packages)
		const FString BodyPicture = FString::Printf(TEXT("PresetBodies/%s"), *Name);
		auto ShowsBody = [this, Index, BodyPicture, bLegacy]()
		{
			const bool bFlipped = BodyTiles.Contains(Index);
			return !bLegacy && (bPresetBodies != bFlipped) && !MwhUiImages::Failed(BodyPicture);
		};
		Wrap->AddSlot()
			[
				SNew(SBox)
				// (the library's search: a tile whose name lacks the text is not shown)
				.Visibility_Lambda([this, Name]() { return LibrarySearch().IsEmpty() || Name.Contains(LibrarySearch(), ESearchCase::IgnoreCase) ? EVisibility::Visible : EVisibility::Collapsed; })
				[
					SNew(SOverlay)
					+ SOverlay::Slot()
					[
						// (the Creator's asset tile: 128 across with a 112 picture, SMetaHumanCharacterEditorAssetViewsPanel's TileSize and ThumbnailSize)
						SNew(SMwhButton).Text(FText::FromString(Name)).FontSize(8.5f).ImageSize(FVector2D(Tile, Tile)).ImageUV(MwhUi::PortraitUV()).MinWidth(Tile + 16.f)
						.Image_Lambda([this, Index, ShowsBody, BodyPicture]() -> UTexture2D*
							{
								if (ShowsBody())
								{
									if (UTexture2D* Body = MwhUiImages::Get(BodyPicture))
									{
										return Body;
									}
								}
								return Controller.IsValid() ? Controller->GetPresetThumbnail(Index) : nullptr;
							})
						.Selected_Lambda([IsSelected, Index]() { return IsSelected(Index); })
						.Badge_Lambda([this, Index]() { return Controller.IsValid() && Controller->GetQueuedPreset() == Index ? LOCTEXT("PresetQueued", "queued") : FText::GetEmpty(); })
						.OnClicked_Lambda([OnPick, Index]() { OnPick(Index); })
						.OnDragDetected(bDraggable ? FOnDragDetected::CreateLambda([Index](const FGeometry&, const FPointerEvent&)
							{
								return FReply::Handled().BeginDragDrop(FMwhPresetDragDrop::New(Index));
							}) : NoDrag)
					]
					// The download of the preset this tile put on, while it is being put together (the picture's sign says the same, top
					// left): its share and a bar over the bottom of the picture; a failure says so here too (its Retry is in the picture)
					+ SOverlay::Slot().HAlign(HAlign_Fill).VAlign(VAlign_Bottom).Padding(FMargin(8.f, 0.f, 8.f, 24.f))
					[
						SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(4.f, 2.f, 4.f, 3.f))
						.BorderBackgroundColor(FSlateColor(FLinearColor(0.f, 0.f, 0.f, 0.74f)))
						.Visibility_Lambda([this, Index]()
							{
								return Controller.IsValid() && (Controller->GetLoadingPreset() == Index || Controller->GetFailedPreset() == Index)
									? EVisibility::HitTestInvisible : EVisibility::Collapsed;
							})
						[
							SNew(SVerticalBox)
							+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)
							[
								SNew(STextBlock).Font(MwhUi::Font(8.5f, true))
								.ColorAndOpacity_Lambda([this, Index]() { return FSlateColor(Controller.IsValid() && Controller->GetFailedPreset() == Index ? MwhUi::Warning : MwhUi::Ink); })
								.Text_Lambda([this, Index]()
									{
										if (!Controller.IsValid() || Controller->GetFailedPreset() == Index)
										{
											return LOCTEXT("PresetTileFailed", "Failed: Retry");
										}
										const float Share = Controller->GetHoldFraction();
										return Share < 0.f ? LOCTEXT("PresetTileLoading", "Loading")
											: FText::Format(LOCTEXT("PresetTileLoadingShare", "Loading {0} %"), FText::AsNumber(FMath::FloorToInt32(Share * 100.f)));
									})
							]
							+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f, 0.f, 0.f)
							[
								SNew(SBox).HeightOverride(3.f)
								.Visibility_Lambda([this, Index]() { return Controller.IsValid() && Controller->GetLoadingPreset() == Index ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
								[
									SNew(SHorizontalBox)
									+ SHorizontalBox::Slot().FillWidth(TAttribute<float>::CreateLambda([this]() { return Controller.IsValid() ? FMath::Max(Controller->GetHoldFraction(), 0.f) : 0.f; }))
									[
										SNew(SBorder).BorderImage(MwhUi::Solid()).BorderBackgroundColor(FSlateColor(MwhUi::AccentBlue))
									]
									+ SHorizontalBox::Slot().FillWidth(TAttribute<float>::CreateLambda([this]() { return Controller.IsValid() ? 1.f - FMath::Max(Controller->GetHoldFraction(), 0.f) : 1.f; }))
									[
										SNew(SBorder).BorderImage(MwhUi::Solid()).BorderBackgroundColor(FSlateColor(FLinearColor(1.f, 1.f, 1.f, 0.18f)))
									]
								]
							]
						]
					]
					+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Top).Padding(FMargin(0.f, 3.f, 3.f, 0.f))
					[
						SNew(SBox).WidthOverride(22.f).HeightOverride(22.f)
						.Visibility_Lambda([bLegacy]() { return bLegacy ? EVisibility::Collapsed : EVisibility::Visible; })
						[
							SNew(SMwhButton).ImageSize(FVector2D(16.0, 16.0)).MinWidth(22.f)
							.Tip(LOCTEXT("ThumbnailTypeTip", "Click on the head icon to toggle visualization of the head on the thumbnail on or off."))
							.Image_Lambda([]() { return MwhUiImages::Get(TEXT("Icons/ThumbnailType")); })
							.Selected_Lambda([ShowsBody]() { return !ShowsBody(); })
							.OnClicked_Lambda([this, Index]() { if (BodyTiles.Contains(Index)) { BodyTiles.Remove(Index); } else { BodyTiles.Add(Index); } })
						]
					]
				]
			];
	}
	return Wrap;
}

TSharedRef<SWidget> SMwhCreatorPanel::PresetLibraryBar()
{
	// The Creator's library bar: a search box (the tiles whose name has the text stay), and its Thumbnail Type, Face or Body, for every tile
	// (a tile's head icon flips that one)
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f)
		[
			SearchBox(LOCTEXT("PresetSearch", "Search"), [this]() -> FString& { return LibrarySearch(); })
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f, 0.f, 4.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2.f, 0.f, 8.f, 0.f)
			[
				SNew(STextBlock).Text(LOCTEXT("ThumbnailType", "Thumbnail Type")).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2.f, 0.f)
			[
				SNew(SMwhButton).Text(LOCTEXT("ThumbnailFace", "Face")).FontSize(9.f).MinWidth(54.f)
				.Tip(LOCTEXT("ThumbnailTypeFaceTip", "Show each preset's face"))
				.Selected_Lambda([this]() { return !bPresetBodies; })
				.OnClicked_Lambda([this]() { bPresetBodies = false; BodyTiles.Reset(); })
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2.f, 0.f)
			[
				SNew(SMwhButton).Text(LOCTEXT("ThumbnailBody", "Body")).FontSize(9.f).MinWidth(54.f)
				.Tip(LOCTEXT("ThumbnailTypeBodyTip", "Show each preset's body"))
				.Selected_Lambda([this]() { return bPresetBodies; })
				.OnClicked_Lambda([this]() { bPresetBodies = true; BodyTiles.Reset(); })
			]
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::PresetNoMatch() const
{
	// a search that matches no preset says so (never an empty library)
	const UMwhPresetLibrary* Library = Controller.IsValid() ? Controller->GetPresetLibrary() : nullptr;
	return SNew(SBox).Padding(FMargin(2.f, 2.f, 2.f, 6.f))
		.Visibility_Lambda([this, Library]()
			{
				const bool bAny = !Library || Library->Names.ContainsByPredicate([this](const FString& N) { return N.Contains(LibrarySearch(), ESearchCase::IgnoreCase); });
				return LibrarySearch().IsEmpty() || bAny ? EVisibility::Collapsed : EVisibility::Visible;
			})
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
			.Text_Lambda([this]() { return FText::Format(LOCTEXT("PresetNoMatch", "No preset is called \"{0}\"."), FText::FromString(LibrarySearch())); })
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildPresets()
{
	const UMwhPresetLibrary* Library = Controller.IsValid() ? Controller->GetPresetLibrary() : nullptr;
	const int32 NumLegacy = Library && Library->LegacyStart != INDEX_NONE ? Library->Names.Num() - Library->LegacyStart : 0;
	// (a pick puts the preset on; the tile of the preset being put on, else the one on, is the picked one)
	auto Pick = [this](int32 Index) { if (Controller.IsValid()) { Controller->ApplyPreset(Index); } };
	auto IsOn = [this](int32 Index) { return Controller.IsValid() && (Controller->GetLoadingPreset() != INDEX_NONE ? Controller->GetLoadingPreset() : Controller->GetAppliedPreset()) == Index; };
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()[Title(LOCTEXT("PresetsTitle", "Presets"))]
		+ SVerticalBox::Slot().AutoHeight()[Hint(LOCTEXT("PresetsHint", "Pick a MetaHuman to start from: its face, skin, eyes, makeup, teeth and eyelashes."))]
		+ SVerticalBox::Slot().AutoHeight()[PresetLibraryBar()]
		+ SVerticalBox::Slot().AutoHeight()[PresetNoMatch()];
	if (NumLegacy > 0)
	{
		// the Legacy group: the old web Creator's presets, a header above the Creator's own tiles (below them it was past the panel's edge, where a
		// visitor never scrolls to). Closed, it costs nothing (no tile is built or read); opened, its tiles are read from their own container
		// (a few MB) and a preset's data when it is picked. The arrow is plain text: the panel's font has no triangle glyph
		Box->AddSlot().AutoHeight().Padding(0.f, 2.f, 0.f, 6.f)
			[
				SNew(SMwhButton).FontSize(10.f).MinWidth(90.f)
				.Text_Lambda([this, NumLegacy]() { return FText::Format(LOCTEXT("LegacyHeader", "{0}  Legacy presets ({1})"), bLegacyOpen ? FText::FromString(TEXT("v")) : FText::FromString(TEXT(">")), FText::AsNumber(NumLegacy)); })
				.Selected_Lambda([this]() { return bLegacyOpen; })
				.Tip(LOCTEXT("LegacyHeaderTip", "The old web Creator's presets: show or hide them"))
				.OnClicked_Lambda([this]() { bLegacyOpen = !bLegacyOpen; })
			];
		Box->AddSlot().AutoHeight()
			[
				SNew(SBox).Visibility_Lambda([this]() { return bLegacyOpen ? EVisibility::Visible : EVisibility::Collapsed; })
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()[Hint(LOCTEXT("LegacyHint", "The old web Creator's presets, made from its Bridge downloads: face, skin, eyes, makeup, hair and eyebrows, the body type they were made for, and the clothes they wore."))]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)
					[
						PresetGrid(Pick, IsOn, 112.f, true)
					]
				]
			];
	}
	Box->AddSlot().AutoHeight()
		[
			PresetGrid(Pick, IsOn, 112.f)
		];
	return Box;
}

#undef LOCTEXT_NAMESPACE

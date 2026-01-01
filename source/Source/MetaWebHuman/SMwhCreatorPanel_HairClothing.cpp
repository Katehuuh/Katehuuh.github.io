// The Creator panel's Hair & Clothing tools: the Wardrobe (Selection: what is worn, the sizes) and the Costume (Details: each worn item's parameters)

#include "Engine/Texture2D.h"
#include "MwhColorPicker.h"
#include "SMwhCreatorPanelPrivate.h"
#include "Widgets/Input/SEditableTextBox.h"

#define LOCTEXT_NAMESPACE "MwhCreatorPanel"

namespace
{
	/** An outfit size in words: the outfit's sizes are named after the body shapes they were made for ("bodyShapeA": "Size A") */
	FText SizeLabel(const FString& Name)
	{
		static const FString Prefix = TEXT("bodyShape");
		return Name.StartsWith(Prefix, ESearchCase::IgnoreCase) && Name.Len() > Prefix.Len()
			? FText::Format(LOCTEXT("SizeLetter", "Size {0}"), FText::FromString(Name.RightChop(Prefix.Len())))
			: FText::FromString(FName::NameToDisplayString(Name, false));
	}
}

TSharedRef<SWidget> SMwhCreatorPanel::WardrobeStatusLine() const
{
	// a row of fixed height (two lines): the tiles below never move when a line comes, goes or wraps
	return SNew(SBox).Padding(FMargin(2.f, 2.f, 2.f, 6.f)).HeightOverride(34.f)
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::Accent))
			.Text_Lambda([this]()
				{
					const AMwhLiveFace* Face = LiveFace();
					if (!Face)
					{
						return FText::GetEmpty();
					}
					// what could not be loaded (retried once; what was worn before is back), else what is being fetched
					if (!Face->GetWardrobeError().IsEmpty())
					{
						return FText::FromString(Face->GetWardrobeError());
					}
					if (Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Failed && !Face->GetWardrobe().Outfit.Item.IsEmpty()
						&& !MwhUnderwear::IsSportsSetItem(Face->GetWardrobe().Outfit.Item))
					{
						return LOCTEXT("OutfitNoBody", "The outfit needs the body, and the body could not be loaded. Check your connection, then press Retry.");
					}
					// (the viewport's line: the same text, the same half-second threshold)
					if (!Face->IsWardrobeLoading() || Face->GetWardrobeLoadingSeconds() <= 0.5)
					{
						return FText::GetEmpty();
					}
					return FText::Format(LOCTEXT("WardrobeLoading", "{0}   {1} s"), FText::FromString(Face->GetWardrobeLoadingText()),
						FText::AsNumber(FMath::FloorToInt32(Face->GetWardrobeLoadingSeconds())));
				})
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildWardrobe()
{
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("WardrobeTitle", "Wardrobe"))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("WardrobeHint", "Pick hair and clothing. Ctrl-click to pick several."))];
	Box->AddSlot().AutoHeight()[WardrobeStatusLine()];
	auto Face = [this]() { return LiveFace(); };
	const AMwhLiveFace* Current = Face();
	const UMwhGroomLibrary* Grooms = Current ? Current->GetGroomLibrary() : nullptr;
	const UMwhOutfitLibrary* Outfits = Current ? Current->GetOutfitLibrary() : nullptr;
	if (!Grooms && !Outfits)
	{
		Box->AddSlot().AutoHeight()[Hint(LOCTEXT("NoWardrobe", "The wardrobe is not in this build."))];
		return Box;
	}

	// the Creator's preview switches: grooms and outfit shown or hidden (its viewport's Grooms and Outfit Clothing Visible/Hidden)
	Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 4.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 4.f, 0.f)
			[
				SNew(SMwhButton).FontSize(9.f)
				.Text_Lambda([Face]() { const AMwhLiveFace* F = Face(); return F && F->AreGroomsHidden() ? LOCTEXT("GroomsHidden", "Grooms: hidden") : LOCTEXT("GroomsShown", "Grooms: shown"); })
				.Selected_Lambda([Face]() { const AMwhLiveFace* F = Face(); return F && F->AreGroomsHidden(); })
				.OnClicked_Lambda([Face]() { if (AMwhLiveFace* F = Face()) { F->SetGroomsHidden(!F->AreGroomsHidden()); } })
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SMwhButton).FontSize(9.f)
				.Text_Lambda([Face]() { const AMwhLiveFace* F = Face(); return F && F->IsOutfitHidden() ? LOCTEXT("OutfitHidden", "Outfit: hidden") : LOCTEXT("OutfitShown", "Outfit: shown"); })
				.Selected_Lambda([Face]() { const AMwhLiveFace* F = Face(); return F && F->IsOutfitHidden(); })
				.OnClicked_Lambda([Face]() { if (AMwhLiveFace* F = Face()) { F->SetOutfitHidden(!F->IsOutfitHidden()); } })
			]
		];

	// the Creator's library search: every section's tiles whose name has the text (the section tabs apply without one)
	Box->AddSlot().AutoHeight().Padding(0.f, 2.f)
		[
			SearchBox(LOCTEXT("WardrobeSearch", "Search hair and clothing"), [this]() -> FString& { return WardrobeSearch; })
		];

	// the Creator's sections: its groom slots, then the outfits
	const TArray<FText> Sections = { LOCTEXT("SecHair", "Hair"), LOCTEXT("SecEyebrows", "Eyebrows"), LOCTEXT("SecEyelashes", "Eyelashes"),
		LOCTEXT("SecBeard", "Beard"), LOCTEXT("SecMustache", "Mustache"), LOCTEXT("SecPeachfuzz", "Peach Fuzz"), LOCTEXT("SecOutfits", "Outfits") };
	TSharedRef<SWrapBox> SectionTabs = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(3.0, 3.0));
	for (int32 Index = 0; Index < Sections.Num(); ++Index)
	{
		SectionTabs->AddSlot()
			[
				SNew(SMwhButton).Text(Sections[Index]).FontSize(9.f)
				.Selected_Lambda([this, Index]() { return WardrobeSearch.IsEmpty() && WardrobeSection == Index; })
				.OnClicked_Lambda([this, Index]()
					{
						// a groom's section frames the head (the hair it fetches stays in view), the outfits the upper body
						WardrobeSection = Index;
						if (Controller.IsValid())
						{
							Controller->FrameView(Index < MwhWardrobe::NumGroomSlots ? EMwhFraming::Face : EMwhFraming::UpperBody);
						}
					})
			];
	}
	Box->AddSlot().AutoHeight().Padding(0.f, 2.f, 0.f, 4.f)[SectionTabs];

	// the picked tiles' actions (the Creator's Wear and Remove on a multi-selection): per slot the last tile picked is worn
	auto IsPicked = [this](int32 Section, const FString& Name)
	{
		return WardrobePicked.ContainsByPredicate([Section, &Name](const TPair<int32, FString>& P) { return P.Key == Section && P.Value == Name; });
	};
	Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 4.f)
		[
			SNew(SHorizontalBox)
			.Visibility_Lambda([this]() { return WardrobePicked.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
			+ SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 4.f, 0.f)
			[
				SNew(SMwhButton).FontSize(9.f)
				.Text_Lambda([this]() { return FText::Format(LOCTEXT("WearPicked", "Wear the {0} picked"), FText::AsNumber(WardrobePicked.Num())); })
				.OnClicked_Lambda([this]() { WearPicked(); })
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 4.f, 0.f)
			[
				SNew(SMwhButton).FontSize(9.f).Text(LOCTEXT("TakeOffPicked", "Take them off"))
				.OnClicked_Lambda([this]() { TakeOffPicked(); })
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SMwhButton).FontSize(9.f).Text(LOCTEXT("ClearPicked", "Clear the picks"))
				.OnClicked_Lambda([this]() { WardrobePicked.Reset(); })
			]
		];

	// the items of every section, "None" first in each: the section's tiles show, or with a search the matching tiles of all
	struct FTile { int32 Section; FString Name; FText Label; TSoftObjectPtr<UTexture2D> Image; };
	TArray<FTile> Tiles;
	for (int32 S = 0; S <= MwhWardrobe::NumGroomSlots; ++S)
	{
		Tiles.Add({ S, FString(), LOCTEXT("None", "None"), nullptr });
		if (S == MwhWardrobe::NumGroomSlots)
		{
			// the Sports Set: the sports bra and briefs a character without clothes of its own wears by default (no garment: its print on
			// the skin), picked and replaced like any outfit; None is the bare skin
			Tiles.Add({ S, MwhUnderwear::SportsSetItem(), FText::FromString(MwhUnderwear::SportsSetLabel()),
				TSoftObjectPtr<UTexture2D>(FSoftObjectPath(TEXT("/Game/MetaWebHuman/Wardrobe/Tiles/T_Tile_Underwear_SportsSet.T_Tile_Underwear_SportsSet"))) });
		}
		if (S == MwhWardrobe::NumGroomSlots && Outfits)
		{
			for (const FMwhOutfitItem& Item : Outfits->Items)
			{
				// (the garments a legacy preset wears as one mesh are that preset's, not tiles)
				if (Item.Source == TEXT("Legacy look"))
				{
					continue;
				}
				// (an outfit the Creator gives no picture has the game's own: Tools/editor/wardrobe_tiles.py renders it on the default body)
				const FString Tile = FString::Printf(TEXT("/Game/MetaWebHuman/Wardrobe/Tiles/T_Tile_%s.T_Tile_%s"), *Item.Name, *Item.Name);
				Tiles.Add({ S, Item.Name, FText::FromString(Item.DisplayName), Item.Thumbnail.IsNull() ? TSoftObjectPtr<UTexture2D>(FSoftObjectPath(Tile)) : Item.Thumbnail });
			}
		}
		else if (Grooms)
		{
			for (const FMwhGroomItem& Item : Grooms->Items)
			{
				if (int32(Item.Slot) == S)
				{
					Tiles.Add({ S, Item.Name, FText::FromString(Item.DisplayName.IsEmpty() ? Item.Name : Item.DisplayName), Item.Thumbnail });
				}
			}
		}
	}
	TSharedRef<SWrapBox> Grid = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4.0, 4.0));
	for (const FTile& Tile : Tiles)
	{
		const int32 Section = Tile.Section;
		const FString Name = Tile.Name;
		const FString Label = Tile.Label.ToString();
		const TSoftObjectPtr<UTexture2D> Image = Tile.Image;
		const int32 Slot = Section == MwhWardrobe::NumGroomSlots ? INDEX_NONE : Section;
		// every tile has its picture's place: None a cross, a picture still loading dots, one that could not load the section
		const FText Section_ = Sections[Section];
		// (with a search the tiles of every section mix: each says its section, "Hair: Twisted Braids"; every tile is the Creator's
		// one width, so a long name wraps instead of leaving holes in the grid)
		const FText SearchLabel = FText::Format(LOCTEXT("TileInSection", "{0}: {1}"), Sections[Section], Tile.Label);
		Grid->AddSlot()
			[
				// (V-08: the Creator's asset tile is 128 across with a 112 picture, SMetaHumanCharacterEditorAssetViewsPanel's TileSize and ThumbnailSize)
				SNew(SBox).WidthOverride(128.f)
				.ToolTipText(Name == MwhUnderwear::SportsSetItem() ? LOCTEXT("SportsSetTip", "The sports bra and briefs, which a character without clothes of its own wears by default. A top or trousers replace them and leave the rest bare; None is the bare skin.")
					: Name.IsEmpty() && Section == MwhWardrobe::NumGroomSlots ? LOCTEXT("OutfitNoneTip", "No outfit and no Sports Set: the bare skin, where the bounce of the breasts and the belly shows best.")
					: FText::GetEmpty())
				.Visibility_Lambda([this, Section, Name, Label]()
					{
						if (WardrobeSearch.IsEmpty())
						{
							return Section == WardrobeSection ? EVisibility::Visible : EVisibility::Collapsed;
						}
						return !Name.IsEmpty() && (Label.Contains(WardrobeSearch) || Name.Contains(WardrobeSearch)) ? EVisibility::Visible : EVisibility::Collapsed;
					})
				[
					SNew(SMwhButton).Text_Lambda([this, Label = Tile.Label, SearchLabel]() { return WardrobeSearch.IsEmpty() ? Label : SearchLabel; })
					.FontSize(8.5f).ImageSize(FVector2D(112.0, 112.0)).MinWidth(128.f)
					.Image_Lambda([this, Image]() { return Controller.IsValid() && !Image.IsNull() ? Controller->GetWardrobeImage(Image) : nullptr; })
					.ImageCaption_Lambda([this, Image, Name, Section_]()
						{
							return Name.IsEmpty() ? FText::FromString(TEXT("\u00D7"))
								: Image.IsNull() || (Controller.IsValid() && Controller->IsWardrobeImageFailed(Image)) ? Section_ : FText::FromString(TEXT("\u2026"));
						})
					// the Creator's tile states: worn, fetched (in this visit: no download when worn again), being fetched, failed
					.BadgeIcon_Lambda([Face, Slot, Name]() -> FString
						{
							// the Creator's state icons (SMetaHumanCharacterAssetViewItem): worn (the garment), fetched and ready (the tick), being fetched
							// (the cog it shows for an item that needs preparing) and failed (the amber warning)
							const AMwhLiveFace* F = Face();
							switch (F ? F->GetItemState(Slot, Name) : AMwhLiveFace::EItemState::None)
							{
							case AMwhLiveFace::EItemState::Worn: return TEXT("Icons/ContentActive");
							case AMwhLiveFace::EItemState::Loading: return TEXT("Icons/ContentDirty");
							case AMwhLiveFace::EItemState::Fetched: return TEXT("Icons/ContentChecked");
							case AMwhLiveFace::EItemState::Failed: return TEXT("Icons/ContentAvailable");
							default: return FString();
							}
						})
					.Marked_Lambda([IsPicked, Section, Name]() { return IsPicked(Section, Name); })
					.Selected_Lambda([Face, Section, Name]()
						{
							const AMwhLiveFace* F = Face();
							if (!F)
							{
								return false;
							}
							const FMwhWardrobeSettings& W = F->GetWardrobe();
							return (Section == MwhWardrobe::NumGroomSlots ? W.Outfit.Item : W.Groom(EMwhGroomSlot(Section)).Item) == Name;
						})
					.OnClicked_Lambda([this, Slot, Name]()
						{
							if (Controller.IsValid())
							{
								Controller->WearItem(Slot, Name);
							}
						})
					.OnModifiedClicked_Lambda([this, Section, Name]() { TogglePicked(Section, Name); })
				]
			];
	}
	// a search that matches nothing says so (never an empty grid)
	TArray<TPair<FString, FString>> Searchable;
	for (const FTile& Tile : Tiles)
	{
		if (!Tile.Name.IsEmpty())
		{
			Searchable.Add({ Tile.Name, Tile.Label.ToString() });
		}
	}
	Box->AddSlot().AutoHeight().Padding(2.f, 4.f)
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
			.Visibility_Lambda([this, Searchable]()
				{
					if (WardrobeSearch.IsEmpty())
					{
						return EVisibility::Collapsed;
					}
					const bool bAny = Searchable.ContainsByPredicate([this](const TPair<FString, FString>& T) { return T.Key.Contains(WardrobeSearch) || T.Value.Contains(WardrobeSearch); });
					return bAny ? EVisibility::Collapsed : EVisibility::Visible;
				})
			.Text_Lambda([this]() { return FText::Format(LOCTEXT("NoMatch", "Nothing in hair and clothing is called \"{0}\"."), FText::FromString(WardrobeSearch)); })
		];
	// a Legacy preset's clothes are one set (its top, bottom and shoes as one mesh), which no tile of the grid is: say that it is worn and what a
	// pick does to it (a garment replaces the whole set; None takes it off)
	Box->AddSlot().AutoHeight().Padding(2.f, 2.f, 2.f, 6.f)
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::Accent))
			.Visibility_Lambda([this, Face, Outfits]()
				{
					const AMwhLiveFace* F = Face();
					if (!WardrobeSearch.IsEmpty() || WardrobeSection != MwhWardrobe::NumGroomSlots || !F || !Outfits)
					{
						return EVisibility::Collapsed;
					}
					const int32 Worn = Outfits->IndexOf(F->GetWardrobe().Outfit.Item);
					return Worn != INDEX_NONE && Outfits->Items[Worn].Source == TEXT("Legacy look") ? EVisibility::Visible : EVisibility::Collapsed;
				})
			.Text(LOCTEXT("WornSet", "Worn: the clothes of the Legacy preset, its top, bottom and shoes as one set. Picking a garment below takes the whole set off and puts that garment on; None takes the set off."))
		];
	Box->AddSlot().AutoHeight()[Grid];

	// the Creator picks the size for the body; its Costume tool can override it (the outfit's sizes once it is loaded)
	auto SizeNames = [Face]()
	{
		TArray<FString> Names = { FString() };
		if (const AMwhLiveFace* F = Face())
		{
			Names.Append(F->GetOutfitSizeNames());
		}
		return Names;
	};
	TSharedRef<SVerticalBox> SizeBox = SNew(SVerticalBox)
		.Visibility_Lambda([this]() { return WardrobeSearch.IsEmpty() && WardrobeSection == MwhWardrobe::NumGroomSlots ? EVisibility::Visible : EVisibility::Collapsed; });
	SizeBox->AddSlot().AutoHeight()[Title(LOCTEXT("OutfitSize", "Size"))];
	SizeBox->AddSlot().AutoHeight()[Hint(LOCTEXT("OutfitSizeHint", "Auto: the size whose source body is closest to this body, then fitted to it."))];
	TSharedRef<SWrapBox> Sizes = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(3.0, 3.0));
	constexpr int32 MaxSizes = 12;
	for (int32 Index = 0; Index <= MaxSizes; ++Index)
	{
		Sizes->AddSlot()
			[
				SNew(SMwhButton).FontSize(9.f)
				.Visibility_Lambda([SizeNames, Index]() { return Index < SizeNames().Num() ? EVisibility::Visible : EVisibility::Collapsed; })
				.Text_Lambda([SizeNames, Index]()
					{
						const TArray<FString> Names = SizeNames();
						return !Names.IsValidIndex(Index) ? FText::GetEmpty() : Names[Index].IsEmpty() ? LOCTEXT("Auto", "Auto") : SizeLabel(Names[Index]);
					})
				.Selected_Lambda([Face, SizeNames, Index]()
					{
						const AMwhLiveFace* F = Face();
						const TArray<FString> Names = SizeNames();
						return F && Names.IsValidIndex(Index) && F->GetWardrobe().OutfitSize == Names[Index];
					})
				.OnClicked_Lambda([this, Face, SizeNames, Index]()
					{
						const TArray<FString> Names = SizeNames();
						if (AMwhLiveFace* F = Face(); F && Names.IsValidIndex(Index))
						{
							if (Controller.IsValid())
								{
									Controller->BeginWardrobeEdit(TEXT("Outfit Size"));
								}
								F->SetOutfitSize(Names[Index]);
						}
					})
			];
	}
	SizeBox->AddSlot().AutoHeight()[Sizes];
	SizeBox->AddSlot().AutoHeight()
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
			.Text_Lambda([Face]()
				{
					const AMwhLiveFace* F = Face();
					return F && !F->GetOutfitSizeName().IsEmpty() ? FText::Format(LOCTEXT("WornSize", "Worn: {0}"), SizeLabel(F->GetOutfitSizeName()))
						: FText::GetEmpty();
				})
		];
	Box->AddSlot().AutoHeight()[SizeBox];
	return Box;
}

void SMwhCreatorPanel::SetWardrobeSearch(const FString& Text)
{
	WardrobeSearch = Text.TrimStartAndEnd();
	Refresh();
}

void SMwhCreatorPanel::TogglePicked(int32 Section, const FString& Item)
{
	const int32 At = WardrobePicked.IndexOfByPredicate([Section, &Item](const TPair<int32, FString>& P) { return P.Key == Section && P.Value == Item; });
	At != INDEX_NONE ? void(WardrobePicked.RemoveAt(At)) : void(WardrobePicked.Add({ Section, Item }));
}

void SMwhCreatorPanel::WearPicked()
{
	// in the order picked: per slot the last one picked is the one worn
	if (Controller.IsValid())
	{
		for (const TPair<int32, FString>& P : WardrobePicked)
		{
			Controller->WearItem(P.Key == MwhWardrobe::NumGroomSlots ? INDEX_NONE : P.Key, P.Value);
		}
	}
	WardrobePicked.Reset();
}

void SMwhCreatorPanel::TakeOffPicked()
{
	const AMwhLiveFace* F = LiveFace();
	if (F)
	{
		for (const TPair<int32, FString>& P : WardrobePicked)
		{
			const bool bOutfit = P.Key == MwhWardrobe::NumGroomSlots;
			const FString& Worn = bOutfit ? F->GetWardrobe().Outfit.Item : F->GetWardrobe().Groom(EMwhGroomSlot(P.Key)).Item;
			if (!P.Value.IsEmpty() && Worn.Equals(P.Value, ESearchCase::IgnoreCase))
			{
				Controller->WearItem(bOutfit ? INDEX_NONE : P.Key, FString());
			}
		}
	}
	WardrobePicked.Reset();
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildCostume()
{
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	// The Creator's Details tool (SMetaHumanCharacterEditorCostumeToolView): a warning while nothing is worn, then the sections Grooms and Outfit
	// Clothing, one panel to each worn item titled "<name> (<slot>)" with that item's parameters
	auto Face = [this]() { return LiveFace(); };
	const AMwhLiveFace* Current = Face();
	Box->AddSlot().AutoHeight()[WardrobeStatusLine()];
	bool bAnyGroom = false;
	for (int32 Slot = 0; Current && Slot < MwhWardrobe::NumGroomSlots; ++Slot)
	{
		bAnyGroom |= !Current->GetWardrobe().Groom(EMwhGroomSlot(Slot)).Item.IsEmpty();
	}
	bool bAny = false;
	static const TCHAR* SlotLabels[] = { TEXT("Hair"), TEXT("Eyebrows"), TEXT("Eyelashes"), TEXT("Beard"), TEXT("Mustache"), TEXT("Peach Fuzz") };
	// the grooms first (the Creator's "Grooms" section), the outfit last ("Outfit Clothing")
	if (bAnyGroom)
	{
		Box->AddSlot().AutoHeight()[Title(LOCTEXT("CostumeGrooms", "Grooms"))];
	}
	for (int32 Slot = 0; Current && Slot < MwhWardrobe::NumGroomSlots; ++Slot)
	{
		const FMwhWornItem& Worn = Current->GetWardrobe().Groom(EMwhGroomSlot(Slot));
		if (Worn.Item.IsEmpty())
		{
			continue;
		}
		const FMwhGroomItem* Item = Current->GetGroomLibrary() ? Current->GetGroomLibrary()->Find(Worn.Item) : nullptr;
		Box->AddSlot().AutoHeight()[FoldHeader(FText::Format(LOCTEXT("CostumeSlotLabel", "{0} ({1})"),
			FText::FromString(Item && !Item->DisplayName.IsEmpty() ? Item->DisplayName : Worn.Item), FText::FromString(SlotLabels[Slot])), true)];
		Box->AddSlot().AutoHeight()[WornItemControls(Slot)];
		bAny = true;
	}
	if (Current && !Current->GetWardrobe().Outfit.Item.IsEmpty() && !MwhUnderwear::IsSportsSetItem(Current->GetWardrobe().Outfit.Item))
	{
		const UMwhOutfitLibrary* Outfits = Current->GetOutfitLibrary();
		const FString& Worn = Current->GetWardrobe().Outfit.Item;
		const int32 Index = Outfits ? Outfits->IndexOf(Worn) : INDEX_NONE;
		const FString Label = Index != INDEX_NONE && !Outfits->Items[Index].DisplayName.IsEmpty() ? Outfits->Items[Index].DisplayName : Worn;
		Box->AddSlot().AutoHeight()[Title(LOCTEXT("CostumeOutfitClothing", "Outfit Clothing"))];
		Box->AddSlot().AutoHeight()[FoldHeader(FText::Format(LOCTEXT("CostumeSlotLabel", "{0} ({1})"), FText::FromString(Label), LOCTEXT("CostumeOutfitSlot", "Outfit")), true)];
		// a legacy garment's colour looks: the colours the old Creator's characters wore it in, one click each (sixteen places, each showing
		// the worn outfit's look of its number if it has one: the row follows what is worn)
		TSharedRef<SWrapBox> LooksWrap = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(3.0, 3.0));
		auto LookOf = [this](int32 L) -> const FMwhOutfitLook*
		{
			const AMwhLiveFace* F = LiveFace();
			const UMwhOutfit* WornAsset = F ? F->GetWornOutfit() : nullptr;
			return WornAsset && WornAsset->Looks.IsValidIndex(L) ? &WornAsset->Looks[L] : nullptr;
		};
		for (int32 L = 0; L < 16; ++L)
		{
			LooksWrap->AddSlot()
				[
					SNew(SBox).WidthOverride(34.f).HeightOverride(26.f)
					.Visibility_Lambda([LookOf, L]() { return LookOf(L) ? EVisibility::Visible : EVisibility::Collapsed; })
					[
						SNew(SMwhButton).Text(FText::GetEmpty()).MinWidth(30.f)
						.Swatch_Lambda([LookOf, L]() { const FMwhOutfitLook* Look = LookOf(L); return Look && !Look->Values.IsEmpty() ? Look->Values[0].Color : FLinearColor::Gray; })
						.OnClicked_Lambda([this, LookOf, L]()
							{
								const FMwhOutfitLook* Look = LookOf(L);
								if (Look && Controller.IsValid() && Controller->GetFace())
								{
									const FMwhOutfitLook Copy = *Look;
									Controller->BeginWardrobeEdit(TEXT("Outfit Colour Variant"));
									for (const FMwhParamValue& Value : Copy.Values)
									{
										Controller->GetFace()->SetWornParam(INDEX_NONE, Value);
									}
								}
							})
					]
				];
		}
		Box->AddSlot().AutoHeight().Padding(2.f, 2.f)
			[
				SNew(SVerticalBox)
				.Visibility_Lambda([this]() { const AMwhLiveFace* F = LiveFace(); return F && F->GetWornOutfit() && !F->GetWornOutfit()->Looks.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f)
				[
					SNew(STextBlock).Text(LOCTEXT("OutfitLooks", "Colour variants")).Font(MwhUi::Font(9.5f, true)).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
				]
				+ SVerticalBox::Slot().AutoHeight()[LooksWrap]
			];
		Box->AddSlot().AutoHeight()[WornItemControls(INDEX_NONE)];
		bAny = true;
	}
	if (!bAny)
	{
		// (the Creator's warning, SWarningOrErrorBox)
		Box->AddSlot().AutoHeight().Padding(4.f)
			[
				WarningBox(LOCTEXT("CostumeNoItems", "No items available. Please, select items from the Wardrobe to enable Costume editing."))
			];
	}
	// This port's own: the card mode of the grooms (the Creator has it in its viewport), after the Creator's sections
	if (bAnyGroom)
	{
		Box->AddSlot().AutoHeight()[Title(LOCTEXT("CostumeCards", "Preview"))];
		Box->AddSlot().AutoHeight().Padding(0.f, 2.f)
			[
				SNew(SMwhButton).FontSize(9.f)
				.Tip(LOCTEXT("CardsTip", "Draw every groom as hair cards, and the card eyelashes in place of the eyelash groom (the Creator's viewport switch)"))
				.Text_Lambda([Face]()
					{
						const AMwhLiveFace* F = Face();
						return F && F->GetWardrobe().bAlwaysUseHairCards ? LOCTEXT("CardsOn", "Always use hair cards: on") : LOCTEXT("CardsOff", "Always use hair cards: off");
					})
				.Selected_Lambda([Face]() { const AMwhLiveFace* F = Face(); return F && F->GetWardrobe().bAlwaysUseHairCards; })
				.OnClicked_Lambda([Face]() { if (AMwhLiveFace* F = Face()) { F->SetAlwaysUseHairCards(!F->GetWardrobe().bAlwaysUseHairCards); } })
			];
		// (a worn groom without cards: what card mode shows of it)
		Box->AddSlot().AutoHeight().Padding(2.f, 2.f, 2.f, 4.f)
			[
				SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
				.Text_Lambda([Face]() { const AMwhLiveFace* F = Face(); return F ? FText::FromString(F->GetCardModeNote()) : FText::GetEmpty(); })
				.Visibility_Lambda([Face]() { const AMwhLiveFace* F = Face(); return F && !F->GetCardModeNote().IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
			];
	}
	return Box;
}

TSharedRef<SWidget> SMwhCreatorPanel::WornItemControls(int32 Slot)
{
	auto Face = [this]() { return LiveFace(); };
	const AMwhLiveFace* Current = Face();
	const FMwhParamTable* Table = Current ? Current->GetWornParamTable(Slot) : nullptr;
	if (!Table)
	{
		return Hint(LOCTEXT("ItemLoading", "Its parameters appear once it is loaded."));
	}
	auto Get = [Face, Slot](FName Name) { FMwhParamValue V; const AMwhLiveFace* F = Face(); if (F) { F->GetWornParam(Slot, Name, V); } V.Name = Name; return V; };
	// (a change of what is worn, a slider dragged or a colour picked, is a history step: a burst on one item is one)
	auto Set = [this, Face, Slot](const FMwhParamValue& V)
	{
		if (Controller.IsValid())
		{
			Controller->BeginWardrobeEdit(Slot == INDEX_NONE ? TEXT("Outfit Detail") : TEXT("Hair & Grooms Detail"));
		}
		if (AMwhLiveFace* F = Face()) { F->SetWornParam(Slot, V); }
	};
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	TArray<FString> Categories;
	for (const FMwhMaterialParam& P : Table->Params)
	{
		Categories.AddUnique(P.Category);
	}
	for (const FString& Category : Categories)
	{
		if (!Category.IsEmpty() && Category != TEXT("Default"))
		{
			Box->AddSlot().AutoHeight().Padding(2.f, 6.f, 2.f, 2.f)
				[
					SNew(STextBlock).Text(FText::FromString(Category)).Font(MwhUi::Font(9.5f, true)).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
				];
		}
		TArray<FString> PickersShown;
		for (const FMwhMaterialParam& P : Table->Params)
		{
			if (P.Category != Category)
			{
				continue;
			}
			const FName Name = P.Name;
			const FText Label = FText::FromString(FName::NameToDisplayString(Name.ToString(), P.Type == EMwhMaterialParamType::Toggle));
			if (!P.ColorPicker.IsEmpty() && P.ColorPickerChannel != INDEX_NONE)
			{
				// one 2D picker per picker id: its U and V parameters (melanin and redness for hair)
				if (PickersShown.Contains(P.ColorPicker))
				{
					continue;
				}
				PickersShown.Add(P.ColorPicker);
				FName Axis[2] = { NAME_None, NAME_None };
				for (const FMwhMaterialParam& Q : Table->Params)
				{
					if (Q.ColorPicker == P.ColorPicker && (Q.ColorPickerChannel == 0 || Q.ColorPickerChannel == 1))
					{
						Axis[Q.ColorPickerChannel] = Q.Name;
					}
				}
				const UMwhGroomLibrary* Library = Current->GetGroomLibrary();
				const TSoftObjectPtr<UTexture2D> Image = Library ? Library->ColorPickerImages.FindRef(P.ColorPicker) : nullptr;
				const FName U = Axis[0];
				const FName V = Axis[1];
				Box->AddSlot().AutoHeight().Padding(0.f, 4.f, 0.f, 1.f)
					[
						SNew(STextBlock).Text(FText::FromString(P.ColorPicker)).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink))
					];
				Box->AddSlot().AutoHeight().Padding(0.f, 2.f)
					[
						SNew(SMwh2DPicker).Size(FVector2D(260.0, 130.0))
						.Image_Lambda([this, Image]() { return Controller.IsValid() && !Image.IsNull() ? Controller->GetWardrobeImage(Image) : nullptr; })
						.Value_Lambda([Get, U, V]() { return FVector2f(U.IsNone() ? 0.f : Get(U).Scalar, V.IsNone() ? 0.f : Get(V).Scalar); })
						.OnChanged_Lambda([Get, Set, U, V](FVector2f UV)
							{
								if (!U.IsNone()) { FMwhParamValue A = Get(U); A.Scalar = UV.X; Set(A); }
								if (!V.IsNone()) { FMwhParamValue B = Get(V); B.Scalar = UV.Y; Set(B); }
							})
					];
				continue;
			}
			switch (P.Type)
			{
			case EMwhMaterialParamType::Toggle:
				Box->AddSlot().AutoHeight().Padding(0.f, 2.f)
					[
						SNew(SMwhButton).FontSize(9.f)
						.Text_Lambda([Get, Name, Label]() { return FText::Format(LOCTEXT("ParamToggle", "{0}: {1}"), Label, Get(Name).Scalar > 0.5f ? LOCTEXT("POn", "on") : LOCTEXT("POff", "off")); })
						.Selected_Lambda([Get, Name]() { return Get(Name).Scalar > 0.5f; })
						.OnClicked_Lambda([Get, Set, Name]() { FMwhParamValue A = Get(Name); A.Scalar = A.Scalar > 0.5f ? 0.f : 1.f; Set(A); })
					];
				break;
			case EMwhMaterialParamType::Scalar:
				if (Name == TEXT("HighlightsVariation"))
				{
					// the Creator's Costume tool lists the highlight variations by name (EMetaHumanCharacterEditorHighlightsVariation),
					// the value their index
					const TArray<FText> Variations = { LOCTEXT("HlBold", "Bold"), LOCTEXT("HlBlended", "Blended"), LOCTEXT("HlTraditional", "Traditional"),
						LOCTEXT("HlThin", "Thin") };
					TSharedRef<SWrapBox> Row = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(3.0, 3.0));
					for (int32 V = 0; V < Variations.Num(); ++V)
					{
						Row->AddSlot()
							[
								SNew(SMwhButton).Text(Variations[V]).FontSize(9.f)
								.Selected_Lambda([Get, Name, V]() { return FMath::FloorToInt32(Get(Name).Scalar) == V; })
								.OnClicked_Lambda([Get, Set, Name, V]() { FMwhParamValue A = Get(Name); A.Scalar = float(V); Set(A); })
							];
					}
					Box->AddSlot().AutoHeight().Padding(0.f, 4.f, 0.f, 1.f)
						[
							SNew(STextBlock).Text(LOCTEXT("HlVariation", "Variation")).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink))
						];
					Box->AddSlot().AutoHeight().Padding(0.f, 2.f)[Row];
					break;
				}
				Box->AddSlot().AutoHeight().Padding(0.f, 2.f)
					[
						SNew(SMwhSlider).Label(Label).Min(P.Min).Max(P.Max).Decimals(2)
						.Value_Lambda([Get, Name]() { return Get(Name).Scalar; })
						.OnChanged_Lambda([Get, Set, Name](float Value) { FMwhParamValue A = Get(Name); A.Scalar = Value; Set(A); })
					];
				break;
			case EMwhMaterialParamType::Vector:
			{
				// a colour (the dye colours): its block opens the colour picker beside the row (one step of the history per opening), and
				// hue, saturation and value under it for precise values
				auto HSV = [Get, Name]() { return Get(Name).Color.LinearRGBToHSV(); };
				auto SetHSV = [Get, Set, Name](int32 Channel, float Value)
				{
					FMwhParamValue A = Get(Name);
					FLinearColor H = A.Color.LinearRGBToHSV();
					(Channel == 0 ? H.R : Channel == 1 ? H.G : H.B) = Value;
					const float Alpha = A.Color.A;
					A.Color = H.HSVToLinearRGB();
					A.Color.A = Alpha;
					Set(A);
				};
				auto ColorOf = [Get, Name]() { return Get(Name).Color; };
				Box->AddSlot().AutoHeight().Padding(0.f, 4.f, 0.f, 1.f)
					[
						ColorPopup(Label, ColorOf, [Get, Set, Name](FLinearColor C) { FMwhParamValue A = Get(Name); A.Color = C; Set(A); }, FSimpleDelegate(),
							[this, &Label, &ColorOf](TFunction<void()> Toggle)
							{
								return SNew(SHorizontalBox)
									+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
									[
										SNew(STextBlock).Text(Label).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink))
									]
									+ SHorizontalBox::Slot().AutoWidth()
									[
										SNew(SBox).WidthOverride(56.f).HeightOverride(18.f)
										[
											ColorBlock(ColorOf, Toggle, 56.f)
										]
									];
							})
					];
				const FText Channels[3] = { LOCTEXT("PHue", "Hue"), LOCTEXT("PSat", "Saturation"), LOCTEXT("PVal", "Value") };
				for (int32 Channel = 0; Channel < 3; ++Channel)
				{
					Box->AddSlot().AutoHeight()
						[
							SNew(SMwhSlider).Label(Channels[Channel]).Min(0.f).Max(Channel == 0 ? 360.f : 1.f).Decimals(Channel == 0 ? 0 : 2)
							.Value_Lambda([HSV, Channel]() { const FLinearColor H = HSV(); return Channel == 0 ? H.R : Channel == 1 ? H.G : H.B; })
							.OnChanged_Lambda([SetHSV, Channel](float Value) { SetHSV(Channel, Value); })
						];
				}
				break;
			}
			default:
				break;
			}
		}
	}
	return Box;
}

#undef LOCTEXT_NAMESPACE

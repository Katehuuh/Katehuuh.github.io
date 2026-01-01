// The Creator panel's Hair & Clothing tools: the Wardrobe (Selection: what is worn, the sizes) and the Costume (Details: each worn item's parameters)

#include "Engine/Texture2D.h"
#include "HAL/IConsoleManager.h"
#include "MwhColorPicker.h"
#include "MwhPage.h"
#include "SMwhCreatorPanelPrivate.h"
#include "SMwhTileShelf.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Framework/Application/SlateApplication.h"
#include "Layout/WidgetPath.h"

#define LOCTEXT_NAMESPACE "MwhCreatorPanel"

namespace
{
	TAutoConsoleVariable<int32> CVarWardrobeShelves(TEXT("mwh.Wardrobe.Shelves"), 1,
		TEXT("The Wardrobe's sections. 1 (the default): all start open, as the Creator's; a groom section is 320 high at most and scrolls its tiles, and a section's ")
		TEXT("tiles are laid out and their pictures fetched once it comes near the view. 0: only Hair and Outfit Clothing start open, at their full height. ")
		TEXT("Read when the Wardrobe opens."));

	/** An outfit size in words: the outfit's sizes are named after the body shapes they were made for ("bodyShapeA": "Size A") */
	FText SizeLabel(const FString& Name)
	{
		static const FString Prefix = TEXT("bodyShape");
		return Name.StartsWith(Prefix, ESearchCase::IgnoreCase) && Name.Len() > Prefix.Len()
			? FText::Format(LOCTEXT("SizeLetter", "Size {0}"), FText::FromString(Name.RightChop(Prefix.Len())))
			: FText::FromString(FName::NameToDisplayString(Name, false));
	}

	/** What wearing a garment of the kind does to the others (MwhWardrobe::Wear) */
	FText OutfitTileTip(const FString& Kind)
	{
		// (the Creator's tile tip, then what wearing it does here)
		if (Kind == MwhWardrobe::KindOuter)
		{
			return LOCTEXT("OuterTip", "Click to wear it, click again to take it off.\nIt is worn over the rest: over a top, a bottom and shoes, or over an outfit that is a top and a bottom in one.");
		}
		if (Kind == MwhWardrobe::KindTop)
		{
			return LOCTEXT("TopTip", "Click to wear it, click again to take it off.\nA top: it replaces the top worn (or an outfit that is a top and a bottom in one) and keeps the bottom and the shoes.");
		}
		if (Kind == MwhWardrobe::KindBottom)
		{
			return LOCTEXT("BottomTip", "Click to wear it, click again to take it off.\nA bottom: it replaces the bottom worn (or an outfit that is a top and a bottom in one) and keeps the top and the shoes.");
		}
		if (Kind == MwhWardrobe::KindShoes)
		{
			return LOCTEXT("ShoesTip", "Click to wear it, click again to take it off.\nShoes: they replace the shoes worn and keep the rest.");
		}
		return LOCTEXT("FullTip", "Click to wear it, click again to take it off.\nAn outfit, a top and a bottom in one: it replaces the top and the bottom worn and keeps the shoes.");
	}

	/** The Wardrobe's sections by index (the groom slots, the Outfits, the Skeletal Clothing), titled as the Creator's (Editor.ini SlotNameToCategoryNameMap) */
	const TArray<FText>& WardrobeSectionNames()
	{
		static const TArray<FText> Names = { LOCTEXT("SecHair", "Hair (Grooms)"), LOCTEXT("SecEyebrows", "Eyebrows (Grooms)"), LOCTEXT("SecEyelashes", "Eyelashes (Groom)"),
			LOCTEXT("SecBeard", "Beard (Groom)"), LOCTEXT("SecMustache", "Mustache (Groom)"), LOCTEXT("SecPeachfuzz", "Peachfuzz (Groom)"), LOCTEXT("SecOutfits", "Outfit Clothing"),
			LOCTEXT("SecSkeletal", "Skeletal Clothing") };
		return Names;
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
					// what could not be loaded (retried once; what was worn before is back), a full outfit a garment took off, else what is being fetched
					if (!WardrobeNote.IsEmpty() && FPlatformTime::Seconds() < WardrobeNoteUntil && Face->GetWardrobeError().IsEmpty())
					{
						return WardrobeNote;
					}
					if (!Face->GetWardrobeError().IsEmpty())
					{
						return FText::FromString(Face->GetWardrobeError());
					}
					if (Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Failed && Face->GetWardrobe().HasGarment())
					{
						return LOCTEXT("OutfitNoBody", "The outfit needs the body, and the body could not be loaded. Check your connection, then press Retry.");
					}
					// (the viewport's line: the same text, the same half-second threshold)
					if (!Face->IsWardrobeLoading() || Face->GetWardrobeLoadingSeconds() <= 0.5)
					{
						// (hidden from another tool: what is picked or changed here would not show, and nothing would say why)
						const bool bHair = Face->AreGroomsHidden(), bClothes = Face->IsOutfitHidden();
						return bHair && bClothes ? LOCTEXT("HiddenBoth", "The hair and the clothes are hidden. The viewport's first menu shows them again (Show).")
							: bHair ? LOCTEXT("HiddenHair", "The hair is hidden. The viewport's first menu shows it again (Show > Hair).")
							: bClothes ? LOCTEXT("HiddenClothes", "The clothes are hidden. The viewport's first menu shows them again (Show > Clothes).") : FText::GetEmpty();
					}
					return FText::Format(LOCTEXT("WardrobeLoading", "{0}   {1} s"), FText::FromString(Face->GetWardrobeLoadingText()),
						FText::AsNumber(FMath::FloorToInt32(Face->GetWardrobeLoadingSeconds())));
				})
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildWardrobe()
{
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("WardrobeHint", "Click an item to wear it, click it again to take it off: what is worn has the blue border. Ctrl-click marks items (a white line) for the Accessory buttons."))];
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

	// The Creator's sections (its Editor.ini WardrobeSections, in its order) stacked, each a foldout panel of its own, as the Creator's asset views panel makes
	// one tool panel per slot (SMetaHumanCharacterEditorAssetViewsPanel.cpp), titled by the slot's category (Editor.ini SlotNameToCategoryNameMap): its groom
	// slots (indexed by slot: Beard comes before Mustache among the slots), the outfits, and the Skeletal Clothing it has for skeletal meshes of one's own
	const int32 SkeletalSection = MwhWardrobe::NumGroomSlots + 1;
	const TArray<FText>& Sections = WardrobeSectionNames();
	static const int32 SectionOrder[] = { 0, 1, 2, 4, 3, 5, 6, 7 };
	WardrobeFoldIds.Reset();
	for (const FText& Section : Sections)
	{
		WardrobeFoldIds.Add(FoldId(EMwhPanel::Wardrobe, Section.ToString()));
	}
	// (every section starts open; without the shelves the hair's and the outfits' only, once: the visitor's folds stay; a search opens them all while it
	// lasts, FoldSet)
	const bool bShelves = CVarWardrobeShelves.GetValueOnGameThread() != 0;
	if (!bWardrobeFoldsInit)
	{
		bWardrobeFoldsInit = true;
		for (int32 Index = 0; !bShelves && Index < Sections.Num(); ++Index)
		{
			if (Index != 0 && Index != MwhWardrobe::NumGroomSlots)
			{
				Folded.Add(WardrobeFoldIds[Index]);
			}
		}
	}
	WardrobeWidgets.Reset();
	WardrobeLabels.Reset();

	// the picked tiles' actions (the Creator's Wear and Remove on a multi-selection): per slot the last tile picked is worn
	auto IsPicked = [this](int32 Section, const FString& Name)
	{
		return WardrobePicked.ContainsByPredicate([Section, &Name](const TPair<int32, FString>& P) { return P.Key == Section && P.Value == Name; });
	};
	// The Creator's Accessory toolbar (SMetaHumanCharacterEditorWardrobeToolView::CreateWardrobeToolViewToolbarSection, added after the scroll box: a fixed
	// footer): Prepare, Unprepare, Wear, Remove on the selected tiles (those in an open section the search shows), and Accessory Properties (the item asset's
	// own properties, an editor panel: never enabled here). They act on the tiles marked with Ctrl-click (a click wears and lets go of the marks)
	auto Picked = [this, Face](TFunction<bool(int32 Slot, const FString& Item, const AMwhLiveFace& F)> Test)
	{
		const AMwhLiveFace* F = Face();
		return F && ShownPicks().ContainsByPredicate([&Test, F](const TPair<int32, FString>& P)
			{
				return !P.Value.IsEmpty() && Test(P.Key == MwhWardrobe::NumGroomSlots ? INDEX_NONE : P.Key, P.Value, *F);
			});
	};
	auto IsWorn = [](int32 Slot, const FString& Item, const AMwhLiveFace& F)
	{
		return Slot == INDEX_NONE ? F.GetWardrobe().FindOutfit(Item) != nullptr : F.GetWardrobe().Groom(EMwhGroomSlot(Slot)).Item == Item;
	};
	auto AccessoryButton = [this](const FString& Key, const FText& Label, const FText& Tip, TFunction<bool()> CanDo, TFunction<void()> Do)
	{
		TSharedRef<SMwhButton> Button = SNew(SMwhButton).Text(Label).FontSize(9.f).Tip(Tip).MinWidth(120.f)
			.Enabled_Lambda([CanDo]() { return CanDo(); })
			.OnClicked_Lambda([Do]() { Do(); });
		WardrobeWidgets.Add(TEXT("btn|") + Key, Button);
		return Button;
	};
	TSharedRef<SVerticalBox> Accessory = SNew(SVerticalBox);
	Accessory->AddSlot().AutoHeight()
		[
			SNew(SBorder).BorderImage(MwhUi::Solid()).BorderBackgroundColor(FSlateColor(MwhUi::Header)).Padding(FMargin(8.f, 5.f))
			[
				SNew(STextBlock).Text(LOCTEXT("AccessoryTitle", "Accessory")).Font(MwhUi::Font(10.f, true)).ColorAndOpacity(FSlateColor(MwhUi::Ink))
			]
		];
	// (what the buttons act on, as the selected tile may be scrolled out of view)
	Accessory->AddSlot().AutoHeight().Padding(4.f, 3.f, 4.f, 1.f)
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::InkDim)).AutoWrapText(true)
			.Text_Lambda([this]()
				{
					const TArray<TPair<int32, FString>> Picks = ShownPicks();
					if (Picks.IsEmpty())
					{
						return LOCTEXT("SelectedNone", "Marked: nothing. Ctrl-click a tile to mark it for these buttons.");
					}
					FString Names;
					for (const TPair<int32, FString>& P : Picks)
					{
						const FString* Label = WardrobeLabels.Find(FString::Printf(TEXT("%d|%s"), P.Key, *P.Value));
						Names += (Names.IsEmpty() ? TEXT("") : TEXT(", ")) + (P.Value.IsEmpty() ? LOCTEXT("None", "None").ToString() : Label ? *Label : P.Value);
					}
					return FText::Format(LOCTEXT("SelectedItems", "Marked: {0}"), FText::FromString(Names));
				})
		];
	Accessory->AddSlot().AutoHeight().Padding(4.f, 2.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.f).Padding(0.f, 0.f, 3.f, 0.f)
			[
				AccessoryButton(TEXT("Prepare"), LOCTEXT("Prepare", "Prepare"), LOCTEXT("PrepareTip", "Prepare the selected accessories: fetch them now, so that wearing them is quick."),
					[Picked]() { return Picked([](int32 S, const FString& I, const AMwhLiveFace& F)
						{
							// (one whose fetch failed can be tried again)
							const AMwhLiveFace::EItemState State = F.GetItemState(S, I);
							return State == AMwhLiveFace::EItemState::None || State == AMwhLiveFace::EItemState::Failed;
						}); },
					[this]() { PreparePicked(true); })
			]
			+ SHorizontalBox::Slot().FillWidth(1.f)
			[
				AccessoryButton(TEXT("Unprepare"), LOCTEXT("Unprepare", "Unprepare"), LOCTEXT("UnprepareTip", "Unprepare the selected accessories: let go of what was fetched for them (not of what is worn)."),
					[Picked, IsWorn]() { return Picked([IsWorn](int32 S, const FString& I, const AMwhLiveFace& F) { return F.IsItemPrepared(S, I) && !IsWorn(S, I, F); }); },
					[this]() { PreparePicked(false); })
			]
		];
	Accessory->AddSlot().AutoHeight().Padding(4.f, 2.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.f).Padding(0.f, 0.f, 3.f, 0.f)
			[
				AccessoryButton(TEXT("Wear"), LOCTEXT("Wear", "Wear"), LOCTEXT("WearTip", "Wear the selected accessories (per slot the last one selected)."),
					[Picked, IsWorn]() { return Picked([IsWorn](int32 S, const FString& I, const AMwhLiveFace& F) { return !IsWorn(S, I, F); }); },
					[this]() { WearPicked(); })
			]
			+ SHorizontalBox::Slot().FillWidth(1.f)
			[
				AccessoryButton(TEXT("Remove"), LOCTEXT("Remove", "Remove"), LOCTEXT("RemoveTip", "Remove the selected accessories from the MetaHuman."),
					[Picked, IsWorn]() { return Picked(IsWorn); },
					[this]() { TakeOffPicked(); })
			]
		];
	Accessory->AddSlot().AutoHeight().Padding(4.f, 2.f, 4.f, 6.f)
		[
			SNew(SMwhButton).Text(LOCTEXT("AccessoryProperties", "Accessory Properties")).FontSize(9.f).Enabled(false)
			.Tip(LOCTEXT("AccessoryPropertiesTip", "The Creator opens the item asset's own properties here, an editor panel; the browser version has none. Each worn item's settings are under Details."))
		];
	PanelFooter = SNew(SBorder).BorderImage(MwhUi::Solid()).BorderBackgroundColor(FSlateColor(MwhUi::Panel)).Padding(FMargin(0.f, 6.f, 0.f, 0.f))[Accessory];

	// what the search looks through: each tile's name and label; a legacy preset's outfit by the presets that wore it and its garments
	using FSearchable = TArray<TPair<FString, FString>>;
	auto Matches = [this](const FSearchable& Items)
	{
		return Items.ContainsByPredicate([this](const TPair<FString, FString>& T) { return T.Key.Contains(WardrobeSearch) || T.Value.Contains(WardrobeSearch); });
	};
	const TSharedRef<FSearchable> SearchedAll = MakeShared<FSearchable>();
	auto PresetOutfitWords = [Outfits](const FMwhPresetOutfit& Outfit)
	{
		// (who wore it, and its garments)
		TPair<FString, FString> Words;
		for (int32 P = 0; P < Outfit.Presets.Num(); ++P)
		{
			Words.Key += (P == 0 ? TEXT("") : P + 1 == Outfit.Presets.Num() ? TEXT(" and ") : TEXT(", ")) + Outfit.Presets[P];
		}
		for (const FMwhWornItem& Part : Outfit.Parts)
		{
			Words.Value += (Words.Value.IsEmpty() ? TEXT("") : TEXT(", ")) + MwhWardrobe::OutfitLabel(Outfits, Part.Item);
		}
		return Words;
	};

	// a search that matches nothing says so (never an empty panel)
	Box->AddSlot().AutoHeight().Padding(2.f, 4.f)
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
			.Visibility_Lambda([this, Matches, SearchedAll]() { return WardrobeSearch.IsEmpty() || Matches(*SearchedAll) ? EVisibility::Collapsed : EVisibility::Visible; })
			.Text_Lambda([this]() { return FText::Format(LOCTEXT("NoMatch", "Nothing in hair and clothing is called \"{0}\"."), FText::FromString(WardrobeSearch)); })
		];

	// each section: its header, its tiles ("None" first; the Outfits grouped by what they cover: Underwear, Outfits, Tops, Bottoms, Shoes, the old web
	// Creator's grouping; the Creator's own Outfit Clothing is one list by name, which with one garment needs no groups), by name within a group, in a
	// grid of three across (the video's 3-column grid; the Creator's 128 px tiles do not fit three across in this panel: 96 with an 88 picture), and the
	// Creator's drop zone
	struct FTile { FString Name; FText Label; TSoftObjectPtr<UTexture2D> Image; FText Heading; };
	constexpr float TileWidth = 96.f;
	auto DropZone = [this]()
	{
		// (the Creator's drop zone under each section's tiles; nothing can be dropped here)
		return SNew(SBorder).BorderImage(MwhUi::Rounded()).BorderBackgroundColor(FSlateColor(MwhUi::Header)).Padding(FMargin(8.f, 8.f))
			.Visibility_Lambda([this]() { return WardrobeSearch.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
			[
				SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).Justification(ETextJustify::Center).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
				.Text(LOCTEXT("DropZone", "Drag a Folder or compatible Asset here.\n(Not in the browser version: items of your own cannot be added.)"))
			];
	};
	for (const int32 S : SectionOrder)
	{
		TArray<FTile> Tiles;
		if (S <= MwhWardrobe::NumGroomSlots)
		{
			Tiles.Add({ FString(), LOCTEXT("None", "None"), nullptr, FText() });
		}
		if (S == MwhWardrobe::NumGroomSlots)
		{
			struct FOutfitTile { FString Kind; FTile Tile; };
			TArray<FOutfitTile> Items;
			// the Sports Set: the sports bra and briefs a character without clothes of its own wears by default (no garment: its print on
			// the skin, under the clothes); None is the bare skin
			Items.Add({ MwhWardrobe::KindUnderwear, { MwhUnderwear::SportsSetItem(), FText::FromString(MwhUnderwear::SportsSetLabel()),
				TSoftObjectPtr<UTexture2D>(FSoftObjectPath(TEXT("/Game/MetaWebHuman/Wardrobe/Tiles/T_Tile_Underwear_SportsSet.T_Tile_Underwear_SportsSet"))), FText() } });
			for (const FMwhOutfitItem& Item : Outfits ? Outfits->Items : TArray<FMwhOutfitItem>())
			{
				// (the garments a legacy preset wears as one mesh are that preset's, not tiles)
				if (Item.Source == TEXT("Legacy look"))
				{
					continue;
				}
				// (an outfit the Creator gives no picture has the game's own: Tools/editor/wardrobe_tiles.py renders it on the default body)
				const FString Tile = FString::Printf(TEXT("/Game/MetaWebHuman/Wardrobe/Tiles/T_Tile_%s.T_Tile_%s"), *Item.Name, *Item.Name);
				Items.Add({ MwhWardrobe::KindOf(Outfits, Item.Name), { Item.Name, FText::FromString(MwhWardrobe::OutfitLabel(Outfits, Item.Name)),
					Item.Thumbnail.IsNull() ? TSoftObjectPtr<UTexture2D>(FSoftObjectPath(Tile)) : Item.Thumbnail, FText() } });
			}
			Items.StableSort([](const FOutfitTile& A, const FOutfitTile& B)
				{
					const int32 KA = MwhWardrobe::KindOrder(A.Kind), KB = MwhWardrobe::KindOrder(B.Kind);
					return KA != KB ? KA < KB : A.Tile.Label.CompareTo(B.Tile.Label) < 0;
				});
			FString Group;
			for (const FOutfitTile& Item : Items)
			{
				if (Item.Kind != Group)
				{
					Group = Item.Kind;
					const FText Heading = Group == MwhWardrobe::KindUnderwear ? LOCTEXT("GroupUnderwear", "Underwear: worn under the clothes")
						: Group == MwhWardrobe::KindFull ? LOCTEXT("GroupFull", "Outfits: a top and a bottom in one")
						: Group == MwhWardrobe::KindOuter ? LOCTEXT("GroupOuter", "Coats: worn over the rest")
						: Group == MwhWardrobe::KindTop ? LOCTEXT("GroupTops", "Tops")
						: Group == MwhWardrobe::KindBottom ? LOCTEXT("GroupBottoms", "Bottoms")
						: Group == MwhWardrobe::KindShoes ? LOCTEXT("GroupShoes", "Shoes") : FText::FromString(Group);
					Tiles.Add({ FString(), FText(), nullptr, Heading });
				}
				Tiles.Add(Item.Tile);
			}
		}
		else if (S < MwhWardrobe::NumGroomSlots && Grooms)
		{
			for (const FMwhGroomItem& Item : Grooms->Items)
			{
				if (int32(Item.Slot) == S)
				{
					Tiles.Add({ Item.Name, FText::FromString(Item.DisplayName.IsEmpty() ? Item.Name : Item.DisplayName), Item.Thumbnail });
				}
			}
		}
		// (the section's names and labels, for the search: its header shows while one of them, or of the preset outfits under the Outfits, matches)
		FSearchable Searchable;
		for (const FTile& Tile : Tiles)
		{
			if (Tile.Heading.IsEmpty())
			{
				WardrobeLabels.Add(FString::Printf(TEXT("%d|%s"), S, *Tile.Name), Tile.Label.ToString());
				if (!Tile.Name.IsEmpty())
				{
					Searchable.Add({ Tile.Name, Tile.Label.ToString() });
				}
			}
		}
		FSearchable PresetSearchable;
		if (S == MwhWardrobe::NumGroomSlots && Outfits)
		{
			for (const FMwhPresetOutfit& Outfit : Outfits->PresetOutfits)
			{
				PresetSearchable.Add(PresetOutfitWords(Outfit));
			}
		}
		SearchedAll->Append(Searchable);
		SearchedAll->Append(PresetSearchable);
		TSharedRef<SWidget> Header = FoldHeader(Sections[S], false);
		Header->SetVisibility(MakeAttributeLambda([this, Searchable, PresetSearchable, Matches]()
			{
				return WardrobeSearch.IsEmpty() || Matches(Searchable) || Matches(PresetSearchable) ? EVisibility::Visible : EVisibility::Collapsed;
			}));
		WardrobeWidgets.Add(FString::Printf(TEXT("hdr|%d"), S), Header);
		Box->AddSlot().AutoHeight()[Header];

		if (S == MwhWardrobe::NumGroomSlots)
		{
			// how the Outfits are worn together (MwhWardrobe::Wear), and what is worn now
			Box->AddSlot().AutoHeight().Padding(2.f, 4.f, 2.f, 4.f)
				[
					SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
					.Visibility_Lambda([this]() { return WardrobeSearch.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
					.Text_Lambda([Face, Outfits]()
						{
							FString Worn;
							if (const AMwhLiveFace* F = Face())
							{
								for (const FMwhWornItem& W : F->GetWardrobe().Outfits)
								{
									Worn += (Worn.IsEmpty() ? TEXT("") : TEXT(", ")) + MwhWardrobe::OutfitLabel(Outfits, W.Item);
								}
							}
							return FText::Format(LOCTEXT("OutfitsRule", "A top, a bottom and shoes are worn together, one of each: a garment replaces the one of its kind and keeps the others; an outfit is a top and a bottom in one, and a dress and a skirt take each other's place. Click a worn item, or Remove, to take it off; None takes everything off, the Sports Set too, which comes back under the next garment.\nWorn: {0}"),
								Worn.IsEmpty() ? LOCTEXT("WornNothing", "nothing (the bare skin)") : FText::FromString(Worn));
						})
				];
			// a Legacy preset's clothes are one set (its top, bottom and shoes as one mesh), which no tile of the grid is: say that it is worn and what a
			// pick does to it (a garment replaces the whole set; None takes it off)
			Box->AddSlot().AutoHeight().Padding(2.f, 2.f, 2.f, 6.f)
				[
					SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::Accent))
					.Visibility_Lambda([this, Face, Outfits]()
						{
							const AMwhLiveFace* F = Face();
							if (!WardrobeSearch.IsEmpty() || !F || !Outfits)
							{
								return EVisibility::Collapsed;
							}
							const int32 Worn = Outfits->IndexOf(F->GetLayerItem(MwhWardrobe::LayerTop));
							return Worn != INDEX_NONE && Outfits->Items[Worn].Source == TEXT("Legacy look") ? EVisibility::Visible : EVisibility::Collapsed;
						})
					.Text(LOCTEXT("WornSet", "Worn: the clothes of the Legacy preset, its top, bottom and shoes as one set. Picking a garment below takes the whole set off and puts that garment on; None takes the set off."))
				];
		}

		// the tiles in wrap boxes one under another: a group's heading on a line of its own, its tiles in a wrap box of their own under it
		// (gone while a search shows none of them: a wrap box without a tile still has its slot's padding, a grey strip)
		TSharedRef<SVerticalBox> GridColumn = SNew(SVerticalBox)
			.Visibility_Lambda([this, Searchable, Matches]() { return WardrobeSearch.IsEmpty() || Matches(Searchable) ? EVisibility::Visible : EVisibility::Collapsed; });
		TSharedRef<SWrapBox> Grid = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4.0, 4.0));
		GridColumn->AddSlot().AutoHeight().Padding(0.f, 4.f, 0.f, 0.f)[Grid];
		for (int32 TileIndex = 0; TileIndex < Tiles.Num(); ++TileIndex)
		{
			const FTile& Tile = Tiles[TileIndex];
			if (!Tile.Heading.IsEmpty())
			{
				// (with a search, while something under it matches)
				FSearchable Under;
				for (int32 T = TileIndex + 1; T < Tiles.Num() && Tiles[T].Heading.IsEmpty(); ++T)
				{
					Under.Add({ Tiles[T].Name, Tiles[T].Label.ToString() });
				}
				GridColumn->AddSlot().AutoHeight().Padding(FMargin(2.f, 8.f, 2.f, 3.f))
					[
						SNew(STextBlock).Text(Tile.Heading).Font(MwhUi::Font(9.5f, true)).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
						.Visibility_Lambda([this, Under, Matches]() { return WardrobeSearch.IsEmpty() || Matches(Under) ? EVisibility::Visible : EVisibility::Collapsed; })
					];
				Grid = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4.0, 4.0));
				GridColumn->AddSlot().AutoHeight()[Grid];
				continue;
			}
			const int32 Section = S;
			const FString Name = Tile.Name;
			const FString Label = Tile.Label.ToString();
			const TSoftObjectPtr<UTexture2D> Image = Tile.Image;
			const int32 Slot = Section == MwhWardrobe::NumGroomSlots ? INDEX_NONE : Section;
			// every tile has its picture's place: None a cross, a picture still loading dots, one that could not load the section
			const FText Section_ = Sections[Section];
			// (the tooltip layer's, not the engine's ToolTipText: that one is a window of its own, which a page does not have)
			const FText TileTip = Name == MwhUnderwear::SportsSetItem() ? LOCTEXT("SportsSetTip", "The sports bra and briefs, which a character without clothes of its own wears by default, under the clothes. Click it to take it off; None is the bare skin.")
				: Name.IsEmpty() && Section == MwhWardrobe::NumGroomSlots ? LOCTEXT("OutfitNoneTip", "No clothes and no Sports Set: the bare skin, where the bounce of the breasts and the belly shows best.")
				: Section == MwhWardrobe::NumGroomSlots ? OutfitTileTip(MwhWardrobe::KindOf(Outfits, Name))
				: Name.IsEmpty() ? LOCTEXT("GroomNoneTip", "Click to take off what is worn from this section.")
				: LOCTEXT("GroomTip", "Click to wear it, click again to take it off.");
			TSharedRef<SMwhButton> Button = SNew(SMwhButton).Text(Tile.Label).Tip(TileTip)
				.FontSize(8.5f).ImageSize(FVector2D(TileWidth - 8.0, TileWidth - 8.0)).MinWidth(TileWidth)
				.Image_Lambda([this, Image]() { return Controller.IsValid() && !Image.IsNull() ? Controller->GetWardrobeImage(Image) : nullptr; })
				.ImageCaption_Lambda([this, Image, Name, Section_]()
					{
						return Name.IsEmpty() ? FText::FromString(TEXT("×"))
							: Image.IsNull() || (Controller.IsValid() && Controller->IsWardrobeImageFailed(Image)) ? Section_ : FText::FromString(TEXT("…"));
					})
				// the Creator's tile states: being fetched, failed
				.BadgeIcon_Lambda([Face, Slot, Name]() -> FString
					{
						// the Creator's state icons (SMetaHumanCharacterAssetViewItem): being fetched (the cog it shows for an item that needs preparing) and
						// failed (the amber warning). Its worn icon (the garment) and its fetched one (a tick) are not shown: a worn tile is the selected one
						// here, its blue border says it, and a tick on a tile just taken off would read as still selected
						const AMwhLiveFace* F = Face();
						switch (F ? F->GetItemState(Slot, Name) : AMwhLiveFace::EItemState::None)
						{
						case AMwhLiveFace::EItemState::Worn: return FString();
						case AMwhLiveFace::EItemState::Loading: return TEXT("Icons/ContentDirty");
						case AMwhLiveFace::EItemState::Fetched: return FString();
						case AMwhLiveFace::EItemState::Failed: return TEXT("Icons/ContentAvailable");
						default: return FString();
						}
					})
				// what is worn shows selected, the blue border, every worn item at once (and None while nothing is worn in its section), so no
				// Worn badge is needed; the Creator keeps a selection apart from what is worn.
				// A tile Ctrl-clicked for the Accessory buttons has a thin white line inside the border instead (worn or not)
				.Selected_Lambda([Face, Section, Name]()
					{
						const AMwhLiveFace* F = Face();
						if (!F)
						{
							return false;
						}
						const FMwhWardrobeSettings& W = F->GetWardrobe();
						return Section == MwhWardrobe::NumGroomSlots ? (Name.IsEmpty() ? W.Outfits.IsEmpty() : W.FindOutfit(Name) != nullptr)
							: W.Groom(EMwhGroomSlot(Section)).Item == Name;
					})
				.Marked_Lambda([IsPicked, Section, Name]() { return IsPicked(Section, Name); })
				// a click wears the item or takes it off (with the Creator's double click a single click would seem to do nothing) and lets go
				// of the Ctrl-click marks; Ctrl-click marks the tile for the Accessory buttons (or unmarks it). The double click stays bound and does
				// nothing, so its second press is not a second click: a quick double click wears once instead of wearing and taking off again
				.OnClicked_Lambda([this, Section, Name]()
					{
						WardrobePicked.Reset();
						WearTile(Section, Name);
					})
				.OnModifiedClicked_Lambda([this, Section, Name]() { TogglePicked(Section, Name); })
				.OnDoubleClicked_Lambda([]() {});
			WardrobeWidgets.Add(FString::Printf(TEXT("tile|%d|%s"), Section, Name.IsEmpty() ? TEXT("none") : *Name), Button);
			Grid->AddSlot()
				[
					// (every tile is one width, so a long name wraps instead of leaving holes in the grid)
					SNew(SBox).WidthOverride(TileWidth)
					.Visibility_Lambda([this, Name, Label]()
						{
							if (WardrobeSearch.IsEmpty())
							{
								return EVisibility::Visible;
							}
							return !Name.IsEmpty() && (Label.Contains(WardrobeSearch) || Name.Contains(WardrobeSearch)) ? EVisibility::Visible : EVisibility::Collapsed;
						})
					[
						Button
					]
				];
		}
		const bool bGroomShelf = bShelves && S < MwhWardrobe::NumGroomSlots;
		if (bGroomShelf)
		{
			GridColumn->AddSlot().AutoHeight().Padding(2.f, 8.f, 2.f, 6.f)[DropZone()];
		}
		if (bShelves && S <= MwhWardrobe::NumGroomSlots)
		{
			// (320: SMetaHumanCharacterEditorAssetsView's MaxHeight. The outfits keep their full height: they are the last tiles, in groups with headings)
			constexpr float ShelfHeight = 320.f;
			TSharedPtr<FMwhShelfMemory>& Memory = WardrobeShelves.FindOrAdd(S);
			if (!Memory.IsValid())
			{
				// (a guess until it is first laid out: three tiles across, a name on one or two lines under each picture)
				int32 Lines = 0, InLine = 0;
				for (const FTile& Tile : Tiles)
				{
					const bool bHeading = !Tile.Heading.IsEmpty();
					Lines += bHeading || InLine == 0 ? 1 : 0;
					InLine = bHeading ? 0 : (InLine + 1) % 3;
				}
				Memory = MakeShared<FMwhShelfMemory>();
				// (the first two are in view when the tool opens for the first time)
				Memory->bNear = S == SectionOrder[0] || S == SectionOrder[1];
				Memory->Height = float(Lines) * (TileWidth + 28.f);
				Memory->Height = bGroomShelf ? FMath::Min(Memory->Height + 70.f, ShelfHeight) : Memory->Height;
			}
			TSharedRef<SMwhTileShelf> Shelf = SNew(SMwhTileShelf).MaxHeight(bGroomShelf ? ShelfHeight : 0.f).Memory(Memory)
				.Filtered_Lambda([this]() { return !WardrobeSearch.IsEmpty(); })
				[
					GridColumn
				];
			if (bGroomShelf)
			{
				WardrobeWidgets.Add(FString::Printf(TEXT("shelf|%d"), S), Shelf);
			}
			Box->AddSlot().AutoHeight()[Shelf];
		}
		else
		{
			Box->AddSlot().AutoHeight()[GridColumn];
		}
		if (S == MwhWardrobe::NumGroomSlots && Outfits && !Outfits->PresetOutfits.IsEmpty())
		{
			// the clothes the old web Creator's presets wore, in their colours (since cycle 7: before that they could not be picked for
			// another character): a tile per outfit puts its top, bottom and shoes on, each in place of the one of its kind, as the garments above are worn;
			// a group closed until opened, as the Presets' Legacy group (its pictures load when it opens)
			const int32 NumOutfits = Outfits->PresetOutfits.Num();
			TSharedRef<SMwhButton> GroupHeader = SNew(SMwhButton).FontSize(10.f).MinWidth(90.f)
					.Visibility_Lambda([this]() { return WardrobeSearch.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
					.Text_Lambda([this, NumOutfits]() { return FText::Format(LOCTEXT("PresetOutfitsHeader", "{0}  Legacy preset outfits ({1})"), bPresetOutfitsOpen ? FText::FromString(TEXT("v")) : FText::FromString(TEXT(">")), FText::AsNumber(NumOutfits)); })
					.Selected_Lambda([this]() { return bPresetOutfitsOpen; })
					.Tip(LOCTEXT("PresetOutfitsHeaderTip", "The clothes the old web Creator's presets wore, in their colours: show or hide them"))
					.OnClicked_Lambda([this]() { bPresetOutfitsOpen = !bPresetOutfitsOpen; });
			WardrobeWidgets.Add(TEXT("hdr|presetoutfits"), GroupHeader);
			Box->AddSlot().AutoHeight().Padding(0.f, 8.f, 0.f, 4.f)[GroupHeader];
			TSharedRef<SWrapBox> OutfitGrid = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4.0, 4.0));
			for (int32 OutfitIndex = 0; OutfitIndex < NumOutfits; ++OutfitIndex)
			{
				const FMwhPresetOutfit& Outfit = Outfits->PresetOutfits[OutfitIndex];
				const FString Name = Outfit.Name;
				const TArray<FMwhWornItem> Parts = Outfit.Parts;
				const TSoftObjectPtr<UTexture2D> Image = Outfit.Thumbnail;
				const TPair<FString, FString>& Words = PresetSearchable[OutfitIndex];
				const FText Label = Outfit.Presets.Num() > 1 ? FText::Format(LOCTEXT("PresetOutfitMore", "{0} (+{1})"), FText::FromString(Name), FText::AsNumber(Outfit.Presets.Num() - 1))
					: FText::FromString(Name);
				TSharedRef<SMwhButton> Button = SNew(SMwhButton).Text(Label)
					.Tip(FText::Format(LOCTEXT("PresetOutfitTip", "Worn by {0} in the old web Creator: {1}. A click puts them on in these colours, in place of the garments worn; a click again takes them off. Their colours can be changed under Details."),
						FText::FromString(Words.Key), FText::FromString(Words.Value)))
					.FontSize(8.5f).ImageSize(FVector2D(TileWidth - 8.0, TileWidth - 8.0)).MinWidth(TileWidth)
					.Image_Lambda([this, Image]() { return Controller.IsValid() && !Image.IsNull() ? Controller->GetWardrobeImage(Image) : nullptr; })
					.ImageCaption_Lambda([this, Image]()
						{
							return Image.IsNull() || (Controller.IsValid() && Controller->IsWardrobeImageFailed(Image)) ? LOCTEXT("PresetOutfitCaption", "Outfit") : FText::FromString(TEXT("…"));
						})
					.BadgeIcon_Lambda([Face, Parts]() -> FString
						{
							// (being fetched while any of its garments is; failed if one failed)
							const AMwhLiveFace* F = Face();
							FString Icon;
							for (const FMwhWornItem& Part : Parts)
							{
								const AMwhLiveFace::EItemState State = F ? F->GetItemState(INDEX_NONE, Part.Item) : AMwhLiveFace::EItemState::None;
								Icon = State == AMwhLiveFace::EItemState::Failed ? FString(TEXT("Icons/ContentAvailable"))
									: State == AMwhLiveFace::EItemState::Loading && Icon.IsEmpty() ? FString(TEXT("Icons/ContentDirty")) : Icon;
							}
							return Icon;
						})
					// (selected while every garment of it is worn in its colours; by its place in the library, asked for every frame: a look by name goes
					// through every preset's)
					.Selected_Lambda([Face, Outfits, OutfitIndex]()
						{
							const AMwhLiveFace* F = Face();
							return F && Outfits->PresetOutfits.IsValidIndex(OutfitIndex) && MwhWardrobe::IsPresetOutfitWorn(F->GetWardrobe(), Outfits, Outfits->PresetOutfits[OutfitIndex]);
						})
					.OnClicked_Lambda([this, Name]()
						{
							WardrobePicked.Reset();
							if (Controller.IsValid())
							{
								WardrobeSection = MwhWardrobe::NumGroomSlots;
								Controller->ShowWornPlace(MwhWardrobe::KindFull);
								Controller->WearPresetOutfit(Name);
							}
						})
					.OnDoubleClicked_Lambda([]() {});
				WardrobeWidgets.Add(FString::Printf(TEXT("tile|%d|preset:%s"), S, *Name.Replace(TEXT(" "), TEXT("_"))), Button);
				OutfitGrid->AddSlot()
					[
						SNew(SBox).WidthOverride(TileWidth)
						.Visibility_Lambda([this, Words]() { return WardrobeSearch.IsEmpty() || Words.Key.Contains(WardrobeSearch) || Words.Value.Contains(WardrobeSearch) ? EVisibility::Visible : EVisibility::Collapsed; })
						[
							Button
						]
					];
			}
			Box->AddSlot().AutoHeight()
				[
					SNew(SBox).Visibility_Lambda([this, PresetSearchable, Matches]()
						{
							return (WardrobeSearch.IsEmpty() ? bPresetOutfitsOpen : Matches(PresetSearchable)) ? EVisibility::Visible : EVisibility::Collapsed;
						})
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot().AutoHeight()[Hint(LOCTEXT("PresetOutfitsHint", "The clothes the old web Creator's presets wore, in their colours: a top, a bottom and shoes of the garments above. A click puts all three on; each can then be changed alone."))]
						+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f, 0.f, 4.f)[OutfitGrid]
					]
				];
		}
		if (S == SkeletalSection)
		{
			// Skeletal Clothing: the Creator's section for skeletal meshes of one's own, which a browser cannot import
			Box->AddSlot().AutoHeight().Padding(2.f, 6.f)
				[
					SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
					.Visibility_Lambda([this]() { return WardrobeSearch.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
					.Text(LOCTEXT("SkeletalEmpty", "No items. In the Creator this section takes skeletal meshes of your own (a garment, an accessory) that are worn without resizing; the browser version has no way to bring your own items in."))
				];
		}
		if (!bGroomShelf)
		{
			Box->AddSlot().AutoHeight().Padding(2.f, 8.f, 2.f, 6.f)[DropZone()];
		}
	}

	return Box;
}

TSharedRef<SWidget> SMwhCreatorPanel::OutfitSizeRow(int32 Layer)
{
	// The Creator picks the size for the body; the item's Source Size Override sets another (in the Costume tool, under the garment: Docs/CREATOR_FEATURES.md WD-12)
	auto Face = [this]() { return LiveFace(); };
	auto SizeNames = [Face, Layer]()
	{
		TArray<FString> Names = { FString() };
		if (const AMwhLiveFace* F = Face())
		{
			Names.Append(F->GetOutfitSizeNames(Layer));
		}
		return Names;
	};
	auto WornItem = [Face, Layer]() { const AMwhLiveFace* F = Face(); return F ? F->GetLayerItem(Layer) : FString(); };
	TSharedRef<SVerticalBox> LayerBox = SNew(SVerticalBox)
		.Visibility_Lambda([SizeNames]() { return SizeNames().Num() > 1 ? EVisibility::Visible : EVisibility::Collapsed; });
	LayerBox->AddSlot().AutoHeight().Padding(2.f, 4.f, 2.f, 2.f)
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink)).AutoWrapText(true)
			.ToolTipText(LOCTEXT("OutfitSizeTip", "Auto: the size whose source body is closest to this body, then fitted to it. A size picked here is fitted to this body too."))
			.Text_Lambda([Face, Layer, WornItem]()
				{
					const AMwhLiveFace* F = Face();
					const FString Size = F ? F->GetOutfitSizeName(Layer) : FString();
					const FMwhWornItem* W = F ? F->GetWardrobe().FindOutfit(WornItem()) : nullptr;
					return Size.IsEmpty() ? LOCTEXT("OutfitSizeTitle", "Size")
						: FText::Format(W && W->Size.IsEmpty() ? LOCTEXT("OutfitSizeAuto", "Size: {0} (Auto)") : LOCTEXT("OutfitSizeWorn", "Size: {0}"), SizeLabel(Size));
				})
		];
	TSharedRef<SWrapBox> Sizes = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(3.0, 3.0));
	constexpr int32 MaxSizes = 14;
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
				.Selected_Lambda([Face, SizeNames, Index, WornItem]()
					{
						const AMwhLiveFace* F = Face();
						const TArray<FString> Names = SizeNames();
						const FMwhWornItem* W = F ? F->GetWardrobe().FindOutfit(WornItem()) : nullptr;
						return W && Names.IsValidIndex(Index) && W->Size == Names[Index];
					})
				.OnClicked_Lambda([this, Face, SizeNames, Index, WornItem]()
					{
						const TArray<FString> Names = SizeNames();
						if (AMwhLiveFace* F = Face(); F && Names.IsValidIndex(Index))
						{
							if (Controller.IsValid())
							{
								// (by the garment: two garments' sizes changed one after the other are two steps)
								Controller->BeginWardrobeEdit(MwhWardrobe::OutfitLabel(F->GetOutfitLibrary(), WornItem()) + TEXT(" Size"));
							}
							F->SetOutfitSize(Names[Index], WornItem());
						}
					})
			];
	}
	LayerBox->AddSlot().AutoHeight()[Sizes];
	return LayerBox;
}

void SMwhCreatorPanel::WearTile(int32 Section, const FString& Name)
{
	const AMwhLiveFace* F = LiveFace();
	if (!Controller.IsValid() || !F)
	{
		return;
	}
	const int32 Slot = Section == MwhWardrobe::NumGroomSlots ? INDEX_NONE : Section;
	WardrobeSection = Section;
	Controller->ShowWornPlace(Slot == INDEX_NONE ? MwhWardrobe::KindOf(F->GetOutfitLibrary(), Name) : FString(), /*bNone*/ Name.IsEmpty());
	// (a top or a bottom over an outfit that is both in one takes that outfit off: said for a while, the Default Garment is not a top of its own)
	if (Slot == INDEX_NONE && !Name.IsEmpty() && !F->GetWardrobe().FindOutfit(Name))
	{
		const UMwhOutfitLibrary* Outfits = F->GetOutfitLibrary();
		const FString Kind = MwhWardrobe::KindOf(Outfits, Name);
		for (const FMwhWornItem& W : F->GetWardrobe().Outfits)
		{
			if ((Kind == MwhWardrobe::KindTop || Kind == MwhWardrobe::KindBottom) && MwhWardrobe::KindOf(Outfits, W.Item) == MwhWardrobe::KindFull)
			{
				WardrobeNote = FText::Format(LOCTEXT("FullReplaced", "{0} came off: it is a top and a bottom in one, and {1} takes the place of one of them."),
					FText::FromString(MwhWardrobe::OutfitLabel(Outfits, W.Item)), FText::FromString(MwhWardrobe::OutfitLabel(Outfits, Name)));
				WardrobeNoteUntil = FPlatformTime::Seconds() + 10.0;
			}
		}
	}
	// (an outfit item worn already is taken off: the Creator's Toggle on its Outfits slot; a groom worn already too)
	if (Slot != INDEX_NONE && !Name.IsEmpty() && F->GetWardrobe().Groom(EMwhGroomSlot(Slot)).Item == Name)
	{
		Controller->WearItem(Slot, FString());
		return;
	}
	Controller->WearItem(Slot, Name, /*bToggle*/ Slot == INDEX_NONE);
}

void SMwhCreatorPanel::PreparePicked(bool bPrepare)
{
	AMwhLiveFace* F = Controller.IsValid() ? Controller->GetFace() : nullptr;
	if (!F)
	{
		return;
	}
	for (const TPair<int32, FString>& P : ShownPicks())
	{
		const int32 Slot = P.Key == MwhWardrobe::NumGroomSlots ? INDEX_NONE : P.Key;
		bPrepare ? F->PrepareItem(Slot, P.Value) : F->UnprepareItem(Slot, P.Value);
	}
}

void SMwhCreatorPanel::SetWardrobeSearch(const FString& Text)
{
	// (the search box shows the text; the sections it opens are FoldSet's, as for a text typed there)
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
	// in the order picked: per slot the last one picked is the one worn (the selection stays, as the Creator's)
	const AMwhLiveFace* F = LiveFace();
	if (!F)
	{
		return;
	}
	const TArray<TPair<int32, FString>> Picks = ShownPicks();
	for (int32 Index = 0; Index < Picks.Num(); ++Index)
	{
		const TPair<int32, FString>& P = Picks[Index];
		if (P.Key == MwhWardrobe::NumGroomSlots)
		{
			// (worn already: WearTile would take it off, as a click on its tile does)
			if (F->GetWardrobe().FindOutfit(P.Value))
			{
				continue;
			}
		}
		else
		{
			// (a hair or a beard worn already stays on too, and one that a later pick of its slot replaces is not put on first)
			bool bLater = false;
			for (int32 Next = Index + 1; Next < Picks.Num(); ++Next)
			{
				bLater |= Picks[Next].Key == P.Key;
			}
			if (bLater || F->GetWardrobe().Groom(EMwhGroomSlot(P.Key)).Item == P.Value)
			{
				continue;
			}
		}
		WearTile(P.Key, P.Value);
	}
}

void SMwhCreatorPanel::TakeOffPicked()
{
	const AMwhLiveFace* F = LiveFace();
	if (F)
	{
		// (all of them are one step)
		const FString Step = TEXT("Take Off Selected");
		for (const TPair<int32, FString>& P : ShownPicks())
		{
			if (P.Key == MwhWardrobe::NumGroomSlots)
			{
				// (one outfit item off; the others stay)
				Controller->TakeOffOutfit(P.Value, Step);
				continue;
			}
			const FString& Worn = F->GetWardrobe().Groom(EMwhGroomSlot(P.Key)).Item;
			if (!P.Value.IsEmpty() && Worn.Equals(P.Value, ESearchCase::IgnoreCase))
			{
				Controller->WearItem(P.Key, FString(), /*bToggle*/ false, Step);
			}
		}
	}
}

void SMwhCreatorPanel::SetWardrobeSection(int32 Section)
{
	WardrobeSection = Section;
	if (WardrobeSectionNames().IsValidIndex(Section))
	{
		Folded.Remove(FoldId(EMwhPanel::Wardrobe, WardrobeSectionNames()[Section].ToString()));
	}
}

TArray<TPair<int32, FString>> SMwhCreatorPanel::ShownPicks() const
{
	// (a pick in a folded section, or one the search hides, is not acted on: the Accessory buttons act on the tiles in view, as the Creator's on its
	// sections' selections)
	TArray<TPair<int32, FString>> Picks;
	for (const TPair<int32, FString>& P : WardrobePicked)
	{
		if (WardrobeFoldIds.IsValidIndex(P.Key) && FoldSet(WardrobeFoldIds[P.Key]).Contains(WardrobeFoldIds[P.Key]))
		{
			continue;
		}
		if (!WardrobeSearch.IsEmpty())
		{
			const FString* Label = WardrobeLabels.Find(FString::Printf(TEXT("%d|%s"), P.Key, *P.Value));
			if (P.Value.IsEmpty() || !(P.Value.Contains(WardrobeSearch) || (Label && Label->Contains(WardrobeSearch))))
			{
				continue;
			}
		}
		Picks.Add(P);
	}
	return Picks;
}

void SMwhCreatorPanel::LogWardrobeWidgets() const
{
	// where each tile, section header and Accessory button is on the canvas (device pixels; the path from the window arranged now, so a widget
	// scrolled out of view has its place too), whether it is shown (a path through visible widgets only) and inside the panel's scrolling view,
	// for test scripts that click as a visitor does
	auto Place = [](const TSharedPtr<SWidget>& Widget, FGeometry& Out)
	{
		FWidgetPath Path;
		if (!Widget.IsValid() || !FSlateApplication::Get().GeneratePathToWidgetUnchecked(Widget.ToSharedRef(), Path, EVisibility::Visible) || !Path.IsValid())
		{
			return false;
		}
		Out = Path.Widgets.Last().Geometry;
		return true;
	};
	FGeometry ScrollGeometry;
	const bool bScroll = Place(Scroll, ScrollGeometry);
	const FVector2f ScrollAt = FVector2f(ScrollGeometry.GetAbsolutePosition()), ScrollSize = FVector2f(ScrollGeometry.GetAbsoluteSize());
	if (bScroll)
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_UI_AT key=scroll x=%.0f y=%.0f w=%.0f h=%.0f offset=%.1f end=%.1f"), ScrollAt.X, ScrollAt.Y, ScrollSize.X, ScrollSize.Y,
			Scroll->GetScrollOffset(), Scroll->GetScrollOffsetOfEnd()));
	}
	TArray<FString> Keys;
	WardrobeWidgets.GetKeys(Keys);
	Keys.Sort();
	for (const FString& Key : Keys)
	{
		const TSharedPtr<SWidget> Widget = WardrobeWidgets[Key].Pin();
		FGeometry Geometry;
		const bool bShown = Place(Widget, Geometry);
		const FVector2f At = FVector2f(Geometry.GetAbsolutePosition()), Size = FVector2f(Geometry.GetAbsoluteSize());
		// (a groom's tile is in view only inside its section's shelf too, which scrolls by itself)
		bool bInShelf = true;
		TArray<FString> KeyParts;
		Key.ParseIntoArray(KeyParts, TEXT("|"));
		const TWeakPtr<SWidget>* Shelf = Key.StartsWith(TEXT("tile|")) && KeyParts.Num() > 1 ? WardrobeWidgets.Find(TEXT("shelf|") + KeyParts[1]) : nullptr;
		FGeometry ShelfGeometry;
		if (Shelf && Place(Shelf->Pin(), ShelfGeometry))
		{
			const float ShelfTop = FVector2f(ShelfGeometry.GetAbsolutePosition()).Y;
			bInShelf = At.Y >= ShelfTop && At.Y + Size.Y <= ShelfTop + FVector2f(ShelfGeometry.GetAbsoluteSize()).Y;
		}
		// (the footer's buttons are under the scrolling view: in view when shown)
		const bool bInView = bShown && bInShelf && (Key.StartsWith(TEXT("btn|")) || (bScroll && At.Y >= ScrollAt.Y && At.Y + Size.Y <= ScrollAt.Y + ScrollSize.Y));
		const bool bButton = Widget.IsValid() && (Key.StartsWith(TEXT("btn|")) || Key.StartsWith(TEXT("tile|")));
		const SMwhButton* Button = bButton ? static_cast<const SMwhButton*>(Widget.Get()) : nullptr;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_UI_AT key=%s x=%.0f y=%.0f w=%.0f h=%.0f shown=%d in_view=%d enabled=%d selected=%d"), *Key.Replace(TEXT(" "), TEXT("_")),
			At.X, At.Y, Size.X, Size.Y, bShown ? 1 : 0, bInView ? 1 : 0, Button ? (Button->IsButtonEnabled() ? 1 : 0) : 1, Button && Button->IsButtonSelected() ? 1 : 0));
	}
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
	static const TCHAR* SlotLabels[] = { TEXT("Hair"), TEXT("Eyebrows"), TEXT("Eyelashes"), TEXT("Beard"), TEXT("Mustache"), TEXT("Peachfuzz") };
	// (in the Wardrobe's order: Mustache before Beard)
	static const int32 SlotOrder[] = { 0, 1, 2, 4, 3, 5 };
	static_assert(int32(UE_ARRAY_COUNT(SlotOrder)) == MwhWardrobe::NumGroomSlots);
	// the grooms first (the Creator's "Grooms" section), the outfit last ("Outfit Clothing")
	if (bAnyGroom)
	{
		Box->AddSlot().AutoHeight()[Title(LOCTEXT("CostumeGrooms", "Grooms"))];
	}
	for (const int32 Slot : SlotOrder)
	{
		const FMwhWornItem Worn = Current ? Current->GetWardrobe().Groom(EMwhGroomSlot(Slot)) : FMwhWornItem();
		if (Worn.Item.IsEmpty())
		{
			continue;
		}
		const FMwhGroomItem* Item = Current->GetGroomLibrary() ? Current->GetGroomLibrary()->Find(Worn.Item) : nullptr;
		Box->AddSlot().AutoHeight()[FoldHeader(FText::Format(LOCTEXT("CostumeSlotLabel", "{0} ({1})"),
			FText::FromString(Item && !Item->DisplayName.IsEmpty() ? Item->DisplayName : Worn.Item), FText::FromString(SlotLabels[Slot])), true)];
		Box->AddSlot().AutoHeight()[WornItemControls(Slot, SlotLabels[Slot])];
		bAny = true;
	}
	// (each garment worn, in the layers' order: top, bottom, shoes; the Creator lists every worn outfit under Outfit Clothing)
	bool bOutfitTitle = false;
	for (int32 Layer = 0; Current && Layer < MwhWardrobe::NumOutfitLayers; ++Layer)
	{
		const UMwhOutfitLibrary* Outfits = Current->GetOutfitLibrary();
		const FString Worn = Current->GetLayerItem(Layer);
		if (Worn.IsEmpty())
		{
			continue;
		}
		const FString Label = MwhWardrobe::OutfitLabel(Outfits, Worn);
		const FString Kind = MwhWardrobe::KindOf(Outfits, Worn);
		const FText KindLabel = Kind == MwhWardrobe::KindTop ? LOCTEXT("CostumeTop", "Top") : Kind == MwhWardrobe::KindBottom ? LOCTEXT("CostumeBottom", "Bottom")
			: Kind == MwhWardrobe::KindShoes ? LOCTEXT("CostumeShoes", "Shoes") : Kind == MwhWardrobe::KindOuter ? LOCTEXT("CostumeOuter", "Coat") : LOCTEXT("CostumeOutfitSlot", "Outfit");
		const int32 ParamSlot = AMwhLiveFace::MwhLiveOutfitSlot(Layer);
		if (!bOutfitTitle)
		{
			bOutfitTitle = true;
			Box->AddSlot().AutoHeight()[Title(LOCTEXT("CostumeOutfitClothing", "Outfit Clothing"))];
		}
		Box->AddSlot().AutoHeight()[FoldHeader(FText::Format(LOCTEXT("CostumeSlotLabel", "{0} ({1})"), FText::FromString(Label), KindLabel), true)];
		// a legacy garment's colour looks: the colours the old Creator's characters wore it in, one click each (sixteen places, each showing
		// the worn outfit's look of its number if it has one: the row follows what is worn)
		TSharedRef<SWrapBox> LooksWrap = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(3.0, 3.0));
		auto LookOf = [this, Layer](int32 L) -> const FMwhOutfitLook*
		{
			const AMwhLiveFace* F = LiveFace();
			const UMwhOutfit* WornAsset = F ? F->GetWornOutfit(Layer) : nullptr;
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
						.OnClicked_Lambda([this, LookOf, L, ParamSlot, Label]()
							{
								const FMwhOutfitLook* Look = LookOf(L);
								if (Look && Controller.IsValid() && Controller->GetFace())
								{
									const FMwhOutfitLook Copy = *Look;
									Controller->BeginWardrobeEdit(Label + TEXT(" Color Variant"));
									for (const FMwhParamValue& Value : Copy.Values)
									{
										Controller->GetFace()->SetWornParam(ParamSlot, Value);
									}
								}
							})
					]
				];
		}
		Box->AddSlot().AutoHeight().Padding(2.f, 2.f)
			[
				SNew(SVerticalBox)
				.Visibility_Lambda([this, Layer]() { const AMwhLiveFace* F = LiveFace(); return F && F->GetWornOutfit(Layer) && !F->GetWornOutfit(Layer)->Looks.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f)
				[
					SNew(STextBlock).Text(LOCTEXT("OutfitLooks", "Color variants")).Font(MwhUi::Font(9.5f, true)).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
				]
				+ SVerticalBox::Slot().AutoHeight()[LooksWrap]
			];
		Box->AddSlot().AutoHeight()[WornItemControls(ParamSlot, Label)];
		Box->AddSlot().AutoHeight()[OutfitSizeRow(Layer)];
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
	// This port's own: the card mode of the grooms (the Creator has it in its viewport's Level of Detail menu alone, where it is here too), after the
	// Creator's sections
	if (bAnyGroom)
	{
		Box->AddSlot().AutoHeight()[Title(LOCTEXT("CostumeCards", "Preview"))];
		auto Cards = [Face]() { const AMwhLiveFace* F = Face(); return F && F->GetWardrobe().bAlwaysUseHairCards; };
		Box->AddSlot().AutoHeight()
			[
				Check(LOCTEXT("CardsLabel", "Always Use Hair Cards"), Cards,
					[Face]() { if (AMwhLiveFace* F = Face()) { F->SetAlwaysUseHairCards(!F->GetWardrobe().bAlwaysUseHairCards); } },
					LOCTEXT("CardsTip", "Draw every groom as hair cards, and the card eyelashes in place of the eyelash groom (also in the viewport's Level of Detail menu)"), Cards)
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

TSharedRef<SWidget> SMwhCreatorPanel::WornItemControls(int32 Slot, const FString& ItemName)
{
	auto Face = [this]() { return LiveFace(); };
	const AMwhLiveFace* Current = Face();
	const FMwhParamTable* Table = Current ? Current->GetWornParamTable(Slot) : nullptr;
	if (!Table)
	{
		return Hint(LOCTEXT("ItemLoading", "Its parameters appear once it is loaded."));
	}
	auto Get = [Face, Slot](FName Name) { FMwhParamValue V; const AMwhLiveFace* F = Face(); if (F) { F->GetWornParam(Slot, Name, V); } V.Name = Name; return V; };
	// (a change of what is worn is a step of the history, named by the item and the control: a slider's from its press to its release, as the Creator's
	// transaction, a colour's from its picker's opening to its closing, a reset one of its own)
	auto StepName = [ItemName](const FText& Control)
	{
		const FString Name = Control.ToString();
		return Name.StartsWith(ItemName) ? Name : ItemName + TEXT(" ") + Name;
	};
	auto Begin = [this, StepName](const FText& Control)
	{
		if (Controller.IsValid())
		{
			Controller->BeginWardrobeEdit(StepName(Control));
		}
	};
	auto Set = [Face, Slot](const FMwhParamValue& V) { if (AMwhLiveFace* F = Face()) { F->SetWornParam(Slot, V); } };
	auto Reset = [this, Face, Slot, StepName](const TArray<FName>& Names, const FText& Control)
	{
		if (Controller.IsValid())
		{
			Controller->BeginWardrobeEdit(TEXT("Reset ") + StepName(Control));
		}
		if (AMwhLiveFace* F = Face()) { F->ResetWornParams(Slot, Names); }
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
				// one 2D picker per picker id: its U and V parameters (melanin and redness for hair), as the Creator's row (SUVColorPicker): the block in the
				// colour picked, which opens the picture and the two numbers, named as the parameters are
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
				const FText PickerLabel = FText::FromString(P.ColorPicker);
				auto AxisLabel = [](FName Param) { return Param.IsNone() ? FText::GetEmpty() : FText::FromString(FName::NameToDisplayString(Param.ToString(), false)); };
				FMwhParamValue OwnU, OwnV;
				Current->GetWornDefault(Slot, U, OwnU);
				Current->GetWornDefault(Slot, V, OwnV);
				Box->AddSlot().AutoHeight()
					[
						UVColorRow(PickerLabel, [this, Image]() { return Controller.IsValid() && !Image.IsNull() ? Controller->GetWardrobeImage(Image) : nullptr; },
							[Get, U, V]() { return FVector2f(U.IsNone() ? 0.f : Get(U).Scalar, V.IsNone() ? 0.f : Get(V).Scalar); },
							[Get, Set, U, V](FVector2f UV)
							{
								// (only what changes: each value set goes through the item's materials)
								const FName Names[] = { U, V };
								for (int32 K = 0; K < 2; ++K)
								{
									FMwhParamValue A = Names[K].IsNone() ? FMwhParamValue() : Get(Names[K]);
									if (!Names[K].IsNone() && A.Scalar != UV[K])
									{
										A.Scalar = UV[K];
										Set(A);
									}
								}
							},
							StepName(PickerLabel), FVector2f(OwnU.Scalar, OwnV.Scalar), FVector2D(260.0, 130.0), AxisLabel(U), AxisLabel(V),
							[Begin, PickerLabel]() { Begin(PickerLabel); },
							[Reset, U, V, PickerLabel]() { Reset({ U, V }, PickerLabel); })
					];
				continue;
			}
			// (the item's own value: what the row's reset arrow goes back to, shown while the row's differs, as the Creator's)
			FMwhParamValue Own;
			const bool bOwn = Current->GetWornDefault(Slot, Name, Own);
			switch (P.Type)
			{
			case EMwhMaterialParamType::Toggle:
				Box->AddSlot().AutoHeight()
					[
						Check(Label, [Get, Name]() { return Get(Name).Scalar > 0.5f; },
							[Get, Begin, Set, Name, Label]() { Begin(Label); FMwhParamValue A = Get(Name); A.Scalar = A.Scalar > 0.5f ? 0.f : 1.f; Set(A); }, FText::GetEmpty(),
							bOwn ? TFunction<bool()>([Get, Name, bOn = Own.Scalar > 0.5f]() { return (Get(Name).Scalar > 0.5f) != bOn; }) : TFunction<bool()>())
					];
				break;
			case EMwhMaterialParamType::Scalar:
				if (Name == TEXT("HighlightsVariation"))
				{
					// the Creator's Costume tool lists the highlight variations by name (EMetaHumanCharacterEditorHighlightsVariation),
					// the value their index
					const TArray<FText> Variations = { LOCTEXT("HlBold", "Bold"), LOCTEXT("HlBlended", "Blended"), LOCTEXT("HlTraditional", "Traditional"),
						LOCTEXT("HlThin", "Thin") };
					Box->AddSlot().AutoHeight()
						[
							ComboRow(Label, Variations, [Get, Name]() { return FMath::FloorToInt32(Get(Name).Scalar); },
								[Get, Begin, Set, Name, Label](int32 Item) { Begin(Label); FMwhParamValue A = Get(Name); A.Scalar = float(Item); Set(A); },
								FMath::FloorToInt32(Own.Scalar))
						];
					break;
				}
				Box->AddSlot().AutoHeight()
					[
						// (a groom's values have a slider's range and no limit of their own: a typed number may lie outside it, MetaHumanDefaultGroomPipeline.h)
						SNew(SMwhSlider).Label(Label).Min(P.Min).Max(P.Max).Decimals(2).TypedPastRange(Slot != INDEX_NONE).DefaultValue(bOwn ? TOptional<float>(Own.Scalar) : TOptional<float>())
						.Value_Lambda([Get, Name]() { return Get(Name).Scalar; })
						.OnBegin_Lambda([Begin, Label]() { Begin(Label); })
						.OnChanged_Lambda([Get, Set, Name](float Value) { FMwhParamValue A = Get(Name); A.Scalar = Value; Set(A); })
						.OnReset_Lambda([Reset, Name, Label]() { Reset({ Name }, Label); })
						.Tip(RowTip(Label))
					];
				break;
			case EMwhMaterialParamType::Vector:
			{
				// a colour (the dye colours): one row, its block opens the colour picker beside it (one step of the history per opening), which has the
				// hue, saturation and value as numbers
				auto ColorOf = [Get, Name]() { return Get(Name).Color; };
				Box->AddSlot().AutoHeight()
					[
						ColorPopup(Label, ColorOf, [Get, Begin, Set, Name, Label](FLinearColor C) { Begin(Label); FMwhParamValue A = Get(Name); A.Color = C; Set(A); }, FSimpleDelegate(),
							[this, &Label, &ColorOf, &Reset, &Own, Name, bOwn](TFunction<void()> OnClicked)
							{
								return PropertyRow(Label,
									SNew(SBox).HeightOverride(20.f)
									[
										ColorBlock(ColorOf, OnClicked)
									],
									bOwn ? TFunction<bool()>([ColorOf, Default = Own.Color]() { return !ColorOf().Equals(Default, 0.0005f); }) : TFunction<bool()>(),
									[Reset, Name, Label]() { Reset({ Name }, Label); });
							})
					];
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

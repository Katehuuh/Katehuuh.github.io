#include "MwhWardrobeTypes.h"
#include "MwhCreatorTypes.h"

namespace
{
	const TCHAR* const SlotNames[MwhWardrobe::NumGroomSlots] = { TEXT("Hair"), TEXT("Eyebrows"), TEXT("Eyelashes"), TEXT("Beard"),
		TEXT("Mustache"), TEXT("Peachfuzz") };
}

const TCHAR* MwhWardrobe::SlotName(EMwhGroomSlot Slot)
{
	const int32 Index = int32(Slot);
	return Index >= 0 && Index < NumGroomSlots ? SlotNames[Index] : TEXT("");
}

int32 MwhWardrobe::SlotFromName(const FString& Name)
{
	for (int32 Index = 0; Index < NumGroomSlots; ++Index)
	{
		if (Name.Equals(SlotNames[Index], ESearchCase::IgnoreCase))
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

int32 UMwhGroomLibrary::IndexOf(const FString& Name) const
{
	return Items.IndexOfByPredicate([&Name](const FMwhGroomItem& Item) { return Item.Name.Equals(Name, ESearchCase::IgnoreCase); });
}

const FMwhGroomItem* UMwhGroomLibrary::Find(const FString& Name) const
{
	const int32 Index = IndexOf(Name);
	return Items.IsValidIndex(Index) ? &Items[Index] : nullptr;
}

const FMwhParamTable* UMwhGroomLibrary::TableOf(const FMwhGroomItem& Item) const
{
	return ParamTables.IsValidIndex(Item.ParamTable) ? &ParamTables[Item.ParamTable] : nullptr;
}

int32 UMwhOutfitLibrary::IndexOf(const FString& Name) const
{
	return Items.IndexOfByPredicate([&Name](const FMwhOutfitItem& Item) { return Item.Name.Equals(Name, ESearchCase::IgnoreCase); });
}

const FMwhPresetOutfit* UMwhOutfitLibrary::FindPresetOutfit(const FString& Name) const
{
	return PresetOutfits.FindByPredicate([&Name](const FMwhPresetOutfit& O)
		{
			// (by its name or a preset's that wore it; "Ada" names "Ada (2021)", the legacy preset, among these outfits: a script's word has no space)
			auto Is = [&Name](const FString& P) { return P.Equals(Name, ESearchCase::IgnoreCase) || P.Replace(TEXT(" (2021)"), TEXT("")).Equals(Name, ESearchCase::IgnoreCase); };
			return Is(O.Name) || O.Presets.ContainsByPredicate(Is);
		});
}

const FMwhParamValue* FMwhWornItem::Find(FName Name) const
{
	return Values.FindByPredicate([Name](const FMwhParamValue& V) { return V.Name == Name; });
}

void FMwhWornItem::Set(const FMwhParamValue& Value)
{
	if (FMwhParamValue* Existing = Values.FindByPredicate([&Value](const FMwhParamValue& V) { return V.Name == Value.Name; }))
	{
		*Existing = Value;
	}
	else
	{
		Values.Add(Value);
	}
}

FMwhWornItem& FMwhWardrobeSettings::Groom(EMwhGroomSlot Slot)
{
	if (Grooms.Num() < MwhWardrobe::NumGroomSlots)
	{
		Grooms.SetNum(MwhWardrobe::NumGroomSlots);
	}
	return Grooms[int32(Slot)];
}

const FMwhWornItem& FMwhWardrobeSettings::Groom(EMwhGroomSlot Slot) const
{
	static const FMwhWornItem None;
	return Grooms.IsValidIndex(int32(Slot)) ? Grooms[int32(Slot)] : None;
}

FMwhWornItem* FMwhWardrobeSettings::FindOutfit(const FString& Item)
{
	return Item.IsEmpty() ? nullptr : Outfits.FindByPredicate([&Item](const FMwhWornItem& W) { return W.Item.Equals(Item, ESearchCase::IgnoreCase); });
}

const FMwhWornItem* FMwhWardrobeSettings::FindOutfit(const FString& Item) const
{
	return const_cast<FMwhWardrobeSettings*>(this)->FindOutfit(Item);
}

void FMwhWardrobeSettings::Keep(const FMwhWornItem& Worn)
{
	// (as many as anyone goes back to: each undo step and each file carries them)
	constexpr int32 MostKept = 32;
	const FMwhWornItem Coming = Worn;
	Kept.RemoveAll([&Coming](const FMwhWornItem& K) { return K.Item.Equals(Coming.Item, ESearchCase::IgnoreCase); });
	if (!Coming.Item.IsEmpty() && (!Coming.Values.IsEmpty() || !Coming.Size.IsEmpty()))
	{
		if (Kept.Num() >= MostKept)
		{
			Kept.RemoveAt(0, Kept.Num() - MostKept + 1);
		}
		Kept.Add(Coming);
	}
}

void FMwhWardrobeSettings::Recall(FMwhWornItem& Worn) const
{
	if (const FMwhWornItem* K = Kept.FindByPredicate([&Worn](const FMwhWornItem& Other) { return Other.Item.Equals(Worn.Item, ESearchCase::IgnoreCase); }))
	{
		Worn.Values = K->Values;
		Worn.Size = K->Size;
	}
}

bool FMwhWardrobeSettings::HasSportsSet() const
{
	return FindOutfit(MwhUnderwear::SportsSetItem()) != nullptr;
}

bool FMwhWardrobeSettings::HasGarment() const
{
	return Outfits.ContainsByPredicate([](const FMwhWornItem& W) { return !W.Item.IsEmpty() && !MwhUnderwear::IsSportsSetItem(W.Item); });
}

// ---------------------------------------------------------------------------------------------------------------------
// The wardrobe's rules for garments worn together (Docs/CYCLE6.md, "Wardrobe and cloth"). The Creator's Outfits slot takes several items, each
// once (UMetaHumanEditingSessionBase::AddSlotSelection refuses an item selected already; its Wardrobe tool's Toggle takes a worn one off), and has a
// single-selection Top Garment and Bottom Garment slot that feed it (MetaHumanDefaultPipelineBase.cpp); it has no shoes. Here every item has a
// layer: what wore that layer is replaced, the rest stays.

const TCHAR* const MwhWardrobe::KindOuter = TEXT("Outer");
const TCHAR* const MwhWardrobe::KindTop = TEXT("Top");
const TCHAR* const MwhWardrobe::KindBottom = TEXT("Bottom");
const TCHAR* const MwhWardrobe::KindShoes = TEXT("Shoes");
const TCHAR* const MwhWardrobe::KindFull = TEXT("Full");
const TCHAR* const MwhWardrobe::KindSet = TEXT("Set");
const TCHAR* const MwhWardrobe::KindUnderwear = TEXT("Underwear");

namespace
{
	/** The legacy garments (the old web Creator's, Docs/CONTENT_ROUND.md section 3), their kind and their name in words, for a library written
	 *  before the items carried their kind; and the game's own (Tools/garments/own_garments.py; bSkirt: it swings round the legs) */
	struct FLegacyGarment { const TCHAR* Name; const TCHAR* Kind; const TCHAR* Label; bool bSkirt = false; };
	const FLegacyGarment LegacyGarments[] = {
		{ TEXT("WoolCoat"), MwhWardrobe::KindOuter, TEXT("Wool Coat") },
		{ TEXT("HoodedCape"), MwhWardrobe::KindOuter, TEXT("Hooded Cape") },
		{ TEXT("SwingDress"), MwhWardrobe::KindTop, TEXT("Swing Dress"), true }, { TEXT("FlaredSkirt"), MwhWardrobe::KindBottom, TEXT("Flared Skirt"), true },
		{ TEXT("PleatedSkirt"), MwhWardrobe::KindBottom, TEXT("Pleated Skirt"), true },
		{ TEXT("PalazzoTrousers"), MwhWardrobe::KindBottom, TEXT("Palazzo Trousers"), true },
		{ TEXT("BellBlouse"), MwhWardrobe::KindTop, TEXT("Bell Blouse") },
		{ TEXT("Crewneckt"), MwhWardrobe::KindTop, TEXT("Crewneck T-Shirt") }, { TEXT("Hoodie"), MwhWardrobe::KindTop, TEXT("Hoodie") },
		{ TEXT("Shirt"), MwhWardrobe::KindTop, TEXT("Shirt") }, { TEXT("Sweater"), MwhWardrobe::KindTop, TEXT("Sweater") },
		{ TEXT("Cargopants"), MwhWardrobe::KindBottom, TEXT("Cargo Pants") }, { TEXT("Jeans"), MwhWardrobe::KindBottom, TEXT("Jeans") },
		{ TEXT("Shorts"), MwhWardrobe::KindBottom, TEXT("Shorts") }, { TEXT("Slacks"), MwhWardrobe::KindBottom, TEXT("Slacks") },
		{ TEXT("Yogapants"), MwhWardrobe::KindBottom, TEXT("Yoga Pants") },
		{ TEXT("Boots"), MwhWardrobe::KindShoes, TEXT("Boots") }, { TEXT("CasualSneakers"), MwhWardrobe::KindShoes, TEXT("Casual Sneakers") },
		{ TEXT("Flats"), MwhWardrobe::KindShoes, TEXT("Flats") }, { TEXT("Flipflops"), MwhWardrobe::KindShoes, TEXT("Flip-Flops") },
		{ TEXT("Loafers"), MwhWardrobe::KindShoes, TEXT("Loafers") }, { TEXT("Oxfords"), MwhWardrobe::KindShoes, TEXT("Oxfords") },
		{ TEXT("RunningShoes"), MwhWardrobe::KindShoes, TEXT("Running Shoes") },
	};

	const FLegacyGarment* FindLegacyGarment(const FString& Item)
	{
		for (const FLegacyGarment& G : LegacyGarments)
		{
			if (Item.Equals(G.Name, ESearchCase::IgnoreCase))
			{
				return &G;
			}
		}
		return nullptr;
	}

	const FMwhOutfitItem* FindItem(const UMwhOutfitLibrary* Library, const FString& Item)
	{
		const int32 Index = Library ? Library->IndexOf(Item) : INDEX_NONE;
		return Index != INDEX_NONE ? &Library->Items[Index] : nullptr;
	}
}

FString MwhWardrobe::KindOf(const UMwhOutfitLibrary* Library, const FString& Item)
{
	if (MwhUnderwear::IsSportsSetItem(Item))
	{
		return KindUnderwear;
	}
	// (known before the item is fetched: what it covers is in its outfit asset, UMwhOutfit::LegacySlot, which loads when it is worn)
	if (const FLegacyGarment* G = FindLegacyGarment(Item))
	{
		return G->Kind;
	}
	const FMwhOutfitItem* Entry = FindItem(Library, Item);
	// (a legacy preset's clothes as one mesh; anything else is an outfit of the Creator's, a top and a bottom in one)
	return Entry && Entry->Source == TEXT("Legacy look") ? KindSet : KindFull;
}

bool MwhWardrobe::Excludes(const FString& A, const FString& B)
{
	const FLegacyGarment* GA = FindLegacyGarment(A);
	const FLegacyGarment* GB = FindLegacyGarment(B);
	return GA && GB && GA != GB && GA->bSkirt && GB->bSkirt;
}

int32 MwhWardrobe::LayerOfKind(const FString& Kind)
{
	if (Kind == KindUnderwear)
	{
		return INDEX_NONE;
	}
	return Kind == KindBottom ? LayerBottom : Kind == KindShoes ? LayerShoes : Kind == KindOuter ? LayerOuter : LayerTop;
}

uint8 MwhWardrobe::LayersOfKind(const FString& Kind)
{
	if (Kind == KindUnderwear)
	{
		return 0;
	}
	if (Kind == KindFull)
	{
		return uint8((1 << LayerTop) | (1 << LayerBottom));
	}
	if (Kind == KindSet)
	{
		return uint8((1 << LayerTop) | (1 << LayerBottom) | (1 << LayerShoes));
	}
	return uint8(1 << LayerOfKind(Kind));
}

const FMwhWornItem* MwhWardrobe::WornOnLayer(const FMwhWardrobeSettings& Wardrobe, const UMwhOutfitLibrary* Library, int32 Layer)
{
	for (const FMwhWornItem& W : Wardrobe.Outfits)
	{
		if (!W.Item.IsEmpty() && LayerOfKind(KindOf(Library, W.Item)) == Layer)
		{
			return &W;
		}
	}
	return nullptr;
}

FMwhWornItem* MwhWardrobe::WornOnLayer(FMwhWardrobeSettings& Wardrobe, const UMwhOutfitLibrary* Library, int32 Layer)
{
	return const_cast<FMwhWornItem*>(WornOnLayer(static_cast<const FMwhWardrobeSettings&>(Wardrobe), Library, Layer));
}

void MwhWardrobe::Normalize(FMwhWardrobeSettings& Wardrobe, const UMwhOutfitLibrary* Library)
{
	if (!Wardrobe.Outfit.Item.IsEmpty())
	{
		FMwhWornItem Old = Wardrobe.Outfit;
		Old.Size = Wardrobe.OutfitSize;
		if (!Wardrobe.FindOutfit(Old.Item))
		{
			Wardrobe.Outfits.Insert(Old, 0);
		}
	}
	Wardrobe.Outfit = FMwhWornItem();
	Wardrobe.OutfitSize.Reset();
	// (the rules again over what was read: each item once, and per layer the item worn last)
	TArray<FMwhWornItem> Read = MoveTemp(Wardrobe.Outfits);
	Wardrobe.Outfits.Reset();
	const TArray<FMwhWornItem> KeptBefore = Wardrobe.Kept;   // (nothing comes off here)
	bool bNotInBuild = false;
	for (const FMwhWornItem& W : Read)
	{
		if (W.Item.IsEmpty())
		{
			continue;
		}
		// a legacy preset's set is worn as its garments, each on its layer with the set's colours: they combine with any other garment as the garments
		// of the Wardrobe do, and their tiles show worn (as one set, a legacy preset's clothes could not be picked or taken off by
		// themselves); the Sports Set goes under them, as the old Creator's underwear was under its clothes (a set without trousers left the legs bare)
		TArray<FMwhWornItem> Parts;
		if (SetParts(W.Item, W.Values, Parts))
		{
			if (!Wardrobe.HasSportsSet())
			{
				Wear(Wardrobe, Library, MwhUnderwear::SportsSetItem(), false);
			}
			WearParts(Wardrobe, Library, Parts);
			continue;
		}
		// a garment that this build's library does not have (left out since the character was saved or linked: the Wool Coat, the Hooded Cape) comes off here. Kept in
		// the list it was worn in name only: no tile to take it off, a "Wool Coat (Coat)" row under Outfit Clothing with nothing on the figure, a layer taken that
		// IsPresetOutfitWorn counts (the preset outfit under it showed no selected tile), and it was saved again with the character
		if (Library && !MwhUnderwear::IsSportsSetItem(W.Item) && Library->IndexOf(W.Item) == INDEX_NONE)
		{
			bNotInBuild = true;
			continue;
		}
		Wear(Wardrobe, Library, W.Item, /*bToggle*/ false);
		if (FMwhWornItem* Added = Wardrobe.FindOutfit(W.Item))
		{
			Added->Values = W.Values;
			Added->Size = W.Size;
		}
	}
	// (what such a garment covered is not left bare: a character that wore no underwear under it wears the Sports Set, as one with nothing of its own does)
	if (bNotInBuild && !Wardrobe.HasSportsSet())
	{
		Wear(Wardrobe, Library, MwhUnderwear::SportsSetItem(), /*bToggle*/ false);
	}
	Wardrobe.Kept = KeptBefore;
}

bool MwhWardrobe::Wear(FMwhWardrobeSettings& Wardrobe, const UMwhOutfitLibrary* Library, const FString& Item, bool bToggle)
{
	if (Item.IsEmpty())
	{
		const bool bAny = !Wardrobe.Outfits.IsEmpty();
		for (const FMwhWornItem& W : Wardrobe.Outfits)
		{
			Wardrobe.Keep(W);
		}
		Wardrobe.Outfits.Reset();
		return bAny;
	}
	if (Wardrobe.FindOutfit(Item))
	{
		return bToggle && TakeOff(Wardrobe, Item);
	}
	const uint8 Takes = LayersOfKind(KindOf(Library, Item));
	// what wore a layer this item takes comes off (a full outfit worn, and a top picked: the full outfit goes, its bottom with it)
	Wardrobe.Outfits.RemoveAll([&Wardrobe, Library, Takes, &Item](const FMwhWornItem& W)
		{
			const bool bOff = (LayersOfKind(KindOf(Library, W.Item)) & Takes) != 0 || Excludes(W.Item, Item);
			if (bOff)
			{
				Wardrobe.Keep(W);
			}
			return bOff;
		});
	FMwhWornItem& Added = Wardrobe.Outfits.AddDefaulted_GetRef();
	Added.Item = Item;
	Wardrobe.Recall(Added);
	return true;
}

bool MwhWardrobe::TakeOff(FMwhWardrobeSettings& Wardrobe, const FString& Item)
{
	if (const FMwhWornItem* Worn = Item.IsEmpty() ? nullptr : Wardrobe.FindOutfit(Item))
	{
		Wardrobe.Keep(*Worn);
	}
	return !Item.IsEmpty() && Wardrobe.Outfits.RemoveAll([&Item](const FMwhWornItem& W) { return W.Item.Equals(Item, ESearchCase::IgnoreCase); }) > 0;
}

bool MwhWardrobe::SetParts(const FString& Item, const TArray<FMwhParamValue>& SetValues, TArray<FMwhWornItem>& OutParts)
{
	// <f|m>_<height>_<weight>_<Garment>[_<Garment>...] (MwhWardrobeData -Mode=LegacyGarments names a set so: f_med_nrw_Crewneckt_Cargopants_RunningShoes)
	TArray<FString> Words;
	Item.ParseIntoArray(Words, TEXT("_"));
	if (Words.Num() < 4 || !(Words[0] == TEXT("f") || Words[0] == TEXT("m")))
	{
		return false;
	}
	TArray<FMwhWornItem> Parts;
	for (int32 W = 3; W < Words.Num(); ++W)
	{
		const FLegacyGarment* G = FindLegacyGarment(Words[W]);
		if (!G)
		{
			return false;
		}
		FMwhWornItem& Part = Parts.AddDefaulted_GetRef();
		Part.Item = G->Name;
		// (the set's colours per part: "Top Color 1", "Bottom Color B", "Shoes Color C"; the garment's own are "Color 1" ...)
		const FString Prefix = FString(G->Kind) + TEXT(" ");
		for (const FMwhParamValue& V : SetValues)
		{
			const FString Name = V.Name.ToString();
			if (Name.StartsWith(Prefix))
			{
				FMwhParamValue Own = V;
				Own.Name = FName(*Name.RightChop(Prefix.Len()));
				Part.Values.Add(Own);
			}
		}
	}
	OutParts = MoveTemp(Parts);
	return true;
}

bool MwhWardrobe::IsPresetOutfitWorn(const FMwhWardrobeSettings& Wardrobe, const UMwhOutfitLibrary* Library, const FMwhPresetOutfit& Outfit)
{
	// what is worn is this outfit and nothing else (the Sports Set under it aside): with another garment on top of it, it is another outfit, and two tiles
	// showed selected at once (Wallace's T-shirt and boots with Dhruv's three on)
	// (the cheap test first: the Wardrobe asks this for every preset outfit's tile at every frame)
	if (Outfit.Parts.IsEmpty() || !Wardrobe.FindOutfit(Outfit.Parts[0].Item))
	{
		return false;
	}
	int32 Garments = 0;
	for (const FMwhWornItem& W : Wardrobe.Outfits)
	{
		Garments += !W.Item.IsEmpty() && KindOf(Library, W.Item) != KindUnderwear ? 1 : 0;
	}
	if (Garments != Outfit.Parts.Num())
	{
		return false;
	}
	for (const FMwhWornItem& Part : Outfit.Parts)
	{
		const FMwhWornItem* Worn = Wardrobe.FindOutfit(Part.Item);
		// (a value the outfit does not name was set since: other colours)
		if (!Worn || Worn->Values.Num() != Part.Values.Num())
		{
			return false;
		}
		for (const FMwhParamValue& V : Part.Values)
		{
			const FMwhParamValue* Has = Worn->Find(V.Name);
			if (!Has || !Has->Color.Equals(V.Color, 1.e-3f) || !FMath::IsNearlyEqual(Has->Scalar, V.Scalar, 1.e-3f))
			{
				return false;
			}
		}
	}
	return true;
}

void MwhWardrobe::WearParts(FMwhWardrobeSettings& Wardrobe, const UMwhOutfitLibrary* Library, TConstArrayView<FMwhWornItem> Parts)
{
	for (const FMwhWornItem& Part : Parts)
	{
		Wear(Wardrobe, Library, Part.Item, /*bToggle*/ false);
		if (FMwhWornItem* Added = Wardrobe.FindOutfit(Part.Item))
		{
			Added->Values = Part.Values;
			Added->Size = Part.Size;
		}
	}
}

FString MwhWardrobe::OutfitLabel(const UMwhOutfitLibrary* Library, const FString& Item)
{
	if (MwhUnderwear::IsSportsSetItem(Item))
	{
		return MwhUnderwear::SportsSetLabel();
	}
	if (const FLegacyGarment* G = FindLegacyGarment(Item))
	{
		return G->Label;
	}
	const FMwhOutfitItem* Entry = FindItem(Library, Item);
	return Entry && !Entry->DisplayName.IsEmpty() ? Entry->DisplayName : Item;
}

int32 MwhWardrobe::KindOrder(const FString& Kind)
{
	static const TCHAR* const Order[] = { KindUnderwear, KindFull, KindOuter, KindTop, KindBottom, KindShoes, KindSet };
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(Order); ++Index)
	{
		if (Kind == Order[Index])
		{
			return Index;
		}
	}
	return UE_ARRAY_COUNT(Order);
}

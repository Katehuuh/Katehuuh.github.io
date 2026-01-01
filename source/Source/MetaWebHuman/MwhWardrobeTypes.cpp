#include "MwhWardrobeTypes.h"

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

#include "MwhMigration.h"

#include "MwhBodyTypes.h"
#include "MwhIOUtil.h"

// (a named namespace: the module builds as unity files, where two files' unnamed namespaces would meet)
namespace MwhMigrationImpl
{
	/** Epic's migration table: the old Creator's high-frequency texture (by its value 0..1 over 56 entries, one based) to the Creator's
	 *  face texture index (the 5.9 source: MetaHumanCharacterMigrationEditorModule.cpp, SetSkin) */
	constexpr int32 GMigrationHighFrequency[56] = {
		36, 17, 50, 40, 37, 27, 46, 1, 47, 35, 34, 18, 8, 13, 45, 24, 32, 33, 39,
		28, 29, 30, 38, 6, 16, 3, 19, 2, 42, 4, 10, 7, 56, 31, 44, 26, 14, 9, 41,
		23, 25, 11, 21, 5, 20, 22, 55, 54, 48, 52, 12, 51, 15, 49, 43, 53 };

	/** The old Creator's groom options per slot and the wardrobe item each became (Epic's MigrationDatabase, Tools/io_tables.py) */
	struct FMigrationGroom
	{
		const TCHAR* Slot;
		const TCHAR* Option;
		const TCHAR* Item;
	};
	const FMigrationGroom GMigrationGrooms[] = {
#include "MwhMigrationTables.inl"
		{ nullptr, nullptr, nullptr }
	};

	using FObject = TSharedPtr<FJsonObject>;

	FObject Child(const FObject& Parent, const TCHAR* Name)
	{
		const TSharedPtr<FJsonObject>* Out = nullptr;
		if (Parent.IsValid() && Parent->TryGetObjectField(Name, Out) && Out)
		{
			return *Out;
		}
		return nullptr;
	}

	float Number(const FObject& Object, const TCHAR* Name, float Default)
	{
		double Value = Default;
		if (Object.IsValid() && Object->TryGetNumberField(Name, Value))
		{
			return float(Value);
		}
		return Default;
	}

	bool Flag(const FObject& Object, const TCHAR* Name, bool Default)
	{
		bool Value = Default;
		if (Object.IsValid() && Object->TryGetBoolField(Name, Value))
		{
			return Value;
		}
		return Default;
	}

	FString Text(const FObject& Object, const TCHAR* Name, const FString& Default = FString())
	{
		FString Value = Default;
		if (Object.IsValid() && Object->TryGetStringField(Name, Value))
		{
			return Value;
		}
		return Default;
	}

	FLinearColor Color(const FObject& Object, const TCHAR* Name, const FLinearColor& Default)
	{
		const FObject C = Child(Object, Name);
		if (!C.IsValid())
		{
			return Default;
		}
		return FLinearColor(Number(C, TEXT("r"), Default.R), Number(C, TEXT("g"), Default.G), Number(C, TEXT("b"), Default.B), Number(C, TEXT("a"), Default.A));
	}

	FVector2f Vector(const FObject& Object, const TCHAR* Name, const FVector2f& Default)
	{
		const FObject V = Child(Object, Name);
		return V.IsValid() ? FVector2f(Number(V, TEXT("x"), Default.X), Number(V, TEXT("y"), Default.Y)) : Default;
	}

	/** The Creator's accent range is -1 to 1; the settings keep 0 to 1 */
	FMwhAccentRegionProperties AccentOf(const FObject& Accents, const TCHAR* Region)
	{
		const FObject R = Child(Accents, Region);
		FMwhAccentRegionProperties Out;
		Out.Redness = (Number(R, TEXT("redness"), 0.f) + 1.f) * 0.5f;
		Out.Saturation = (Number(R, TEXT("saturation"), 0.f) + 1.f) * 0.5f;
		Out.Lightness = (Number(R, TEXT("lightness"), 0.f) + 1.f) * 0.5f;
		return Out;
	}

	FMwhEyeProperties Eye(const FObject& EyeObject, const FMwhEyeProperties& Default)
	{
		FMwhEyeProperties Out = Default;
		const FObject Iris = Child(EyeObject, TEXT("iris"));
		const FObject Sclera = Child(EyeObject, TEXT("sclera"));
		// ("006" is the old Creator's iris, the Creator's own is Iris006)
		const int32 Pattern = FCString::Atoi(*Text(Iris, TEXT("option"), TEXT("001")));
		Out.Iris.IrisPattern = EMwhIrisPattern(FMath::Clamp(Pattern - 1, 0, 8));
		const FVector2f Primary = Vector(Iris, TEXT("color1UI"), FVector2f(Default.Iris.PrimaryColorU, Default.Iris.PrimaryColorV));
		const FVector2f Secondary = Vector(Iris, TEXT("color2UI"), FVector2f(Default.Iris.SecondaryColorU, Default.Iris.SecondaryColorV));
		Out.Iris.PrimaryColorU = Primary.X;
		Out.Iris.PrimaryColorV = Primary.Y;
		Out.Iris.SecondaryColorU = Secondary.X;
		Out.Iris.SecondaryColorV = Secondary.Y;
		Out.Iris.ColorBlend = Number(Iris, TEXT("colorBalance"), Default.Iris.ColorBlend);
		Out.Iris.ColorBlendSoftness = Number(Iris, TEXT("colorBalanceSmoothness"), Default.Iris.ColorBlendSoftness);
		Out.Iris.BlendMethod = Flag(Iris, TEXT("bUseRadialBlend"), true) ? EMwhEyesBlendMethod::Radial : EMwhEyesBlendMethod::Structural;
		Out.Iris.GlobalSaturation = Number(Iris, TEXT("saturation"), Default.Iris.GlobalSaturation);
		const float Limbus = Number(Iris, TEXT("limbusDarkAmount"), 0.f);
		Out.Cornea.LimbusColor = FLinearColor(Limbus, Limbus, Limbus);
		Out.Sclera.Rotation = Number(Sclera, TEXT("rotation"), Default.Sclera.Rotation);
		Out.Sclera.bUseCustomTint = true;
		Out.Sclera.Tint = Color(Sclera, TEXT("tint"), FLinearColor::White);
		Out.Sclera.VascularityIntensity = Number(Sclera, TEXT("vascularity"), Default.Sclera.VascularityIntensity);
		return Out;
	}

	/** A makeup option by its name in the file (the enum's value is the name's place in Names; the first is None); an unknown one is
	 *  left off with a warning naming What */
	template <typename EnumType, int32 N>
	EnumType MakeupType(const FString& Option, const TCHAR* const (&Names)[N], const TCHAR* What, TArray<FString>& Warnings)
	{
		for (int32 Index = 0; Index < N; ++Index)
		{
			if (Option.Equals(Names[Index], ESearchCase::IgnoreCase))
			{
				return EnumType(Index);
			}
		}
		Warnings.Add(FString::Printf(TEXT("The %s \"%s\" is not one this build has; it was left off."), What, *Option));
		return EnumType::None;
	}

	const TCHAR* const EyeMakeupNames[] = { TEXT("None"), TEXT("ThinLiner"), TEXT("SoftSmokey"), TEXT("FullThinLiner"), TEXT("CatEye"), TEXT("PandaSmudge"),
		TEXT("DramaticSmudge"), TEXT("DoubleMod"), TEXT("ClassicBar") };
	const TCHAR* const BlushMakeupNames[] = { TEXT("None"), TEXT("Blusher_001"), TEXT("Blusher_002"), TEXT("Blusher_003"), TEXT("Blusher_004") };
	const TCHAR* const LipsMakeupNames[] = { TEXT("None"), TEXT("Natural"), TEXT("Hollywood"), TEXT("Cupid") };

	EMwhFrecklesMask Freckles(const FString& Option, TArray<FString>& Warnings)
	{
		if (Option.Equals(TEXT("None"), ESearchCase::IgnoreCase) || Option.IsEmpty())
		{
			return EMwhFrecklesMask::None;
		}
		if (Option == TEXT("Freckles1")) { return EMwhFrecklesMask::Type1; }
		if (Option == TEXT("Freckles2")) { return EMwhFrecklesMask::Type2; }
		if (Option == TEXT("Freckles3")) { return EMwhFrecklesMask::Type3; }
		Warnings.Add(FString::Printf(TEXT("The freckles \"%s\" are not ones this build has; they were left off."), *Option));
		return EMwhFrecklesMask::None;
	}

	FMwhParamValue Scalar(const TCHAR* Name, float Value)
	{
		FMwhParamValue V;
		V.Name = Name;
		V.Scalar = Value;
		return V;
	}

	FMwhParamValue Tint(const TCHAR* Name, const FLinearColor& Value)
	{
		FMwhParamValue V;
		V.Name = Name;
		V.Color = Value;
		return V;
	}

	/** One groom's colour values as Epic's UpdateWardrobe sets them: the primary colour from Parent (the hair, when the groom does not
	 *  use its own), the secondary colours (ombre, regions, highlights) from the groom itself */
	TArray<FMwhParamValue> GroomValues(const FObject& Own, const FObject& Primary)
	{
		auto CustomOrWhite = [](bool bUseCustom, const FLinearColor& Custom) { return bUseCustom ? Custom : FLinearColor::White; };
		TArray<FMwhParamValue> Out;
		const FVector2f MelaninAndRedness = Vector(Primary, TEXT("melaninAndRedness"), FVector2f::ZeroVector);
		Out.Add(Scalar(TEXT("Melanin"), MelaninAndRedness.X));
		Out.Add(Scalar(TEXT("Redness"), MelaninAndRedness.Y));
		Out.Add(Scalar(TEXT("Roughness"), Number(Primary, TEXT("roughness"), 0.f)));
		Out.Add(Scalar(TEXT("Whiteness"), Number(Primary, TEXT("whiteness"), 0.f)));
		Out.Add(Scalar(TEXT("Lightness"), Number(Primary, TEXT("lightness"), 0.f)));
		Out.Add(Tint(TEXT("DyeColor"), CustomOrWhite(Flag(Primary, TEXT("bUseDyeColor"), false), Color(Primary, TEXT("dyeColor"), FLinearColor::White))));

		const FVector2f Ombre = Vector(Own, TEXT("ombreUV"), FVector2f::ZeroVector);
		Out.Add(Scalar(TEXT("bUseOmbre"), Flag(Own, TEXT("bUseOmbre"), false) ? 1.f : 0.f));
		Out.Add(Scalar(TEXT("OmbreU"), Ombre.X));
		Out.Add(Scalar(TEXT("OmbreV"), Ombre.Y));
		Out.Add(Tint(TEXT("OmbreColor"), CustomOrWhite(Flag(Own, TEXT("bUseOmbreColor"), false), Color(Own, TEXT("ombreColor"), FLinearColor::White))));
		Out.Add(Scalar(TEXT("OmbreShift"), Number(Own, TEXT("ombreShift"), 0.f)));
		Out.Add(Scalar(TEXT("OmbreContrast"), Number(Own, TEXT("ombreContrast"), 0.f)));
		Out.Add(Scalar(TEXT("OmbreIntensity"), Number(Own, TEXT("ombreIntensity"), 0.f)));

		const FVector2f Regions = Vector(Own, TEXT("regionsUV"), FVector2f::ZeroVector);
		Out.Add(Scalar(TEXT("bUseRegions"), Flag(Own, TEXT("bUseRegions"), false) ? 1.f : 0.f));
		Out.Add(Scalar(TEXT("RegionsU"), Regions.X));
		Out.Add(Scalar(TEXT("RegionsV"), Regions.Y));
		Out.Add(Tint(TEXT("RegionsColor"), CustomOrWhite(Flag(Own, TEXT("bUseRegionsColor"), false), Color(Own, TEXT("regionsColor"), FLinearColor::White))));

		const FVector2f Highlights = Vector(Own, TEXT("highlightsUV"), FVector2f::ZeroVector);
		Out.Add(Scalar(TEXT("bUseHighlights"), Flag(Own, TEXT("bUseHighlights"), false) ? 1.f : 0.f));
		Out.Add(Tint(TEXT("HighlightsColor"), CustomOrWhite(Flag(Own, TEXT("bUseHighlightsColor"), false), Color(Own, TEXT("highlightsColor"), FLinearColor::White))));
		Out.Add(Scalar(TEXT("HighlightsU"), Highlights.X));
		Out.Add(Scalar(TEXT("HighlightsV"), Highlights.Y));
		Out.Add(Scalar(TEXT("HighlightsBlending"), Number(Own, TEXT("highlightsBlending"), 0.f)));
		Out.Add(Scalar(TEXT("HighlightsIntensity"), Number(Own, TEXT("highlightsIntensity"), 0.f)));
		Out.Add(Scalar(TEXT("HighlightsVariation"), Number(Own, TEXT("highlightsVariation"), 0.f)));
		return Out;
	}

	const TCHAR* GroomKey(EMwhGroomSlot Slot)
	{
		switch (Slot)
		{
		case EMwhGroomSlot::Hair: return TEXT("hair");
		case EMwhGroomSlot::Eyebrows: return TEXT("eyebrows");
		case EMwhGroomSlot::Eyelashes: return TEXT("eyelashes");
		case EMwhGroomSlot::Beard: return TEXT("beard");
		case EMwhGroomSlot::Mustache: return TEXT("mustache");
		default: return TEXT("peachfuzz");
		}
	}
}

using namespace MwhMigrationImpl;

bool MwhMigration::LooksLikeMigrationInfo(const FString& JsonText)
{
	const FObject Root = MwhIO::ParseJson(JsonText);
	return Child(Root, TEXT("face")).IsValid() && Child(Root, TEXT("grooms")).IsValid() && Child(Root, TEXT("textureSynthesis")).IsValid();
}

FString MwhMigration::GroomItem(EMwhGroomSlot Slot, const FString& Option)
{
	const FString SlotName = MwhWardrobe::SlotName(Slot);
	for (const FMigrationGroom* Entry = GMigrationGrooms; Entry->Slot; ++Entry)
	{
		if (SlotName == Entry->Slot && Option == Entry->Option)
		{
			return Entry->Item;
		}
	}
	return FString();
}

int32 MwhMigration::MapFaceTexture(float HighFrequency, int32 NumTextures)
{
	// (Epic: the middle texture when the model has no more than the table's 56)
	if (NumTextures <= UE_ARRAY_COUNT(GMigrationHighFrequency))
	{
		return NumTextures / 2;
	}
	const int32 Slot = FMath::Clamp(int32(FMath::Clamp(HighFrequency, 0.f, 1.f) * float(UE_ARRAY_COUNT(GMigrationHighFrequency) - 1) + 0.5f), 0, UE_ARRAY_COUNT(GMigrationHighFrequency) - 1);
	return GMigrationHighFrequency[Slot] - 1;
}

bool MwhMigration::Parse(const FString& JsonText, FResult& OutResult, FString& OutError)
{
	OutResult = FResult();
	const FObject Root = MwhIO::ParseJson(JsonText);
	if (!Root.IsValid())
	{
		OutError = TEXT("MigrationInfo.json cannot be read (it is not a JSON file)");
		return false;
	}
	const FObject Face = Child(Root, TEXT("face"));
	const FObject Synthesis = Child(Root, TEXT("textureSynthesis"));
	if (!Face.IsValid() || !Synthesis.IsValid())
	{
		OutError = TEXT("This JSON file is not a MetaHuman MigrationInfo.json (it has no face and skin sections)");
		return false;
	}
	TArray<FString>& Warnings = OutResult.Warnings;
	FMwhFaceLook& Look = OutResult.Look;

	// the body type
	OutResult.BodyTypeName = Text(Child(Root, TEXT("body")), TEXT("type"));
	for (int32 Index = 0; Index < MwhBodyTypes::NumFixed; ++Index)
	{
		if (OutResult.BodyTypeName.Equals(MwhBodyTypes::FixedName(Index), ESearchCase::IgnoreCase))
		{
			OutResult.BodyType = Index;
			break;
		}
	}
	if (OutResult.BodyType == INDEX_NONE)
	{
		Warnings.Add(FString::Printf(TEXT("The body type \"%s\" is not one of the Creator's 18 fixed bodies; the body was left as it is."), *OutResult.BodyTypeName));
	}

	// the skin: the file's tone and high-frequency value now, the Creator's tone coordinates and texture index once the skin model is there
	OutResult.SkinToneLinear = Color(Synthesis, TEXT("skinTone"), FLinearColor::White);
	OutResult.HighFrequency = Number(Synthesis, TEXT("highFrequency"), 0.5f);
	FMwhSkinSettings& Skin = Look.SkinSettings;
	const FObject FrecklesObject = Child(Face, TEXT("freckles"));
	Skin.Freckles.Density = Number(FrecklesObject, TEXT("density"), Skin.Freckles.Density);
	Skin.Freckles.Strength = Number(FrecklesObject, TEXT("strength"), Skin.Freckles.Strength);
	Skin.Freckles.Saturation = Number(FrecklesObject, TEXT("saturation"), Skin.Freckles.Saturation);
	Skin.Freckles.ToneShift = Number(FrecklesObject, TEXT("toneShift"), Skin.Freckles.ToneShift);
	Skin.Freckles.Mask = Freckles(Text(FrecklesObject, TEXT("option"), TEXT("None")), Warnings);
	const FObject Accents = Child(Face, TEXT("accents"));
	Skin.Accents.Scalp = AccentOf(Accents, TEXT("scalp"));
	Skin.Accents.Forehead = AccentOf(Accents, TEXT("forehead"));
	Skin.Accents.Nose = AccentOf(Accents, TEXT("nose"));
	Skin.Accents.UnderEye = AccentOf(Accents, TEXT("underEye"));
	Skin.Accents.Cheeks = AccentOf(Accents, TEXT("cheeks"));
	Skin.Accents.Lips = AccentOf(Accents, TEXT("lips"));
	Skin.Accents.Chin = AccentOf(Accents, TEXT("chin"));
	Skin.Accents.Ears = AccentOf(Accents, TEXT("ears"));

	// the makeup
	const FObject Makeup = Child(Face, TEXT("makeup"));
	const FObject Foundation = Child(Makeup, TEXT("foundation"));
	FMwhMakeupSettings& M = Look.MakeupSettings;
	M.Foundation.bApplyFoundation = Flag(Foundation, TEXT("bApplyFoundation"), false);
	M.Foundation.Color = Color(Foundation, TEXT("color"), M.Foundation.Color);
	M.Foundation.Intensity = Number(Foundation, TEXT("intensity"), M.Foundation.Intensity);
	M.Foundation.Roughness = Number(Foundation, TEXT("roughness"), M.Foundation.Roughness);
	M.Foundation.Concealer = Number(Foundation, TEXT("concealer"), M.Foundation.Concealer);
	const FObject EyesMakeup = Child(Makeup, TEXT("eyes"));
	M.Eyes.Type = MakeupType<EMwhEyeMakeupType>(Text(EyesMakeup, TEXT("option"), TEXT("None")), EyeMakeupNames, TEXT("eye makeup"), Warnings);
	M.Eyes.PrimaryColor = Color(EyesMakeup, TEXT("primaryColor"), M.Eyes.PrimaryColor);
	M.Eyes.SecondaryColor = Color(EyesMakeup, TEXT("secondaryColor"), M.Eyes.SecondaryColor);
	M.Eyes.Roughness = Number(EyesMakeup, TEXT("roughness"), M.Eyes.Roughness);
	M.Eyes.Opacity = 1.f - Number(EyesMakeup, TEXT("transparency"), 1.f - M.Eyes.Opacity);
	M.Eyes.Metalness = Number(EyesMakeup, TEXT("metalness"), M.Eyes.Metalness);
	const FObject Blusher = Child(Makeup, TEXT("blusher"));
	M.Blush.Type = MakeupType<EMwhBlushMakeupType>(Text(Blusher, TEXT("option"), TEXT("None")), BlushMakeupNames, TEXT("blusher"), Warnings);
	M.Blush.Color = Color(Blusher, TEXT("color"), M.Blush.Color);
	M.Blush.Intensity = Number(Blusher, TEXT("intensity"), M.Blush.Intensity);
	M.Blush.Roughness = Number(Blusher, TEXT("roughness"), M.Blush.Roughness);
	const FObject LipsObject = Child(Makeup, TEXT("lips"));
	M.Lips.Type = MakeupType<EMwhLipsMakeupType>(Text(LipsObject, TEXT("option"), TEXT("None")), LipsMakeupNames, TEXT("lipstick"), Warnings);
	M.Lips.Color = Color(LipsObject, TEXT("color"), M.Lips.Color);
	M.Lips.Roughness = Number(LipsObject, TEXT("roughness"), M.Lips.Roughness);
	M.Lips.Opacity = 1.f - Number(LipsObject, TEXT("transparency"), 1.f - M.Lips.Opacity);

	// the eyes (the same for both: the migration reads each)
	Look.EyesSettings.EyeLeft = Eye(Child(Face, TEXT("leftEye")), Look.EyesSettings.EyeLeft);
	Look.EyesSettings.EyeRight = Eye(Child(Face, TEXT("rightEye")), Look.EyesSettings.EyeRight);

	// the grooms
	const FObject Grooms = Child(Root, TEXT("grooms"));
	FMwhWardrobeSettings& Wardrobe = OutResult.Wardrobe;
	Wardrobe.Grooms.SetNum(MwhWardrobe::NumGroomSlots);
	Wardrobe.bValid = true;
	const FObject HairInfo = Child(Grooms, GroomKey(EMwhGroomSlot::Hair));
	for (int32 SlotIndex = 0; SlotIndex < MwhWardrobe::NumGroomSlots; ++SlotIndex)
	{
		const EMwhGroomSlot Slot = EMwhGroomSlot(SlotIndex);
		const FObject Own = Child(Grooms, GroomKey(Slot));
		const FString Option = Text(Own, TEXT("option"), TEXT("None"));
		if (!Own.IsValid() || Option.IsEmpty() || Option == TEXT("None"))
		{
			continue;
		}
		const FString Item = GroomItem(Slot, Option);
		if (Item.IsEmpty())
		{
			Warnings.Add(FString::Printf(TEXT("The %s \"%s\" is not one this build has; it was left off."), MwhWardrobe::SlotName(Slot), *Option));
			continue;
		}
		// the groom keeps the hair's colour unless it has custom properties of its own (the migration's rule)
		const bool bOwnColours = Flag(Own, TEXT("bUseCustomProperties"), false);
		const FObject Primary = (!bOwnColours && Slot != EMwhGroomSlot::Hair) ? HairInfo : Own;
		FMwhWornItem& Worn = Wardrobe.Grooms[SlotIndex];
		Worn.Item = Item;
		Worn.Values = GroomValues(Own, Primary);
	}
	return true;
}

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "MwhWardrobeTypes.h"
#include "MwhCreatorTypes.generated.h"

class UTexture2D;

/*
 * The MetaHuman Creator's face settings as runtime data. Field names follow the Creator's own settings structs, so the
 * editor tools copy a preset into these by name (MwhEditor, MwhCreatorData -Mode=Presets) and the runtime appliers set
 * the same material parameters the Creator sets. Defaults are the Creator's defaults.
 */

UENUM()
enum class EMwhFrecklesMask : uint8 { None, Type1, Type2, Type3 };

/**
 * The underwear, printed on the skin: the Creator draws it from a mask the skin materials sample (Underwear_Mask), so a style is a
 * mask. A flat print, never a cloth: the materials get a flat normal in the place of the cloth's folds (Docs/UX_ROUND.md, D).
 */
UENUM()
enum class EMwhUnderwearStyle : uint8 { SportsSet, Briefs, BraThong, Bikini, Thong, None };

namespace MwhUnderwear
{
	/** The style's mask texture, the flat normal that goes with every style, and what it covers */
	inline const TCHAR* MaskAsset(EMwhUnderwearStyle Style)
	{
		static const TCHAR* const Paths[] = {
			TEXT("/Game/MetaWebHuman/Underwear/T_Uw_Mask_SportsSet.T_Uw_Mask_SportsSet"), TEXT("/Game/MetaWebHuman/Underwear/T_Uw_Mask_Briefs.T_Uw_Mask_Briefs"),
			TEXT("/Game/MetaWebHuman/Underwear/T_Uw_Mask_BraThong.T_Uw_Mask_BraThong"), TEXT("/Game/MetaWebHuman/Underwear/T_Uw_Mask_Bikini.T_Uw_Mask_Bikini"),
			TEXT("/Game/MetaWebHuman/Underwear/T_Uw_Mask_Thong.T_Uw_Mask_Thong"), TEXT("/Game/MetaWebHuman/Underwear/T_Uw_Mask_None.T_Uw_Mask_None") };
		return Paths[int32(Style) < UE_ARRAY_COUNT(Paths) ? int32(Style) : 0];
	}
	/** The face material's mask. The face material prints only the top, from B, on the head's neck and upper chest; those texels are the
	 *  body's waistband texels (in the Creator's set the two coincide), so a style with a top of its own has a head mask of its own (its
	 *  straps over the shoulders), and the others share the body's (their top is off) */
	inline const TCHAR* HeadMaskAsset(EMwhUnderwearStyle Style)
	{
		return Style == EMwhUnderwearStyle::BraThong ? TEXT("/Game/MetaWebHuman/Underwear/T_Uw_HeadMask_BraThong.T_Uw_HeadMask_BraThong")
			: Style == EMwhUnderwearStyle::Bikini ? TEXT("/Game/MetaWebHuman/Underwear/T_Uw_HeadMask_Bikini.T_Uw_HeadMask_Bikini") : MaskAsset(Style);
	}
	inline const TCHAR* FlatNormalAsset() { return TEXT("/Game/MetaWebHuman/Underwear/T_Uw_FlatNormal.T_Uw_FlatNormal"); }
	/** The body print's colour (the print's grey, its hems a flat darker grey): the Creator's sports set and briefs take the hems of the
	 *  Creator's own base colour (waistband, leg and side seams, neckline, armholes and straps), the other styles their drawn bands, straps,
	 *  strings and trims; null for None */
	inline const TCHAR* ColorAsset(EMwhUnderwearStyle Style)
	{
		static const TCHAR* const Paths[] = {
			TEXT("/Game/MetaWebHuman/Underwear/T_Uw_Color_SportsSet.T_Uw_Color_SportsSet"), TEXT("/Game/MetaWebHuman/Underwear/T_Uw_Color_Briefs.T_Uw_Color_Briefs"),
			TEXT("/Game/MetaWebHuman/Underwear/T_Uw_Color_BraThong.T_Uw_Color_BraThong"), TEXT("/Game/MetaWebHuman/Underwear/T_Uw_Color_Bikini.T_Uw_Color_Bikini"),
			TEXT("/Game/MetaWebHuman/Underwear/T_Uw_Color_Thong.T_Uw_Color_Thong") };
		return int32(Style) < UE_ARRAY_COUNT(Paths) ? Paths[int32(Style)] : nullptr;
	}
	/** The head's print colour for a style with a top (the face material's Underwear_Chest_BaseColor: its straps and the top's upper
	 *  edge on the neck and chest, so a hem runs on across the seam with the body's); null for a style without a top */
	inline const TCHAR* HeadColorAsset(EMwhUnderwearStyle Style)
	{
		return Style == EMwhUnderwearStyle::SportsSet ? TEXT("/Game/MetaWebHuman/Underwear/T_Uw_HeadColor_SportsSet.T_Uw_HeadColor_SportsSet")
			: Style == EMwhUnderwearStyle::BraThong ? TEXT("/Game/MetaWebHuman/Underwear/T_Uw_HeadColor_BraThong.T_Uw_HeadColor_BraThong")
			: Style == EMwhUnderwearStyle::Bikini ? TEXT("/Game/MetaWebHuman/Underwear/T_Uw_HeadColor_Bikini.T_Uw_HeadColor_Bikini") : nullptr;
	}
	/** The print's colour: one flat grey (the mean of the Creator's underwear base colour, whose weave and seams read as cloth), a 4 x 4
	 *  texture made on first use (null before the engine can make one) */
	METAWEBHUMAN_API UTexture2D* PrintColorTexture();
	inline bool HasTop(EMwhUnderwearStyle Style) { return Style == EMwhUnderwearStyle::SportsSet || Style == EMwhUnderwearStyle::BraThong || Style == EMwhUnderwearStyle::Bikini; }
	inline const TCHAR* DisplayName(EMwhUnderwearStyle Style)
	{
		static const TCHAR* const Names[] = { TEXT("Sports bra and briefs"), TEXT("Briefs"), TEXT("Bra and thong"), TEXT("Bikini"), TEXT("Thong"), TEXT("None") };
		return Names[int32(Style) < UE_ARRAY_COUNT(Names) ? int32(Style) : 0];
	}
	constexpr int32 NumStyles = 6;
	/** The clothing list's "Sports Set" item: the sports bra and briefs, which a character without clothes of its own wears by default
	 *  (the start character, a preset or a legacy import without a garment; None is the bare skin). It is a tile of the
	 *  Wardrobe's Outfits that has no garment mesh: wearing it shows the style's print on the skin (AMwhLiveFace::WornLook), so it
	 *  is one undoable wardrobe pick, saved with the character, and replaced by any garment or by None (bare skin) like every outfit */
	inline const TCHAR* SportsSetItem() { return TEXT("Underwear_SportsSet"); }
	inline const TCHAR* SportsSetLabel() { return TEXT("Sports Set"); }
	inline bool IsSportsSetItem(const FString& Item) { return Item.Equals(SportsSetItem(), ESearchCase::IgnoreCase); }
}

UENUM()
enum class EMwhEyeMakeupType : uint8 { None, ThinLiner, SoftSmokey, FullThinLiner, CatEye, PandaSmudge, DramaticSmudge, DoubleMod, ClassicBar };

UENUM()
enum class EMwhBlushMakeupType : uint8 { None, Angled, Apple, LowSweep, HighCurve };

UENUM()
enum class EMwhLipsMakeupType : uint8 { None, Natural, Hollywood, Cupid };

UENUM()
enum class EMwhEyesBlendMethod : uint8 { Radial, Structural };

UENUM()
enum class EMwhIrisPattern : uint8 { Iris001, Iris002, Iris003, Iris004, Iris005, Iris006, Iris007, Iris008, Iris009 };

UENUM()
enum class EMwhEyelashesType : uint8 { None, ShortSparse, ShortFine, ShortThin, LongSlightCurl, LongCurl, LongThickCurl };

USTRUCT()
struct FMwhSkinProperties
{
	GENERATED_BODY()

	/** Skin tone: the Creator's 2D tone picker */
	UPROPERTY(EditAnywhere, Category = "Skin") float U = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Skin") float V = 0.5f;
	/** Face texture (0..152): the high-frequency skin detail; also the geometry's high-frequency variant */
	UPROPERTY(EditAnywhere, Category = "Skin") int32 FaceTextureIndex = 0;
	UPROPERTY(EditAnywhere, Category = "Skin") int32 BodyTextureIndex = 0;
	/** Roughness UI multiply (0.85..1.15) */
	UPROPERTY(EditAnywhere, Category = "Skin") float Roughness = 1.06f;
	/** Body tone as the Creator stores it for the body material (computed from U, V) */
	UPROPERTY(EditAnywhere, Category = "Skin") FVector3f BodyBias = FVector3f(74.f, 28.f, 15.f);
	UPROPERTY(EditAnywhere, Category = "Skin") FVector3f BodyGain = FVector3f(30.f, 10.f, 5.f);
	UPROPERTY(EditAnywhere, Category = "Skin") bool bShowTopUnderwear = true;
	/** The underwear printed on the skin (UX round); bShowTopUnderwear false still takes the top off a style that has one. None by
	 *  default: the print a character shows by default is the Sports Set, a clothing list item (MwhUnderwear::SportsSetItem), which a
	 *  style picked here replaces (AMwhLiveFace::WornLook) */
	UPROPERTY(EditAnywhere, Category = "Skin") EMwhUnderwearStyle UnderwearStyle = EMwhUnderwearStyle::None;
	/** Hands and feet (the body material): palms, finger- and toenails */
	UPROPERTY(EditAnywhere, Category = "Skin") float PalmLightness = 0.75f;
	UPROPERTY(EditAnywhere, Category = "Skin") float PalmTint = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Skin") float PalmCavityDarkness = 0.15f;
	UPROPERTY(EditAnywhere, Category = "Skin") FLinearColor FingernailTintColor = FLinearColor(0.083333f, 0.f, 0.004665f, 1.f);
	UPROPERTY(EditAnywhere, Category = "Skin") float FingernailTintIntensity = 0.f;
	UPROPERTY(EditAnywhere, Category = "Skin") float FingernailMetallic = 0.f;
	UPROPERTY(EditAnywhere, Category = "Skin") float FingernailRoughness = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Skin") FLinearColor ToenailTintColor = FLinearColor(0.083333f, 0.f, 0.004665f, 1.f);
	UPROPERTY(EditAnywhere, Category = "Skin") float ToenailTintIntensity = 0.f;
	UPROPERTY(EditAnywhere, Category = "Skin") float ToenailMetallic = 0.f;
	UPROPERTY(EditAnywhere, Category = "Skin") float ToenailRoughness = 0.5f;
};

USTRUCT()
struct FMwhFrecklesProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Freckles") float Density = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Freckles") float Strength = 0.2f;
	UPROPERTY(EditAnywhere, Category = "Freckles") float Saturation = 0.6f;
	UPROPERTY(EditAnywhere, Category = "Freckles") float ToneShift = 0.65f;
	UPROPERTY(EditAnywhere, Category = "Freckles") EMwhFrecklesMask Mask = EMwhFrecklesMask::None;
};

USTRUCT()
struct FMwhAccentRegionProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Accents") float Redness = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Accents") float Saturation = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Accents") float Lightness = 0.5f;
};

USTRUCT()
struct FMwhAccentRegions
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Accents") FMwhAccentRegionProperties Scalp;
	UPROPERTY(EditAnywhere, Category = "Accents") FMwhAccentRegionProperties Forehead;
	UPROPERTY(EditAnywhere, Category = "Accents") FMwhAccentRegionProperties Nose;
	UPROPERTY(EditAnywhere, Category = "Accents") FMwhAccentRegionProperties UnderEye;
	UPROPERTY(EditAnywhere, Category = "Accents") FMwhAccentRegionProperties Cheeks;
	UPROPERTY(EditAnywhere, Category = "Accents") FMwhAccentRegionProperties Lips;
	UPROPERTY(EditAnywhere, Category = "Accents") FMwhAccentRegionProperties Chin;
	UPROPERTY(EditAnywhere, Category = "Accents") FMwhAccentRegionProperties Ears;

	static constexpr int32 Num = 8;
	/** The region names as the material parameters spell them (SA_<Region><Redness|Saturation|Lightness>) */
	static const TCHAR* RegionName(int32 Index);
	FMwhAccentRegionProperties& Region(int32 Index);
	const FMwhAccentRegionProperties& Region(int32 Index) const { return const_cast<FMwhAccentRegions*>(this)->Region(Index); }
};

/** One skin map of the visitor's own: which map it takes the place of (MwhSkinMaps::FMap::Name), and its file, by key (MwhSkinMaps keeps the file itself) */
USTRUCT()
struct FMwhSkinMapOverride
{
	GENERATED_BODY()

	UPROPERTY() FString Map;
	UPROPERTY() FString Key;
	/** The file's name, as the row shows it */
	UPROPERTY() FString File;
};

/** The Creator's Texture & Material Overrides (its FMetaHumanCharacterTextureMaterialOverrides). Its material overrides need Unreal's shader compiler, which a
 *  web page does not have: there are none here */
USTRUCT()
struct FMwhTextureMaterialOverrides
{
	GENERATED_BODY()

	UPROPERTY() bool bEnableTextureOverrides = false;
	UPROPERTY() TArray<FMwhSkinMapOverride> Maps;
};

USTRUCT()
struct FMwhSkinSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Skin") FMwhSkinProperties Skin;
	UPROPERTY(EditAnywhere, Category = "Skin") FMwhFrecklesProperties Freckles;
	UPROPERTY(EditAnywhere, Category = "Skin") FMwhAccentRegions Accents;
	/** (the struct's last: a share link's text leaves it out, MwhShareLink) */
	UPROPERTY() FMwhTextureMaterialOverrides TextureMaterialOverrides;
};

USTRUCT()
struct FMwhFoundationMakeupProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Makeup") bool bApplyFoundation = false;
	/** Swatch of the Creator's foundation palette (the colour itself is in Color) */
	UPROPERTY(EditAnywhere, Category = "Makeup") int32 PresetIndex = 0;
	UPROPERTY(EditAnywhere, Category = "Makeup") FLinearColor Color = FLinearColor(0.f, 0.f, 0.f, 0.f);
	UPROPERTY(EditAnywhere, Category = "Makeup") float Intensity = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Makeup") float Roughness = 0.65f;
	UPROPERTY(EditAnywhere, Category = "Makeup") float Concealer = 0.57f;
};

USTRUCT()
struct FMwhEyeMakeupProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Makeup") EMwhEyeMakeupType Type = EMwhEyeMakeupType::None;
	UPROPERTY(EditAnywhere, Category = "Makeup") FLinearColor PrimaryColor = FLinearColor(0.086f, 0.013f, 0.004f, 1.f);
	UPROPERTY(EditAnywhere, Category = "Makeup") FLinearColor SecondaryColor = FLinearColor::Black;
	UPROPERTY(EditAnywhere, Category = "Makeup") float Roughness = 0.75f;
	UPROPERTY(EditAnywhere, Category = "Makeup") float Opacity = 0.85f;
	UPROPERTY(EditAnywhere, Category = "Makeup") float Metalness = 0.f;
};

USTRUCT()
struct FMwhBlushMakeupProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Makeup") EMwhBlushMakeupType Type = EMwhBlushMakeupType::None;
	UPROPERTY(EditAnywhere, Category = "Makeup") FLinearColor Color = FLinearColor(0.224f, 0.011f, 0.02f, 1.f);
	UPROPERTY(EditAnywhere, Category = "Makeup") float Intensity = 0.4f;
	UPROPERTY(EditAnywhere, Category = "Makeup") float Roughness = 0.6f;
};

USTRUCT()
struct FMwhLipsMakeupProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Makeup") EMwhLipsMakeupType Type = EMwhLipsMakeupType::None;
	UPROPERTY(EditAnywhere, Category = "Makeup") FLinearColor Color = FLinearColor(0.22f, 0.01f, 0.008f, 1.f);
	UPROPERTY(EditAnywhere, Category = "Makeup") float Roughness = 0.25f;
	UPROPERTY(EditAnywhere, Category = "Makeup") float Opacity = 0.7f;
	UPROPERTY(EditAnywhere, Category = "Makeup") float Metalness = 1.f;
};

USTRUCT()
struct FMwhMakeupSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Makeup") FMwhFoundationMakeupProperties Foundation;
	UPROPERTY(EditAnywhere, Category = "Makeup") FMwhEyeMakeupProperties Eyes;
	UPROPERTY(EditAnywhere, Category = "Makeup") FMwhBlushMakeupProperties Blush;
	UPROPERTY(EditAnywhere, Category = "Makeup") FMwhLipsMakeupProperties Lips;
};

USTRUCT()
struct FMwhEyeIrisProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Eyes") EMwhIrisPattern IrisPattern = EMwhIrisPattern::Iris001;
	UPROPERTY(EditAnywhere, Category = "Eyes") float IrisRotation = 0.f;
	UPROPERTY(EditAnywhere, Category = "Eyes") float PrimaryColorU = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Eyes") float PrimaryColorV = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Eyes") float SecondaryColorU = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Eyes") float SecondaryColorV = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Eyes") float ColorBlend = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Eyes") float ColorBlendSoftness = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Eyes") EMwhEyesBlendMethod BlendMethod = EMwhEyesBlendMethod::Structural;
	UPROPERTY(EditAnywhere, Category = "Eyes") float ShadowDetails = 0.5f;
	UPROPERTY(EditAnywhere, Category = "Eyes") float LimbalRingSize = 0.725f;
	UPROPERTY(EditAnywhere, Category = "Eyes") float LimbalRingSoftness = 0.085f;
	UPROPERTY(EditAnywhere, Category = "Eyes") FLinearColor LimbalRingColor = FLinearColor::Black;
	UPROPERTY(EditAnywhere, Category = "Eyes") float GlobalSaturation = 2.f;
	UPROPERTY(EditAnywhere, Category = "Eyes") FLinearColor GlobalTint = FLinearColor::White;
};

USTRUCT()
struct FMwhEyePupilProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Eyes") float Dilation = 0.95f;
	UPROPERTY(EditAnywhere, Category = "Eyes") float Feather = 0.45f;
};

USTRUCT()
struct FMwhEyeCorneaProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Eyes") float Size = 0.165f;
	UPROPERTY(EditAnywhere, Category = "Eyes") float LimbusSoftness = 0.09f;
	UPROPERTY(EditAnywhere, Category = "Eyes") FLinearColor LimbusColor = FLinearColor::White;
};

USTRUCT()
struct FMwhEyeScleraProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Eyes") float Rotation = 0.f;
	/** Off: the tint follows the skin tone (as in the Creator) */
	UPROPERTY(EditAnywhere, Category = "Eyes") bool bUseCustomTint = false;
	UPROPERTY(EditAnywhere, Category = "Eyes") FLinearColor Tint = FLinearColor::White;
	UPROPERTY(EditAnywhere, Category = "Eyes") float TransmissionSpread = 0.115f;
	UPROPERTY(EditAnywhere, Category = "Eyes") FLinearColor TransmissionColor = FLinearColor::White;
	UPROPERTY(EditAnywhere, Category = "Eyes") float VascularityIntensity = 1.f;
	UPROPERTY(EditAnywhere, Category = "Eyes") float VascularityCoverage = 0.2f;
};

USTRUCT()
struct FMwhEyeProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Eyes") FMwhEyeIrisProperties Iris;
	UPROPERTY(EditAnywhere, Category = "Eyes") FMwhEyePupilProperties Pupil;
	UPROPERTY(EditAnywhere, Category = "Eyes") FMwhEyeCorneaProperties Cornea;
	UPROPERTY(EditAnywhere, Category = "Eyes") FMwhEyeScleraProperties Sclera;
};

USTRUCT()
struct FMwhEyesSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Eyes") FMwhEyeProperties EyeLeft;
	UPROPERTY(EditAnywhere, Category = "Eyes") FMwhEyeProperties EyeRight;
};

USTRUCT()
struct FMwhEyelashesProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Eyelashes") EMwhEyelashesType Type = EMwhEyelashesType::None;
	UPROPERTY(EditAnywhere, Category = "Eyelashes") FLinearColor DyeColor = FLinearColor::White;
	UPROPERTY(EditAnywhere, Category = "Eyelashes") float Melanin = 0.3f;
	UPROPERTY(EditAnywhere, Category = "Eyelashes") float Redness = 0.28f;
	UPROPERTY(EditAnywhere, Category = "Eyelashes") float Roughness = 0.25f;
	UPROPERTY(EditAnywhere, Category = "Eyelashes") float SaltAndPepper = 0.2f;
	UPROPERTY(EditAnywhere, Category = "Eyelashes") float Lightness = 0.5f;
	/** The Creator shows groom eyelashes when on (the lower-LOD cards are hidden), the cards with "Always Use Hair Cards" */
	UPROPERTY(EditAnywhere, Category = "Eyelashes") bool bEnableGrooms = true;
};

USTRUCT()
struct FMwhTeethProperties
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Teeth") float ToothLength = 0.f;
	UPROPERTY(EditAnywhere, Category = "Teeth") float ToothSpacing = 0.f;
	UPROPERTY(EditAnywhere, Category = "Teeth") float UpperShift = 0.f;
	UPROPERTY(EditAnywhere, Category = "Teeth") float LowerShift = 0.f;
	UPROPERTY(EditAnywhere, Category = "Teeth") float Overbite = 0.f;
	UPROPERTY(EditAnywhere, Category = "Teeth") float Overjet = 0.f;
	UPROPERTY(EditAnywhere, Category = "Teeth") float WornDown = 0.f;
	UPROPERTY(EditAnywhere, Category = "Teeth") float Polycanine = 0.f;
	UPROPERTY(EditAnywhere, Category = "Teeth") float RecedingGums = 0.f;
	UPROPERTY(EditAnywhere, Category = "Teeth") float Narrowness = 0.f;
	UPROPERTY(EditAnywhere, Category = "Teeth") float Variation = 0.f;
	UPROPERTY(EditAnywhere, Category = "Teeth") float JawOpen = 0.f;
	UPROPERTY(EditAnywhere, Category = "Teeth") FLinearColor TeethColor = FLinearColor::White;
	UPROPERTY(EditAnywhere, Category = "Teeth") FLinearColor GumColor = FLinearColor::White;
	UPROPERTY(EditAnywhere, Category = "Teeth") FLinearColor PlaqueColor = FLinearColor::White;
	UPROPERTY(EditAnywhere, Category = "Teeth") float PlaqueAmount = 0.f;
	/** The Creator's "show teeth" preview expression (jaw open + lips apart) while the teeth panel is open */
	UPROPERTY(EditAnywhere, Category = "Teeth") bool EnableShowTeethExpression = false;
};

USTRUCT()
struct FMwhHeadModelSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Head") FMwhEyelashesProperties Eyelashes;
	UPROPERTY(EditAnywhere, Category = "Head") FMwhTeethProperties Teeth;
};

USTRUCT()
struct FMwhFaceEvaluationSettings
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Face") float GlobalDelta = 1.f;
	/** "Texture Position Offset": how much the face texture's high-frequency variant moves the geometry */
	UPROPERTY(EditAnywhere, Category = "Face") float HighFrequencyDelta = 1.f;
	UPROPERTY(EditAnywhere, Category = "Face") float HeadScale = 1.f;
};

/** Everything of the Creator's face that is not the shape: skin, makeup, eyes, teeth and eyelashes, face evaluation */
USTRUCT()
struct FMwhFaceLook
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Look") FMwhSkinSettings SkinSettings;
	UPROPERTY(EditAnywhere, Category = "Look") FMwhMakeupSettings MakeupSettings;
	UPROPERTY(EditAnywhere, Category = "Look") FMwhEyesSettings EyesSettings;
	UPROPERTY(EditAnywhere, Category = "Look") FMwhHeadModelSettings HeadModelSettings;
	UPROPERTY(EditAnywhere, Category = "Look") FMwhFaceEvaluationSettings FaceEvaluationSettings;
};

/** One Creator preset: the face state the Creator serialized, and its look */
UCLASS()
class METAWEBHUMAN_API UMwhFacePreset : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, Category = "Preset") FString DisplayName;
	/** FMetaHumanCharacterIdentity::FState::Serialize of the preset's face */
	UPROPERTY() TArray<uint8> FaceState;
	/** FMetaHumanCharacterBodyIdentity::FState::Serialize of the preset's body (empty: the preset has none) */
	UPROPERTY() TArray<uint8> BodyState;
	UPROPERTY(VisibleAnywhere, Category = "Preset") FMwhFaceLook Look;
	/** What the preset wears (its collection's groom and outfit selections and their instance values) */
	UPROPERTY(VisibleAnywhere, Category = "Preset") FMwhWardrobeSettings Wardrobe;
	/** The Creator's light rotation stored with the preset (its viewport settings, degrees), when bHasLightRotation */
	UPROPERTY(VisibleAnywhere, Category = "Preset") float LightRotation = 0.f;
	UPROPERTY() bool bHasLightRotation = false;
};

/** The presets the picker shows (each loaded when it is picked or blended) */
UCLASS()
class METAWEBHUMAN_API UMwhPresetLibrary : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, Category = "Presets") TArray<FString> Names;
	UPROPERTY(VisibleAnywhere, Category = "Presets") TArray<TSoftObjectPtr<UMwhFacePreset>> Presets;
	/** Small preview per preset (the picker's tiles); may be empty */
	UPROPERTY(VisibleAnywhere, Category = "Presets") TArray<TSoftObjectPtr<UTexture2D>> Thumbnails;
	/** The first preset of the Legacy group (the old web Creator's presets, made from its Bridge downloads): the entries from
	 *  here on, their tiles and their data are in containers of their own, fetched when the group is opened or one is picked;
	 *  INDEX_NONE: no such group in this build */
	UPROPERTY(VisibleAnywhere, Category = "Presets") int32 LegacyStart = INDEX_NONE;

	int32 NumCreator() const { return LegacyStart == INDEX_NONE ? Names.Num() : FMath::Min(LegacyStart, Names.Num()); }
	bool IsLegacy(int32 Index) const { return LegacyStart != INDEX_NONE && Index >= LegacyStart; }
};

/** Per face texture index: what the skin tone synthesis needs besides the textures */
USTRUCT()
struct FMwhSkinTextureParams
{
	GENERATED_BODY()

	/** Piecewise-linear functions of the tone U through (0, [0]), (UChr, baseline), (1, [1]) */
	UPROPERTY() FVector2f GainLF = FVector2f(1.f);
	UPROPERTY() FVector2f GainHF = FVector2f(1.f);
	UPROPERTY() FVector2f RednessHF = FVector2f(0.f);
	UPROPERTY() FVector2f SaturationHF = FVector2f(1.f);
	UPROPERTY() FVector2f YellownessLF = FVector2f(0.f);
	UPROPERTY() float UChr = 0.5f;
	/** Value range of the stored low-frequency complement (uint16) */
	UPROPERTY() FVector3f LFRangeMin = FVector3f::ZeroVector;
	UPROPERTY() FVector3f LFRangeMax = FVector3f::ZeroVector;
	/** Value range of the stored high-frequency albedo (8-bit texture) at the resolution this build ships */
	UPROPERTY() FVector3f HFRangeMin = FVector3f::ZeroVector;
	UPROPERTY() FVector3f HFRangeMax = FVector3f::ZeroVector;
	/** The same for the 4k albedo of the index's 4k set: the cloud scales the 8-bit albedo to a range of its own for each
	 *  resolution, so a 4k albedo decoded with the 2k range comes out in the wrong colours */
	UPROPERTY() FVector3f HFRangeMin4k = FVector3f::ZeroVector;
	UPROPERTY() FVector3f HFRangeMax4k = FVector3f::ZeroVector;
};

/** Scalar material parameters the Creator overrides for one face texture index (its skin parameter override table) */
USTRUCT()
struct FMwhSkinParameterOverrides
{
	GENERATED_BODY()

	UPROPERTY() TMap<FName, float> Scalars;
};

/**
 * The Creator's skin tone model (texture synthesis, low-frequency part): the tone picker's colours and the 128x128
 * low-frequency albedo for a tone. The high-frequency detail is per face texture index (UMwhFaceTextureSet).
 */
UCLASS()
class METAWEBHUMAN_API UMwhSkinModel : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, Category = "Model") FString ModelVersion;
	UPROPERTY(VisibleAnywhere, Category = "Model") int32 Resolution = 128;
	UPROPERTY(VisibleAnywhere, Category = "Model") int32 NumTextures = 0;
	/** Low-frequency albedo = Basis[0] + v0 * Basis[1] + v1 * Basis[2] (Resolution^2 RGB floats each, rows top to bottom) */
	UPROPERTY() TArray<float> Basis0;
	UPROPERTY() TArray<float> Basis1;
	UPROPERTY() TArray<float> Basis2;
	/** Where the yellowness grading applies (Resolution^2 * 3) */
	UPROPERTY() TArray<float> YellowMask;
	/** Skin tone (sRGB) = ToneMean + ToneBasis * v */
	UPROPERTY() FVector3f ToneMean = FVector3f::ZeroVector;
	UPROPERTY() FVector3f ToneBasisV0 = FVector3f::ZeroVector;
	UPROPERTY() FVector3f ToneBasisV1 = FVector3f::ZeroVector;
	/** UI (U, V) -> model v: v0 over [V0Min, V0Max]; v1 over the row of V1Ranges picked by U */
	UPROPERTY() float V0Min = 0.f;
	UPROPERTY() float V0Max = 1.f;
	UPROPERTY() TArray<FVector2f> V1Ranges;
	UPROPERTY() int32 AxisTransform = 0;
	/** Per face texture index */
	UPROPERTY() TArray<FMwhSkinTextureParams> Textures;
	/** The Creator's texture filters (Face Wrinkles, Face Stubble, Face Marks): value names and per-index values */
	UPROPERTY(VisibleAnywhere, Category = "Model") TArray<FString> AttributeNames;
	UPROPERTY(VisibleAnywhere, Category = "Model") TArray<FString> AttributeValueNames; // "<attribute>|<value>|<value>..."
	UPROPERTY() TArray<uint8> AttributeValues; // NumTextures per attribute, attribute-major
	/** Whether this build ships the index's texture set */
	UPROPERTY(VisibleAnywhere, Category = "Model") TArray<bool> HasTextureSet;
	/** Whether this build ships the index's 4k set (FaceTextures4k: albedo, normal and cavity at 4096, fetched after the first view) */
	UPROPERTY(VisibleAnywhere, Category = "Model") TArray<bool> HasTextureSet4k;
	/** Skin parameters the Creator resets to the material's defaults and then overrides per face texture index */
	UPROPERTY() TArray<FName> OverrideParameterNames;
	UPROPERTY() TArray<FMwhSkinParameterOverrides> ParameterOverrides;
};

/** One face texture index: the high-frequency albedo (linear, the stored 8-bit values), normal, cavity and the LF complement */
UCLASS()
class METAWEBHUMAN_API UMwhFaceTextureSet : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, Category = "Texture") int32 Index = 0;
	UPROPERTY(VisibleAnywhere, Category = "Texture") TObjectPtr<UTexture2D> Albedo;
	UPROPERTY(VisibleAnywhere, Category = "Texture") TObjectPtr<UTexture2D> Normal;
	UPROPERTY(VisibleAnywhere, Category = "Texture") TObjectPtr<UTexture2D> Cavity;
	/** Low-frequency complement of this index, Resolution^2 RGB uint16 (range in UMwhSkinModel::Textures) */
	UPROPERTY() TArray<uint16> LFComplement;
};

/**
 * One face texture index's animated maps, the Creator's wrinkle maps (three animated albedo and three wrinkle normal maps,
 * which its rig's animated map outputs blend in by region during expressions). Fetched when the animation preview first
 * plays a face clip on a face with this index, not with the texture set.
 *
 * Albedo: the Creator synthesizes each map's delta for the tone (SynthesizeAlbedoAnimatedDelta) and binds 0.5 + 2 * delta
 * clamped to [0, 1]; delta = gain_LF * LF + gain_HF * HF, both decoded from their stored ranges, LF resized (cubic) to the
 * map. Here HF is a texture (the cloud's 2k map at 1k, linear) and the material adds the LF image computed for the tone
 * (MwhSkinSynthesis::ComputeAnimated). Normals: the Creator binds the selected wrinkle normal deltas as they are.
 */
UCLASS()
class METAWEBHUMAN_API UMwhFaceAnimatedMaps : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, Category = "Texture") int32 Index = 0;
	/** The three animated albedo maps' high frequency (the stored 8-bit values, linear) */
	UPROPERTY(VisibleAnywhere, Category = "Texture") TArray<TObjectPtr<UTexture2D>> ColorHF;
	/** The three wrinkle normal maps (the Creator's animated normal deltas: 0.5 + delta / 2) */
	UPROPERTY(VisibleAnywhere, Category = "Texture") TArray<TObjectPtr<UTexture2D>> NormalDelta;
	/** The three animated albedo maps' low frequency: per map Resolution^2 RGB uint16 (UMwhSkinModel::Resolution) */
	UPROPERTY() TArray<uint16> ColorLF;
	/** Per map: the value ranges the low and high frequency decode with (value = min + stored * (max - min)) */
	UPROPERTY() TArray<FVector3f> LFRangeMin;
	UPROPERTY() TArray<FVector3f> LFRangeMax;
	UPROPERTY() TArray<FVector3f> HFRangeMin;
	UPROPERTY() TArray<FVector3f> HFRangeMax;
};

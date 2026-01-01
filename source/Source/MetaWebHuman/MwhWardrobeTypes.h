#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "MwhWardrobeTypes.generated.h"

class UGroomBindingAsset;
class UMwhHairSimAsset;
class USkeletalMesh;
class UTexture2D;

/*
 * The MetaHuman Creator's wardrobe as runtime data: its grooms (hair, eyebrows, eyelashes, beards, mustaches, peach fuzz)
 * and its outfits, each with the runtime material parameters its wardrobe item's pipeline exposes (names as the Creator's
 * own tables have them, so a preset's values apply by name). The editor tools write these assets (MwhEditor,
 * MwhWardrobeData); every groom and outfit is a soft reference, loaded when it is picked.
 */

/** The Creator's groom slots, in its wardrobe's order */
UENUM()
enum class EMwhGroomSlot : uint8 { Hair, Eyebrows, Eyelashes, Beard, Mustache, Peachfuzz };

namespace MwhWardrobe
{
	constexpr int32 NumGroomSlots = 6;
	/** The Creator's slot name ("Hair", "Eyebrows", ...) */
	METAWEBHUMAN_API const TCHAR* SlotName(EMwhGroomSlot Slot);
	/** INDEX_NONE for a name that is not a groom slot */
	METAWEBHUMAN_API int32 SlotFromName(const FString& Name);
}

UENUM()
enum class EMwhMaterialParamType : uint8 { Toggle, Scalar, Vector, Texture };

/** One runtime material parameter of a wardrobe item (the Creator's FMetaHumanMaterialParameter, as data) */
USTRUCT()
struct FMwhMaterialParam
{
	GENERATED_BODY()

	/** The instance parameter's name: what presets store and the panels show */
	UPROPERTY() FName Name;
	/** The material parameter it sets */
	UPROPERTY() FName MaterialParam;
	UPROPERTY() EMwhMaterialParamType Type = EMwhMaterialParamType::Scalar;
	/** The material slots it applies to (by slot name); empty: every slot */
	UPROPERTY() TArray<FName> Slots;
	/** Or the material slots by index (the Creator's SlotIndices target: an outfit's sizes name their slots differently) */
	UPROPERTY() TArray<int32> SlotIndices;
	/** The panel section (the Creator's GroomCategory: Default, Ombre, Highlights, Regions, ...) */
	UPROPERTY() FString Category;
	UPROPERTY() float Min = 0.f;
	UPROPERTY() float Max = 1.f;
	/** Parameters that share one 2D colour picker (the Creator's ColorPickerID) and the axis this one is (0 U, 1 V) */
	UPROPERTY() FString ColorPicker;
	UPROPERTY() int32 ColorPickerChannel = INDEX_NONE;
};

/** A value of one material parameter */
USTRUCT()
struct FMwhParamValue
{
	GENERATED_BODY()

	UPROPERTY() FName Name;
	/** Scalar, or 0/1 for a toggle */
	UPROPERTY() float Scalar = 0.f;
	UPROPERTY() FLinearColor Color = FLinearColor::White;
	UPROPERTY() FSoftObjectPath Texture;
};

/** A parameter table shared by the wardrobe items whose pipeline has the same table */
USTRUCT()
struct FMwhParamTable
{
	GENERATED_BODY()

	UPROPERTY() TArray<FMwhMaterialParam> Params;
};

/** One groom of the Creator's wardrobe (a wardrobe item whose principal asset is a groom binding) */
USTRUCT()
struct FMwhGroomItem
{
	GENERATED_BODY()

	/** The groom's name (Hair_S_Coil): what presets and scripts use */
	UPROPERTY() FString Name;
	/** The Creator's tile name (Short Coil) */
	UPROPERTY() FString DisplayName;
	UPROPERTY() EMwhGroomSlot Slot = EMwhGroomSlot::Hair;
	/** Bound to the live face mesh; its groom (and the groom's materials and cards) load with it */
	UPROPERTY() TSoftObjectPtr<UGroomBindingAsset> Binding;
	UPROPERTY() TSoftObjectPtr<UTexture2D> Thumbnail;
	/** UMwhGroomLibrary::ParamTables */
	UPROPERTY() int32 ParamTable = INDEX_NONE;
	/** What the item's pipeline sets on the materials before any instance value (the highlights mask and its root distance) */
	UPROPERTY() TArray<FMwhParamValue> InitialValues;
	/** Level 0 strands as the source groom has them, and whether it has cards and simulates in the Creator */
	UPROPERTY() int32 Curves = 0;
	UPROPERTY() int32 Points = 0;
	UPROPERTY() bool bHasCards = false;
	UPROPERTY() bool bSimulation = false;
	/** The groom baked into a texture the face material draws (its pipeline's BakedGroomTexture: the face's <Slot>AttributeMap),
	 *  from face LOD TextureMinLod on, or from LOD 0 with Always Use Hair Cards when its LOD transition goes to a texture
	 *  (bTextureWithCards: the Creator's StrandsToCardsAndTextureToTexture, StrandsToCardsAndTextureToMeshToTexture and
	 *  StrandsToTexture). None: the slot's default texture */
	UPROPERTY() TSoftObjectPtr<UTexture2D> BakedTexture;
	UPROPERTY() int32 TextureMinLod = 5;
	UPROPERTY() bool bTextureWithCards = false;
	/** What the MwhHairSim plugin's CPU solver needs to simulate this groom where Epic's Niagara solver cannot run (the browser):
	 *  built from the binding (-run=MwhHairSimBuild -Beside, beside the binding, so it is fetched with the groom's folder) and
	 *  linked here by MwhWardrobeData -Mode=HairSim. None: the groom does not simulate */
	UPROPERTY() TSoftObjectPtr<UMwhHairSimAsset> SimAsset;
};

/** Every groom of the Creator's wardrobe, by slot, with their parameter tables (loaded at start: soft references only) */
UCLASS()
class METAWEBHUMAN_API UMwhGroomLibrary : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY() TArray<FMwhGroomItem> Items;
	UPROPERTY() TArray<FMwhParamTable> ParamTables;
	/** The Creator's eyelash types (EMwhEyelashesType) and the eyelash groom each picks (its EyelashesTypeToAssetPath) */
	UPROPERTY() TMap<uint8, FString> EyelashTypeToItem;
	/** The 2D colour pickers' images by ColorPicker id (Hair Color, Ombre, Highlights) */
	UPROPERTY() TMap<FString, TSoftObjectPtr<UTexture2D>> ColorPickerImages;

	int32 IndexOf(const FString& Name) const;
	const FMwhGroomItem* Find(const FString& Name) const;
	const FMwhParamTable* TableOf(const FMwhGroomItem& Item) const;
};

/** One value per render vertex of a mesh LOD */
USTRUCT()
struct FMwhLodVertexBytes
{
	GENERATED_BODY()

	UPROPERTY() TArray<uint8> Values;
};

/**
 * One size of an outfit, loaded when it is worn: the Creator's cloth for one of its source bodies as a skeletal mesh on the
 * body's skeleton, and the RBF that resizes it from that source body to any MetaHuman (the outfit asset's interpolation
 * data, its samples mapped onto the live MetaHuman's render vertices)
 */
UCLASS()
class METAWEBHUMAN_API UMwhOutfitSizeData : public UDataAsset
{
	GENERATED_BODY()

public:
	/** Every LOD keeps a CPU copy of its vertex buffers (the fit writes them) */
	UPROPERTY() TObjectPtr<USkeletalMesh> Mesh;
	/** Per RBF sample: the live MetaHuman's LOD0 render vertex it reads (face mesh: the index | FaceSampleBit; body mesh: the
	 *  index) and the source body's position there (mesh space, cm) */
	UPROPERTY() TArray<int32> SampleVertices;
	UPROPERTY() TArray<FVector3f> SampleRestPositions;
	/** The RBF's inverted system, (samples + 4)^2 floats, row-major (as FRBFInterpolation stores it) */
	UPROPERTY() TArray<float> Weights;
	/** Per LOD, per render vertex of Mesh: the cloth's skin weight relax selection (its weight map named by the cloth's
	 *  "RenderVertices::RelaxSkinWeightsSelection" property, 0-255): where the Creator's resize graph relaxes the transferred
	 *  skin weights (above 0). Empty: no selection, no relaxing */
	UPROPERTY() TArray<FMwhLodVertexBytes> RelaxSelection;
	/** This size's own hidden-face map of the body (a legacy garment's: made from the size's mesh against the body it was cut for, so the skin
	 *  under what the size covers is culled, as the Creator's garments' maps do; MwhWardrobeData -Mode=LegacyHidden). Loaded with the size.
	 *  None: the outfit's BodyHiddenFaces, if any */
	UPROPERTY() TObjectPtr<UTexture2D> BodyHiddenFaces;

	static constexpr int32 FaceSampleBit = 1 << 30;
};

USTRUCT()
struct FMwhOutfitSize
{
	GENERATED_BODY()

	UPROPERTY() FString Name;
	/** The source body's measurements (which size fits a body best) */
	UPROPERTY() TMap<FString, float> Measurements;
	/** A legacy garment's size (the content round): the source body's positions at the outfit's DescriptorVertices, in the order of
	 *  those; the size the live body is nearest to (sum of squared distances at them) is the one worn. Empty: Measurements decide */
	UPROPERTY() TArray<FVector3f> Descriptor;
	UPROPERTY() TSoftObjectPtr<UMwhOutfitSizeData> Data;
};

/** A named set of values for an outfit's parameters (a legacy garment's colour look: the colours one of the old Creator's
 *  characters wore it in) */
USTRUCT()
struct FMwhOutfitLook
{
	GENERATED_BODY()

	UPROPERTY() FString Name;
	UPROPERTY() TArray<FMwhParamValue> Values;
};

/** One outfit of the Creator's wardrobe (the Core Data garment, or an outfit of an installed sample) */
UCLASS()
class METAWEBHUMAN_API UMwhOutfit : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY() FString Name;
	UPROPERTY() TArray<FMwhOutfitSize> Sizes;
	/** The Creator's hidden-face maps: skin under the outfit is culled (body and head skin materials, HideMask*) */
	UPROPERTY() TSoftObjectPtr<UTexture2D> BodyHiddenFaces;
	UPROPERTY() TSoftObjectPtr<UTexture2D> HeadHiddenFaces;
	/** HideMaskMaxCullValue, HideMaskMinKeepValue, HideMaskMaxShrinkDistance */
	UPROPERTY() FVector3f HiddenFaceSettings = FVector3f(0.1f, 0.9f, 0.f);
	/** The Creator's resize graph's skin weight relaxation (its variables SmoothingIterations and SmoothingFactor; 0
	 *  iterations when its RelaxSkinWeights is off) */
	UPROPERTY() int32 RelaxIterations = 0;
	UPROPERTY() float RelaxFactor = 0.5f;
	/** The face LOD the Creator's merged head-and-body mesh takes with the body's LOD0 (the skin weights come from both) */
	UPROPERTY() int32 MergedFaceLod = 1;
	UPROPERTY() FMwhParamTable Params;
	/** Values the Creator's pipeline starts the outfit with (before a preset's) */
	UPROPERTY() TArray<FMwhParamValue> InitialValues;
	/** A legacy garment (the old web Creator's clothes, made for one of its 18 body types): "Top", "Bottom", "Shoes", or "Set" for the
	 *  garments a legacy preset wears as one mesh. Empty: the Creator's own */
	UPROPERTY() FString LegacySlot;
	/** The body vertices (LOD0 render vertices) whose positions the sizes' Descriptors hold */
	UPROPERTY() TArray<int32> DescriptorVertices;
	/** Package folders (besides the size's own) fetched ahead with a size: a legacy garment's shared materials and textures */
	UPROPERTY() TArray<FString> PrefetchFolders;
	/** A legacy garment skins with its own authored weights (re-indexed to the body's bones) instead of the body's, transferred from the
	 *  closest point (the Creator's own outfit): the old garments were skinned by hand to the same skeleton */
	UPROPERTY() bool bOwnSkinWeights = false;
	/** The distance (cm) the fitted garment keeps off the body's surface where the RBF leaves it nearer (0: none) */
	UPROPERTY() float ClearanceCm = 0.f;
	/** Material slots of the mesh that skin with the garment's own authored weights alone (a legacy top: cut for an arm that hangs, its sleeve and torso
	 *  are rigged to meet at the underarm, where the weights transferred from the body's closest point jump from torso to arm and tear the cloth with the arms
	 *  raised; the skin under it is culled by the size's hidden-face map, so the body's corrective joints need not be followed). The other slots skin with
	 *  the weights transferred from the body (blended with the garment's own where it hangs away from it) */
	UPROPERTY() TArray<int32> OwnWeightSlots;
	/** The colour looks found among the characters that wore this garment (the panel's variants) */
	UPROPERTY() TArray<FMwhOutfitLook> Looks;
};

/** The outfits the Wardrobe panel offers (soft references: each loads when it is picked) */
USTRUCT()
struct FMwhOutfitItem
{
	GENERATED_BODY()

	UPROPERTY() FString Name;
	UPROPERTY() FString DisplayName;
	UPROPERTY() TSoftObjectPtr<UMwhOutfit> Outfit;
	UPROPERTY() TSoftObjectPtr<UTexture2D> Thumbnail;
	/** Where it comes from (Core Data, a sample) */
	UPROPERTY() FString Source;
};

UCLASS()
class METAWEBHUMAN_API UMwhOutfitLibrary : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY() TArray<FMwhOutfitItem> Items;

	int32 IndexOf(const FString& Name) const;
};

/** One worn item and the instance values it has (the parameters not listed keep the item's own values) */
USTRUCT()
struct FMwhWornItem
{
	GENERATED_BODY()

	/** Empty: nothing in this slot */
	UPROPERTY() FString Item;
	UPROPERTY() TArray<FMwhParamValue> Values;

	const FMwhParamValue* Find(FName Name) const;
	void Set(const FMwhParamValue& Value);
};

/** What a MetaHuman wears: a groom per slot, an outfit, and the Creator's viewport switch for hair cards */
USTRUCT()
struct FMwhWardrobeSettings
{
	GENERATED_BODY()

	/** By EMwhGroomSlot (NumGroomSlots entries) */
	UPROPERTY() TArray<FMwhWornItem> Grooms;
	UPROPERTY() FMwhWornItem Outfit;
	/** The outfit size to wear (empty: the size the Creator picks for the body) */
	UPROPERTY() FString OutfitSize;
	/** The Creator's "Always Use Hair Cards": every groom draws its cards, the eyelash groom is replaced by the card lashes */
	UPROPERTY() bool bAlwaysUseHairCards = false;
	/** True once a preset (or the user) set it: a preset without wardrobe data leaves the current one */
	UPROPERTY() bool bValid = false;

	FMwhWornItem& Groom(EMwhGroomSlot Slot);
	const FMwhWornItem& Groom(EMwhGroomSlot Slot) const;
};

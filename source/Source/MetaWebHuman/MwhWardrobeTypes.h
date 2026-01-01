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
	/** A garment that hangs (UMwhOutfit::bDrapes): how much of its own skin weights each render vertex takes, per LOD, and each particle of its cloth (0: the body's,
	 *  transferred, where it is fitted; 255: its own, where it hangs) */
	UPROPERTY() TArray<FMwhLodVertexBytes> OwnShare;
	UPROPERTY() TArray<uint8> ParticleOwnShare;
	/** An outer garment that hangs open (a coat): how deep each render vertex of LOD 0 lies in from the garment's open edges, less how far that edge opens when the cloth
	 *  swings (mm; 255: that or more). What lies under a deep vertex is never seen, and is not drawn (mwh.Outfit.CoatCoverMm) */
	UPROPERTY() TArray<uint8> CoverDepth;
	/** Cloth folded back on itself (pleats): how many of its simulation mesh's triangles, from the first on, make its normals (UMwhGarmentComponent); 0: all */
	UPROPERTY() int32 ClothNormalTriangles = 0;
	/** ... and per render vertex of LOD 0 the simulation triangle of the panel it lies on (0xFFFF: the one the engine bound it to, the nearest of all); empty: every vertex */
	UPROPERTY() TArray<uint16> ClothTriangles;
	/** Cloth drawn from ClothRides triangles of its simulation a vertex, weighted (a coarse simulation, smooth folds): per render vertex of LOD 0 their particles, three each
	 *  (0xFFFF: the vertex is skinned), and their weights (of 255). The mesh's mapping has the room for them (its clothing asset's bUseMultipleInfluences); empty: as the engine
	 *  bound it */
	UPROPERTY() TArray<uint16> ClothRide;
	UPROPERTY() TArray<uint8> ClothRideWeight;
	static constexpr int32 ClothRides = 5;
	/** Pleats of which only the knife edges are simulated (MwhOutfitFit::FPleats): per row and pleat five particles; how wide a face is by its folded-under panel, how far in a fold
	 *  lies shut and open (cm); the triangles that are simulated in place of the simulation mesh's own. Empty: every particle is simulated */
	UPROPERTY() TArray<uint16> ClothFolds;
	UPROPERTY() FVector3f ClothFoldRule = FVector3f::ZeroVector;
	UPROPERTY() TArray<uint16> ClothRing;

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
	/** A garment that hangs free from the hips or the bust (the game's own skirt and dress): its cloth swings as far as its simulation mesh says, meets the legs and
	 *  the hands, and does not give way to the skinned garment when an arm goes up (AMwhLiveFace::ShapeDrapedLimits) */
	UPROPERTY() bool bDrapes = false;
	/** How the fitted part of a garment that hangs lies on a body (MwhOutfitFit::LieOnBody): its cloth is drawn out of its hollows, from one support to the next (Taut), and
	 *  its open edges keep this near the skin (EdgeGapCm; 0: as far off as the rest) */
	UPROPERTY() bool bTaut = false;
	UPROPERTY() float EdgeGapCm = 0.f;
	/** A sleeveless garment worn without the underwear's top: it would show in the armholes and beside the straps (AMwhLiveFace::UpdateCoveredUnderwear) */
	UPROPERTY() bool bHidesTopUnderwear = false;
	/** Its size goes by the body's shape between shoulder and knee wherever that lies in height (DescriptorVertices lie there then), not by the height first: a hanging garment's length follows
	 *  the skin, but a skirt cut for a hip of 85 cm hangs badly on one of 103 (json: "size_by_shape") */
	UPROPERTY() bool bSizeByShape = false;
	/** A garment with sleeves of its own cut (a coat): they and the cloth round the armholes keep the garment's own weights however near the garment under it lies, and the weights
	 *  are smoothed there until no edge grows more than this many times in a pose (MwhOutfitFit::BoundWeightGradient); 0: they follow the garment under it (mwh.Outfit.SleeveGrowth) */
	UPROPERTY() float SleeveGrowth = 0.f;
	/** An outer garment that goes up with the arms (a cape): what lies deep under it (UMwhOutfitSizeData::CoverDepth) is left undrawn only while both hang; a coat's sleeves cover in every pose */
	UPROPERTY() bool bCoversWhileArmsAreDown = false;
	/** Its own values for mwh.Cloth.Drape.* by their last name (Bending, Iterations, ...); what is not here is the shared one's (mwh.Cloth.Drape.OwnSettings) */
	UPROPERTY() TMap<FString, float> Drape;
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

/** One worn item and the instance values it has (the parameters not listed keep the item's own values) */
USTRUCT()
struct FMwhWornItem
{
	GENERATED_BODY()

	/** Empty: nothing in this slot */
	UPROPERTY() FString Item;
	UPROPERTY() TArray<FMwhParamValue> Values;
	/** A garment's size (one of its outfit's Sizes by name; empty: the size the Creator picks for the body). Grooms have none.
	 *  (Last: a share link of format 1 is read against the JSON without it, MwhShareLink) */
	UPROPERTY() FString Size;

	const FMwhParamValue* Find(FName Name) const;
	void Set(const FMwhParamValue& Value);
};

/** The clothes a legacy preset wore in the old web Creator, in its colours: its top, bottom and shoes as the Wardrobe's own legacy garments, each worn on
 *  its layer with the preset's values (one tile of the Wardrobe's "Legacy preset outfits"; presets that wore the same clothes in the same colours share one) */
USTRUCT()
struct FMwhPresetOutfit
{
	GENERATED_BODY()

	/** The first preset that wore it (the tile's name) */
	UPROPERTY() FString Name;
	/** Every legacy preset that wore it, by name */
	UPROPERTY() TArray<FString> Presets;
	UPROPERTY() TSoftObjectPtr<UTexture2D> Thumbnail;
	/** The garments (legacy garment items: Crewneckt, Jeans, Boots ...) and their values, sizes empty (the body's) */
	UPROPERTY() TArray<FMwhWornItem> Parts;
};

UCLASS()
class METAWEBHUMAN_API UMwhOutfitLibrary : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY() TArray<FMwhOutfitItem> Items;
	/** The legacy presets' clothes as the Wardrobe offers them (MwhWardrobeData -Mode=PresetOutfits) */
	UPROPERTY() TArray<FMwhPresetOutfit> PresetOutfits;

	int32 IndexOf(const FString& Name) const;
	const FMwhPresetOutfit* FindPresetOutfit(const FString& Name) const;
};

/** What a MetaHuman wears: a groom per slot, its garments and underwear, and the Creator's viewport switch for hair cards */
USTRUCT()
struct FMwhWardrobeSettings
{
	GENERATED_BODY()

	/** By EMwhGroomSlot (NumGroomSlots entries) */
	UPROPERTY() TArray<FMwhWornItem> Grooms;
	/** Before cycle 6 the one outfit worn and its size: MwhWardrobe::Normalize moves them into Outfits (empty after) */
	UPROPERTY() FMwhWornItem Outfit;
	UPROPERTY() FString OutfitSize;
	/** The Creator's "Always Use Hair Cards": every groom draws its cards, the eyelash groom is replaced by the card lashes */
	UPROPERTY() bool bAlwaysUseHairCards = false;
	/** True once a preset (or the user) set it: a preset without wardrobe data leaves the current one */
	UPROPERTY() bool bValid = false;
	/** The garments worn and the Sports Set (the Creator's Outfits slot, which takes several items, each once): at most one item per layer,
	 *  a top, a bottom and shoes (a full outfit is a top and a bottom, a legacy set all three), kept so by MwhWardrobe::Wear; the Sports Set is
	 *  underwear, its print on the skin under the clothes. In the order worn. (Last: see Size) */
	UPROPERTY() TArray<FMwhWornItem> Outfits;
	/** Hair and garments worn before by this character, with the values (and a garment's size) they had when they came off: put on again, an item has them back, as the
	 *  Creator's instance keeps its values by item. The one that came off last is last. (Last: see Size; a share link leaves them out, MwhShareLink) */
	UPROPERTY() TArray<FMwhWornItem> Kept;

	/** An item comes off: its values are kept (nothing for one without any) */
	void Keep(const FMwhWornItem& Worn);
	/** An item goes on: the values it had when it came off (none kept: as it is) */
	void Recall(FMwhWornItem& Worn) const;

	FMwhWornItem& Groom(EMwhGroomSlot Slot);
	const FMwhWornItem& Groom(EMwhGroomSlot Slot) const;
	/** The worn entry of an outfit item (null: not worn) */
	FMwhWornItem* FindOutfit(const FString& Item);
	const FMwhWornItem* FindOutfit(const FString& Item) const;
	/** A garment is worn (anything of the Outfits but the Sports Set) */
	bool HasGarment() const;
	bool HasSportsSet() const;
};

namespace MwhWardrobe
{
	/** The garments worn at once, each on a layer of its own (its component, fit and cloth): a top (or a full outfit, or a legacy set), a bottom, shoes, and over them a coat */
	constexpr int32 NumOutfitLayers = 4;
	constexpr int32 LayerTop = 0;
	constexpr int32 LayerBottom = 1;
	constexpr int32 LayerShoes = 2;
	constexpr int32 LayerOuter = 3;
	/** Whether a garment of layer A lies over one of layer B: the outer garment over all, then the top, the bottom, the shoes (the layers' numbers are older than the coat) */
	constexpr bool LiesOver(int32 A, int32 B) { return A != B && (A == LayerOuter || (B != LayerOuter && A < B)); }
	/** The layers from the skin out: none lies over one after it */
	constexpr int32 LayersFromSkinOut[NumOutfitLayers] = { LayerShoes, LayerBottom, LayerTop, LayerOuter };
	/** Whether two items cannot be worn together although they are of different layers: a dress over a skirt, two hems that swing through each other */
	METAWEBHUMAN_API bool Excludes(const FString& A, const FString& B);
	/** The kinds of outfit items (KindOf) */
	METAWEBHUMAN_API extern const TCHAR* const KindOuter;
	METAWEBHUMAN_API extern const TCHAR* const KindTop;
	METAWEBHUMAN_API extern const TCHAR* const KindBottom;
	METAWEBHUMAN_API extern const TCHAR* const KindShoes;
	METAWEBHUMAN_API extern const TCHAR* const KindFull;
	METAWEBHUMAN_API extern const TCHAR* const KindSet;
	METAWEBHUMAN_API extern const TCHAR* const KindUnderwear;
	/** An outfit item's kind: the legacy garments' by name (the old web Creator's tops, bottoms and shoes), a legacy preset's clothes Set, anything
	 *  else Full (the Creator's own outfit, a top and a bottom in one); the Sports Set is Underwear */
	METAWEBHUMAN_API FString KindOf(const UMwhOutfitLibrary* Library, const FString& Item);
	/** The layer an item of the kind is worn on (INDEX_NONE: underwear, no garment) */
	METAWEBHUMAN_API int32 LayerOfKind(const FString& Kind);
	/** The layers an item of the kind takes (bit L: layer L): a full outfit the top's and the bottom's, a set all three */
	METAWEBHUMAN_API uint8 LayersOfKind(const FString& Kind);
	/** The item worn on a layer (null: none) */
	METAWEBHUMAN_API const FMwhWornItem* WornOnLayer(const FMwhWardrobeSettings& Wardrobe, const UMwhOutfitLibrary* Library, int32 Layer);
	METAWEBHUMAN_API FMwhWornItem* WornOnLayer(FMwhWardrobeSettings& Wardrobe, const UMwhOutfitLibrary* Library, int32 Layer);
	/** Data from before cycle 6 (one Outfit and its OutfitSize) into Outfits; a legacy preset's set as its garments (SetParts, the Sports Set under them, as
	 *  the old Creator's underwear was: cycle 7); then the Outfits kept by the rules of Wear (no item twice, one per layer) */
	METAWEBHUMAN_API void Normalize(FMwhWardrobeSettings& Wardrobe, const UMwhOutfitLibrary* Library);
	/**
	 * Puts an outfit item on by the wardrobe's rules: an item takes the layers of its kind from what wore them (a top replaces the top or the full outfit,
	 * a full outfit the top and the bottom, a set everything; a top keeps the bottom and shoes), the Sports Set is worn under the clothes; an item worn
	 * already is taken off when bToggle (the Creator's Toggle on its Outfits slot), else kept. Empty: every garment and the Sports Set off (the bare
	 * skin). False when nothing changed.
	 */
	METAWEBHUMAN_API bool Wear(FMwhWardrobeSettings& Wardrobe, const UMwhOutfitLibrary* Library, const FString& Item, bool bToggle);
	/** Takes the item off if it is worn (false: it was not) */
	METAWEBHUMAN_API bool TakeOff(FMwhWardrobeSettings& Wardrobe, const FString& Item);
	/**
	 * A legacy preset's set (its top, bottom and shoes as one mesh, named <body type>_<Top>_<Bottom>_<Shoes>) as the legacy garments it is made of, each with
	 * the set's values of its part ("Top Color 1" -> "Color 1"). False: the item is no set (or names a garment the table has not)
	 */
	METAWEBHUMAN_API bool SetParts(const FString& Item, const TArray<FMwhParamValue>& SetValues, TArray<FMwhWornItem>& OutParts);
	/** Every part of a legacy preset's outfit is worn, with its values (the tile shows selected) */
	METAWEBHUMAN_API bool IsPresetOutfitWorn(const FMwhWardrobeSettings& Wardrobe, const UMwhOutfitLibrary* Library, const FMwhPresetOutfit& Outfit);
	/** Puts a legacy preset's outfit on: each part on its layer by the rules of Wear, with its values (the other layers keep what they wear) */
	METAWEBHUMAN_API void WearParts(FMwhWardrobeSettings& Wardrobe, const UMwhOutfitLibrary* Library, TConstArrayView<FMwhWornItem> Parts);
	/** The name a tile shows for an outfit item (the library's, the legacy garments' in words: "Cargo Pants") */
	METAWEBHUMAN_API FString OutfitLabel(const UMwhOutfitLibrary* Library, const FString& Item);
	/** The panel's order of the kinds (Underwear, Full, Top, Bottom, Shoes, Set) */
	METAWEBHUMAN_API int32 KindOrder(const FString& Kind);
}

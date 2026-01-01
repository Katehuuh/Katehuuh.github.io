#pragma once

#include "Components/ActorComponent.h"
#include "Engine/TimerHandle.h"
#include "MwhCreatorTypes.h"
#include "MwhSkinSynthesis.h"
#include "UObject/SoftObjectPath.h"
#include "MwhFaceAppearance.generated.h"

class UMaterialInstanceDynamic;
class UMaterialInterface;
class USkeletalMeshComponent;
class UTexture;
class UTexture2D;
struct FStreamableHandle;

/** Which parts of a look changed (what the appliers must redo) */
namespace EMwhLookPart
{
	enum Type : uint32
	{
		SkinTone = 1 << 0,        // tone (U, V): the low-frequency image and the high-frequency matrix
		SkinTexture = 1 << 1,     // face texture index: that index's texture set (fetched on demand)
		SkinParameters = 1 << 2,  // accents, freckles, roughness, body tone, chest textures, per-index overrides
		Makeup = 1 << 3,
		Eyes = 1 << 4,
		Teeth = 1 << 5,
		Eyelashes = 1 << 6,
		All = 0xffffffff
	};
}

/**
 * The face's materials as the MetaHuman Creator's preview sets them up: one instance per mesh slot of the Creator's
 * own preview materials (copied into the project), and the Creator's parameter appliers rewritten for the runtime
 * (same parameter names and values). The skin albedo is synthesized in the skin material from the face texture set's
 * high-frequency albedo and a small low-frequency image computed here when the tone changes (MwhSkinSynthesis).
 * Textures the appliers pick by name (makeup masks, freckles, iris, eyelash masks, face texture sets) load on demand.
 */
UCLASS()
class METAWEBHUMAN_API UMwhFaceAppearance : public UActorComponent
{
	GENERATED_BODY()

	/** (CollectLater, when a rig is replaced) */
	friend class AMwhLiveFace;

public:
	UMwhFaceAppearance();

	/** Creates the material instances on the face mesh's slots and applies the look (its eyes read from the eye materials'
	 *  own values when bEyesFromMaterials: a new MetaHuman's eyes in the Creator) */
	bool Init(USkeletalMeshComponent* InFace, const FMwhFaceLook& InLook, bool bEyesFromMaterials, FString& OutError);

	/** Applies the parts of Look that differ from the current one (or the parts in Force) */
	void Apply(const FMwhFaceLook& InLook, uint32 Force = 0);
	const FMwhFaceLook& GetLook() const { return Look; }

	/** On-demand loads: true while a texture the look needs is still being fetched */
	bool IsLoading() const { return PendingLoads > 0 || WantedSet != INDEX_NONE || bUnpackingOwnMaps || !HeldLoads.IsEmpty(); }
	/** While held nothing is fetched: what the look asks for waits, the newest of each kind. The start holds it until it is known whose look is shown first
	 *  (the blank character's skin was 9 MB in front of the start's preset) */
	void HoldFetches(bool bHold);

	/** How a face texture index in the next Apply was picked. < 0 (the default): with a whole character, its set loads at once. Else in the panel, one
	 *  index among many that a slider or quick clicks pass: its set is fetched once this many seconds have gone by without another pick, one set at a
	 *  time, and a download no longer wanted stops (mwh.Skin.OneSetAtATime) */
	double SkinPickWait = -1.0;
	/** Drives the fetch of a face texture picked in the panel; every frame, cheap when idle */
	void TickSkinSet();
	/** The indices the panel's next step would ask for, the likeliest first: once the picked one is on the skin and has rested for a moment, their
	 *  bytes are fetched into the browser at a low priority, so that Previous and Next show at once (mwh.Skin.Neighbours). The next pick, or another
	 *  character, stops it. Natively nothing is fetched ahead */
	void FetchAhead(TArray<int32> Indices);
	/** The index whose set could not be fetched (INDEX_NONE: none): the skin still shows the one before */
	int32 GetFailedTextureIndex() const { return FailedSet; }
	void RetrySkinSet();
	/** The face texture index the skin shows now (the previous one stays until the new set has arrived) */
	int32 GetShownTextureIndex() const;

	const UMwhSkinModel* GetSkinModel() const { return SkinModel; }
	/** The tone picker's image (the tone model sampled over U, V; built once) */
	UTexture2D* GetToneSwatch();

	/** Timings (ms): the last tone update on the CPU, the last texture set fetch */
	double LastToneUpdateMs() const { return ToneUpdateMs; }
	double LastSetFetchMs() const { return SetFetchMs; }

	/**
	 * The skin's texture detail (the content round): the 2k set of the index is what loads and shows first (the start-up set's size
	 * does not change); once the first view is done the 4k set of the same index is fetched at the lowest priority and swapped in
	 * in one frame, albedo, normal, cavity and the tone's value ranges together. Auto (the default): 4k on the desktop renderer
	 * while the heap has the room; K2: never; K4: whenever the build has the set.
	 */
	enum class ESkinDetail : uint8 { Auto = 0, K2 = 1, K4 = 2 };
	static ESkinDetail GetSkinDetail();
	static void SetSkinDetail(ESkinDetail Detail);
	/** What Auto gives right now, and why not when it says no (the renderer tier, the heap) */
	static bool Auto4kAllowed(FString* OutWhy = nullptr);
	/** Drives the 4k set of the shown index: fetch (bMayFetch: the first view is done and nothing else is on its way), wait for its
	 *  textures, swap; or back to 2k when it is no longer wanted. Called every frame by the controller, cheap when idle.
	 *  bCameraNear: the camera is where the face's 4k maps show (the Creator's face framing or closer): Auto fetches the set only
	 *  then, and keeps it (and the set when it is on the skin) while the camera goes away, so no set is dropped and fetched again
	 *  by a camera that moves about the threshold. bGiveWay: another character is being put together: this one's fetch stops and
	 *  leaves it the link (the blocks that are in stay; mwh.Skin.DetailGivesWay) */
	void Drive4k(bool bMayFetch, bool bCameraNear = true, bool bGiveWay = false);
	/** The 4k set is on the skin now */
	bool IsShowing4k() const { return bShown4k; }
	/** The 4k set of the shown index is on its way (fetching, loading or waiting to swap) */
	bool Is4kPending() const { return Phase4k != EPhase4k::Idle && Phase4k != EPhase4k::Failed; }
	/** "4K skin: 12 of 49 MB" while it is fetched (empty when no 4k fetch is running) */
	FString FourKStatusText() const;

	/** Export: the maps on the skin now (the 4k set's when it is on the skin, else the 2k set's) and the tone made for them; false before
	 *  the first set has arrived */
	bool GetShownMaps(UTexture2D*& OutAlbedo, UTexture2D*& OutNormal, UTexture2D*& OutCavity, FMwhSkinTone& OutTone, int32& OutIndex) const;

	/** Export: what the skin does not have at hand: the animated maps of a face texture index (not put on the skin), and the coverage of the eyelashes picked
	 *  (Short Sparse's when none is). Then gets null for one that is not in this build */
	void WithExportMaps(int32 Index, TFunction<void(UMwhFaceAnimatedMaps*, UTexture2D*)> Then);
	/** Export: the normal maps the eyes and the teeth show now (null: none) */
	void GetEyeAndTeethNormals(UTexture2D*& OutEyes, UTexture2D*& OutTeeth) const;
	/** The materials the export makes base colours of (MwhExportBake.h): the head's at LOD 0, the left eye's, the teeth's; null before they are there */
	const UMaterialInstanceDynamic* GetHeadMaterial() const { return Skin.IsValidIndex(0) ? Skin[0].Get() : nullptr; }
	const UMaterialInstanceDynamic* GetEyeMaterial() const { return EyeLeft.Get(); }
	const UMaterialInstanceDynamic* GetTeethMaterial() const { return Teeth.Get(); }

	/** The 2k texture set of an index loaded for its data (the legacy import's tone projection reads its low-frequency complement; the
	 *  skin loads the same set when the index is applied, so nothing is fetched twice); Then gets null when it cannot be loaded */
	void WithTextureSet(int32 Index, TFunction<void(UMwhFaceTextureSet*)> Then);

	/** Writes every material parameter this component set, per slot, as JSON (compared with the Creator's own appliers) */
	bool DumpParameters(const FString& File) const;

	/** Native checks only: show a precomputed albedo (sRGB) instead of the in-material synthesis */
	void SetReferenceAlbedo(UTexture2D* Albedo);

	/** The visitor's own maps (Texture & Material Overrides): unpacks the files the look names and puts them on the skin in place of the
	 *  character's, or takes them off. Every frame, cheap when there are none. The body takes its own from GetOwnMaps (by MwhSkinMaps::EMap, null: none) when
	 *  the number changes */
	void TickOwnMaps();
	const TArray<TObjectPtr<UTexture2D>>& GetOwnMaps() const { return OwnMaps; }
	uint32 GetOwnMapsSerial() const { return OwnMapsSerial; }
	/** The look names a file for this map that could not be unpacked (one in a character file: a picked file is unpacked before the look names it) */
	bool IsOwnMapDamaged(int32 Map) const { return HeldOwnKeys.IsValidIndex(Map) && !HeldOwnKeys[Map].IsEmpty() && !HeldOwnMaps[Map]; }
	/** The files of those maps, once each time they are tried: empty while others are still being unpacked */
	TArray<FString> TakeOwnMapsDamaged() { return bUnpackingOwnMaps ? TArray<FString>() : MoveTemp(OwnMapsDamaged); }

	/** The card eyelashes' lower-LOD opacity: 0 while groom eyelashes draw (the Creator's), 1 with cards */
	void SetEyelashCardOpacity(float Opacity);
	float GetEyelashCardOpacity() const { return EyelashCardOpacity; }

	/** Clothing on the skin: an outfit's hidden-face map (null: none) with its cull, keep and shrink values */
	void SetClothing(UTexture* HiddenFaces, const FVector3f& HiddenFaceSettings);

	/** The Creator's Clay preview material (the skin material's ClayMaterial switch): the Creator turns it on while the body is
	 *  reshaped with an outfit worn */
	void SetClay(bool bClay);

	/** The Creator's Topology preview material (its Default): the grey textured head, eyes and teeth in place of the skin, eye and teeth materials,
	 *  the lacrimal fluid, the eye shell and the eyelash cards hidden. Off puts the skin's materials back */
	void SetTopology(bool bOn);

	/** What a groom slot puts on the face material (the Creator's groom pipeline, SetFaceMaterialParameters) */
	struct FBakedGroom
	{
		/** The baked texture (none: the material's default) and the first face LOD it shows on */
		UTexture* Texture = nullptr;
		int32 FirstLod = 0;
		TArray<TPair<FName, float>> Scalars;
		TArray<TPair<FName, FLinearColor>> Vectors;
		/** (a null texture: the material's own) */
		TArray<TPair<FName, UTexture*>> Textures;
		/** Parameters set back to the material's own values (the worn item has no value for them) */
		TArray<FName> ScalarDefaults;
		TArray<FName> VectorDefaults;
	};
	/** A slot's baked groom on the skin's LOD instances: <Slot>AttributeMap is the texture on the LODs from FirstLod on and the
	 *  material's default below (and everywhere without a texture), with the slot's colour parameters; false when the skin
	 *  material has no such slot */
	bool SetBakedGroom(const FString& SlotName, const FBakedGroom& Groom);

	/**
	 * The Creator's animated maps (its wrinkle maps: three animated albedo and three wrinkle normal maps, blended in by the face
	 * rig's animated map outputs, which reach the skin material as material curves) of the shown face texture index. Asked for
	 * while the animation preview plays a face clip (bWanted): fetched then, not with the texture set, and kept for that index.
	 * mwh.Skin.AnimatedMaps 0 shows the Creator's flat placeholders instead (no wrinkles).
	 */
	void SetAnimatedMapsWanted(bool bWanted);
	/** The index whose animated maps the skin shows (INDEX_NONE: none) */
	int32 GetShownAnimatedIndex() const;
	/** The animated maps on their way (the loading sign names them), and for how long */
	bool IsAnimatedMapsLoading() const;
	double AnimatedMapsLoadingSeconds() const;
	/** The animated map weights on the LOD0 skin instance above 0.01 (the rig's mask multipliers), for checks */
	FString DescribeAnimatedMapWeights() const;

private:
	enum class EPhase4k : uint8 { Idle, Fetching, Loading, Waiting, Failed };
	/** Whether this index's 4k set is wanted now (the choice, the build, the heap) */
	bool Wants4k(int32 Index) const;
	void Cancel4k();
	void Swap4kIn(UMwhFaceTextureSet* Set);
	/** The last Drive4k's camera: near the face or not (Auto) */
	bool bCameraNear4k = true;
	/** The 2k textures and ranges back on the skin (the 4k set no longer wanted) */
	void Show2k();
	/** A texture set's albedo (unless a reference albedo is shown), normal and cavity on every skin instance */
	void BindSetMaps(const UMwhFaceTextureSet& Set);

	/** The own map of that kind on the skin (null: none) */
	UTexture2D* OwnMap(int32 Map) const { return OwnMaps.IsValidIndex(Map) ? OwnMaps[Map].Get() : nullptr; }
	/** After OwnMaps changed: the skin's maps bound again, the own ones in place of the character's */
	void ApplyOwnMaps();
	/** The own maps of the neck and chest over the ones just bound */
	void BindOwnChestMaps();
	/** The own animated maps over the ones just bound (or over the flat placeholders) */
	void BindOwnAnimatedMaps();
	/** The files' textures by map, and their keys: they stay while the overrides are switched off */
	UPROPERTY(Transient) TArray<TObjectPtr<UTexture2D>> HeldOwnMaps;
	TArray<FString> HeldOwnKeys;
	TArray<FString> OwnMapsDamaged;
	/** The ones in use */
	UPROPERTY(Transient) TArray<TObjectPtr<UTexture2D>> OwnMaps;
	uint32 OwnMapsSerial = 0;
	bool bUnpackingOwnMaps = false;
	bool bOwnAnimated = false;

	void ApplyAnimatedMaps();
	/** The animated albedo maps' low frequency and offsets for the tone */
	void ApplyAnimatedTone();
	/** The skin back to the Creator's flat placeholders (the maps stay loaded) */
	void HideAnimatedMaps();
	void ApplySkinTone();
	void ApplySkinTexture();
	/** The engine's load of an index's 2k set, and the set on the skin when it is in */
	void LoadSkinSet(int32 Index);
	void ShowSkinSet(UMwhFaceTextureSet* Set);
	void FailSkinSet(int32 Index, const TCHAR* Why);
	void DropSkinSetFetch();
	/** Drives FetchAhead's downloads, one after the other */
	void TickSkinAhead();
	void DropSkinAhead();
	/** A texture set left the skin: collected two seconds after the last change, and at the latest two seconds after the eighth one */
	void CollectLater();
	void ApplySkinParameters();
	void ApplyMakeup();
	void ApplyEyes();
	void ApplyTeeth();
	void ApplyEyelashes();

	/**
	 * Runs Then with the loaded objects once every path is loaded (at once when they are). A newer request under the same
	 * Role replaces an older one that has not arrived yet (its Then never runs).
	 */
	void WithAssets(FName Role, const TArray<FSoftObjectPath>& Paths, TFunction<void(const TArray<UObject*>&)> Then);

	void ForEachSkin(TFunctionRef<void(UMaterialInstanceDynamic*)> Fn) const;
	UMaterialInstanceDynamic* MakeInstance(const TCHAR* ParentPath, FName Slot, FString& OutError);
	/** The Creator's default eye settings: the eye materials' own parameter values */
	void ReadDefaultEyes(FMwhEyesSettings& Out) const;

	UPROPERTY(Transient) TObjectPtr<USkeletalMeshComponent> Face;
	UPROPERTY(Transient) TArray<TObjectPtr<UMaterialInstanceDynamic>> Skin;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> EyeLeft;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> EyeRight;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> EyeShell;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> LacrimalFluid;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> Teeth;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> Eyelashes;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> EyelashesHiLods;
	UPROPERTY(Transient) TObjectPtr<UMaterialInterface> Hide;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> GrayHead;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> GrayEyes;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> GrayTeeth;
	bool bTopology = false;
	UPROPERTY(Transient) TObjectPtr<UMwhSkinModel> SkinModel;
	/** The set the skin shows, and the one being fetched */
	UPROPERTY(Transient) TObjectPtr<UMwhFaceTextureSet> ShownSet;
	/** The 4k set of ShownSet's index, once loaded; bShown4k: its textures are the ones on the skin (ShownSet keeps the index and
	 *  the low-frequency complement) */
	UPROPERTY(Transient) TObjectPtr<UMwhFaceTextureSet> ShownSet4k;
	bool bShown4k = false;
	EPhase4k Phase4k = EPhase4k::Idle;
	TSharedPtr<FStreamableHandle> Load4k;
	int32 Index4k = INDEX_NONE;
	int32 Job4k = 0;
	double Phase4kSince = 0.0;
	double SetArrivedAt = 0.0;
	double RetryAt4k = 0.0;
	int32 Frames4kWaited = 0;
	UPROPERTY(Transient) TObjectPtr<UTexture2D> LFTexture;
	UPROPERTY(Transient) TObjectPtr<UTexture2D> ToneSwatch;
	/** The animated maps the skin shows (or holds hidden; their low-frequency images for the tone are tiles 1-3 of LFTexture) */
	UPROPERTY(Transient) TObjectPtr<UMwhFaceAnimatedMaps> ShownAnimated;
	bool bAnimatedWanted = false;
	/** mwh.Skin.AnimatedMaps as last seen */
	bool bAnimatedOn = true;
	bool bAnimatedBound = false;
	double AnimatedRequestedAt = 0.0;

	FMwhFaceLook Look;
	/** The tone half whose chest texture is on the skin (0: none of ours yet; UMwhBodyAppearance::GainU) */
	int32 ShownChestTone = 0;
	/** "Use Texture Override" is on (the Creator's: while the body's base colour is the visitor's own); it changes together with the chest's textures */
	bool bOwnBodyColorShown = false;
	/** The character's own chest textures, in memory under the visitor's: every change of a skin parameter binds them anew, and without this each step of a
	 *  slider's drag would load them again */
	UPROPERTY(Transient) TArray<TObjectPtr<UObject>> CharacterChest;
	bool bInitialized = false;
	/** Per role: the load in flight (released when it lands or a newer request replaces it) */
	TMap<FName, TSharedPtr<FStreamableHandle>> Loads;
	int32 PendingLoads = 0;
	/** HoldFetches: on, and what waits (by WithAssets' role) */
	bool bFetchesHeld = false;
	TMap<FName, TFunction<void()>> HeldLoads;
	double SetRequestedAt = 0.0;
	/** The index whose 2k set is still to come (INDEX_NONE: the skin shows the look's), whether it is to load at once, else when its fetch may start; the
	 *  download of its bytes (MwhWebPrefetch) and the index of that; the index the engine is loading now; the index that failed */
	int32 WantedSet = INDEX_NONE;
	bool bWantedAtOnce = true;
	double WantedSetFrom = 0.0;
	int32 SetJob = 0;
	int32 SetJobIndex = INDEX_NONE;
	int32 LoadingSet = INDEX_NONE;
	int32 FailedSet = INDEX_NONE;
	/** When a drag last had a set fetched on its way (mwh.Skin.FollowDrag) */
	double FollowedAt = 0.0;
	/** FetchAhead: the indices still to fetch, from when on, the download running and its index */
	TArray<int32> AheadSets;
	double AheadFrom = 0.0;
	int32 AheadJob = 0;
	int32 AheadIndex = INDEX_NONE;
	/** Texture sets that left the skin since the last collection */
	int32 SetsToCollect = 0;
	double ToneUpdateMs = 0.0;
	double SetFetchMs = 0.0;
	FMwhSkinTone Tone;
	bool bReferenceAlbedo = false;
	float EyelashCardOpacity = 1.f;
	/** Replaced texture sets (12 MB each, not streamed) are collected once browsing pauses, not at the engine's next
	    periodic collection a minute later */
	FTimerHandle CollectTimer;
};

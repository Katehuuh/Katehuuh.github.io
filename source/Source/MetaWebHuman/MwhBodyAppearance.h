#pragma once

#include "Components/ActorComponent.h"
#include "MwhCreatorTypes.h"
#include "MwhBodyAppearance.generated.h"

class UMaterialInstanceDynamic;
class UMaterialInterface;
class USkeletalMeshComponent;
class UTexture;
class UTexture2D;
struct FStreamableHandle;

/**
 * The body's material as the MetaHuman Creator's preview sets it up: one instance of the Creator's body preview material
 * (copied into the project as an instance of the head skin material with the Creator's own albedo path) and its body
 * appliers rewritten for the runtime (same parameter names and values): the tone as bias and gain over the tone half's
 * albedo, the surface maps of the body texture index, the underwear, roughness, palms and nails. Textures load on demand.
 */
UCLASS()
class METAWEBHUMAN_API UMwhBodyAppearance : public UActorComponent
{
	GENERATED_BODY()

public:
	UMwhBodyAppearance();

	/** Creates the instance on every slot of the body mesh and applies the skin; the skin model gives the tone colour */
	bool Init(USkeletalMeshComponent* InBody, UMaterialInterface* Parent, const UMwhSkinModel* InSkinModel, const FMwhSkinProperties& Skin,
		FString& OutError);

	/** Applies the parts of the skin that differ from the current ones (everything when bForce) */
	void Apply(const FMwhSkinProperties& Skin, bool bForce = false);

	/** Export: the normal map the body shows now (null: none yet) */
	UTexture2D* GetNormalMap() const;
	/** The body's material (for the export's base colour: MwhExportBake.h) */
	const UMaterialInstanceDynamic* GetMaterial() const { return Mid.Get(); }

	/** The visitor's own maps (UMwhFaceAppearance::GetOwnMaps, by MwhSkinMaps::EMap): the body's are bound over the character's; nothing is done while the
	 *  number is the last one's */
	void SetOwnMaps(const TArray<TObjectPtr<UTexture2D>>& Maps, uint32 Serial);

	/** Writes every parameter this component set as JSON */
	bool DumpParameters(const FString& File) const;

	/** The textures a body texture index and a tone half pick (the Creator's 9 body textures map to these surface maps) */
	static int32 SurfaceId(int32 BodyTextureIndex);
	static int32 ToneHalf(float U) { return U < 0.5f ? 1 : 2; }
	/** The U the tone's gain is taken at while the skin texture of ShownHalf is the one on the material (0: none of ours yet): each half's gain curve
	 *  is made for its own texture, so until the other half's texture is in, the tone stays at the near end of the shown one's curve */
	static float GainU(float U, int32 ShownHalf);

	/** Clothing on the body: an outfit's hidden-face map (null: none) with its cull, keep and shrink values (the Creator's
	 *  HideMask* parameters); the top underwear stays as the skin has it (the Creator's preview never changes it for clothing) */
	void SetClothing(UTexture* HiddenFaces, const FVector3f& HiddenFaceSettings);

	/** mwh.Debug.SkinKey, when it changed (called every tick by the live face) */
	void ApplyDebug();

	/** The Creator's Clay preview material on the body (its ClayMaterial switch) */
	void SetClay(bool bClay);

	/** The Creator's Topology preview material on the body (its Default: the grey textured body) */
	void SetTopology(bool bOn);

private:
	void ApplyParameters();
	/** The tone's bias and gain (and the debug key colour over them) */
	void ApplyTone();
	void ApplyTextures();
	/** The hidden-face map on the skin's and the Topology preview's material */
	void ApplyClothing();
	/** Then with the assets, at once if they are in, else once they have loaded (a newer call cancels a load still on its way) */
	void WithTextures(const TArray<FSoftObjectPath>& Paths, TFunction<void(const TArray<UObject*>&)> Then);

	UPROPERTY(Transient) TObjectPtr<USkeletalMeshComponent> Body;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> Mid;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> GrayBody;
	bool bTopology = false;
	bool bKeyShown = false;
	/** The tone half whose skin texture is on the material (0: none of ours yet) */
	int32 ShownTone = 0;
	UPROPERTY(Transient) TObjectPtr<UTexture> ClothingMap;
	FVector3f ClothingSettings = FVector3f(0.1f, 0.9f, 0.f);
	UPROPERTY(Transient) TObjectPtr<UMwhSkinModel> SkinModel;

	UPROPERTY(Transient) TArray<TObjectPtr<UTexture2D>> OwnMaps;
	uint32 OwnMapsSerial = 0;
	/** The base colour on the material is the visitor's own ("Use Texture Override" goes with it) */
	bool bOwnColorShown = false;
	/** The character's own textures, in memory under the visitor's: they are back at once, not loaded again */
	UPROPERTY(Transient) TArray<TObjectPtr<UObject>> CharacterTextures;

	FMwhSkinProperties Skin;
	bool bInitialized = false;
	/** The textures' load on its way (WithTextures) */
	TSharedPtr<FStreamableHandle> TexturesLoad;
};

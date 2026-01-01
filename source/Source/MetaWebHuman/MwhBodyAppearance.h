#pragma once

#include "Components/ActorComponent.h"
#include "MwhCreatorTypes.h"
#include "MwhBodyAppearance.generated.h"

class UMaterialInstanceDynamic;
class UMaterialInterface;
class USkeletalMeshComponent;
class UTexture;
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

	/** Writes every parameter this component set as JSON */
	bool DumpParameters(const FString& File) const;

	/** The textures a body texture index and a tone half pick (the Creator's 9 body textures map to these surface maps) */
	static int32 SurfaceId(int32 BodyTextureIndex);
	static int32 ToneHalf(float U) { return U < 0.5f ? 1 : 2; }

	/** Clothing on the body: an outfit's hidden-face map (null: none) with its cull, keep and shrink values (the Creator's
	 *  HideMask* parameters); the top underwear stays as the skin has it (the Creator's preview never changes it for clothing) */
	void SetClothing(UTexture* HiddenFaces, const FVector3f& HiddenFaceSettings);
	/** The cull value alone (the Creator's HideMaskMaxCullValue), for an outfit that is on: below 0 nothing is culled */
	void SetHiddenFaceCull(float MaxCullValue);

	/** The Creator's Clay preview material on the body (its ClayMaterial switch) */
	void SetClay(bool bClay);

	/** The Creator's Topology preview material on the body (its Default: the grey textured body) */
	void SetTopology(bool bOn);

private:
	void ApplyParameters();
	void ApplyTextures();
	/** Then with the assets, at once if they are in, else once they have loaded (a newer call cancels a load still on its way) */
	void WithTextures(const TArray<FSoftObjectPath>& Paths, TFunction<void(const TArray<UObject*>&)> Then);

	UPROPERTY(Transient) TObjectPtr<USkeletalMeshComponent> Body;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> Mid;
	UPROPERTY(Transient) TObjectPtr<UMaterialInstanceDynamic> GrayBody;
	bool bTopology = false;
	UPROPERTY(Transient) TObjectPtr<UMwhSkinModel> SkinModel;

	FMwhSkinProperties Skin;
	bool bInitialized = false;
	/** The textures' load on its way (WithTextures) */
	TSharedPtr<FStreamableHandle> TexturesLoad;
};

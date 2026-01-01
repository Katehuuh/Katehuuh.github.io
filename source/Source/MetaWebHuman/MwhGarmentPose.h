#pragma once

#include "Components/SkinnedMeshComponent.h"
#include "MwhGarmentPose.generated.h"

class USkeletalMeshComponent;

/** A bone's move of a frame, in the body's component space (cm) */
struct FMwhGarmentBoneMove
{
	int32 Bone = INDEX_NONE;
	FVector Move = FVector::ZeroVector;
};

/**
 * The pose the garments follow (their leader pose component): the body's own, bone for bone, with a few bones moved by what the body's soft tissue does. The
 * tissue moves the body's skin by morph targets, which no garment has: a T-shirt stood still over breasts that swung under it. Its vertices over a breast are
 * skinned in part to the breast's bone (clavicle_pec_l, _r) as the skin under them is, so that bone, moved by the tissue, takes the cloth along, skinned
 * vertices and simulated particles' targets alike, and lets it go smoothly to all sides (Docs/CYCLE6.md, Fix round 1). Draws nothing.
 */
UCLASS(Transient)
class METAWEBHUMAN_API UMwhGarmentPoseComponent : public USkinnedMeshComponent
{
	GENERATED_BODY()

public:
	UMwhGarmentPoseComponent(const FObjectInitializer& ObjectInitializer);

	/** The body whose pose this is (its mesh may change: looked at every tick) */
	void SetBody(USkeletalMeshComponent* InBody);

	/** Asked for the moves at each tick, after the body's pose and the tissue's */
	TFunction<void(float DeltaTime, TArray<FMwhGarmentBoneMove>& OutMoves)> GetMoves;


	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;
	virtual void RefreshBoneTransforms(FActorComponentTickFunction* TickFunction = nullptr) override;
	virtual FBoxSphereBounds CalcBounds(const FTransform& LocalToWorld) const override;

protected:
	virtual bool ShouldCreateRenderState() const override { return false; }

private:
	/** The body's component space transforms into Out, moved. False: no pose yet */
	bool CopyPose(TArray<FTransform>& Out) const;

	TWeakObjectPtr<USkeletalMeshComponent> Body;
	TArray<FMwhGarmentBoneMove> Moves;
};

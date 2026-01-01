#include "MwhGarmentPose.h"

#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"

UMwhGarmentPoseComponent::UMwhGarmentPoseComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.TickGroup = TG_PrePhysics;
	SetVisibility(false);
	SetCastShadow(false);
	SetCollisionEnabled(ECollisionEnabled::NoCollision);
	VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
	// (the garments take their culling bounds from their leader only when it has fixed bounds (USkinnedMeshComponent::CalcMeshBound): its mesh, the body's,
	// with the box AMwhLiveFace::FitBodyBounds gives it, as when they followed the body. Without, each garment kept its own mesh's box at rest: a shoe's
	// a hand high round the feet, and a foot raised behind in the Run left it, so the shoe was not drawn in a view that did not hold the feet's place at rest)
	bComponentUseFixedSkelBounds = true;
}

void UMwhGarmentPoseComponent::SetBody(USkeletalMeshComponent* InBody)
{
	Body = InBody;
	if (InBody)
	{
		PrimaryComponentTick.AddPrerequisite(InBody, InBody->PrimaryComponentTick);
	}
}

bool UMwhGarmentPoseComponent::CopyPose(TArray<FTransform>& Out) const
{
	const USkeletalMeshComponent* From = Body.Get();
	if (!From || !From->GetSkinnedAsset() || GetSkinnedAsset() != From->GetSkinnedAsset())
	{
		return false;
	}
	const TArray<FTransform>& Pose = From->GetComponentSpaceTransforms();
	if (Pose.IsEmpty() || Pose.Num() != Out.Num())
	{
		return false;
	}
	FMemory::Memcpy(Out.GetData(), Pose.GetData(), Pose.Num() * sizeof(FTransform));
	for (const FMwhGarmentBoneMove& M : Moves)
	{
		if (Out.IsValidIndex(M.Bone))
		{
			Out[M.Bone].AddToTranslation(M.Move);
		}
	}
	return true;
}

void UMwhGarmentPoseComponent::RefreshBoneTransforms(FActorComponentTickFunction* TickFunction)
{
	const USkeletalMeshComponent* From = Body.Get();
	if (From && GetSkinnedAsset() != From->GetSkinnedAsset())
	{
		SetSkinnedAssetAndUpdate(From->GetSkinnedAsset(), false);
	}
	if (!From || GetNumComponentSpaceTransforms() == 0 || !CopyPose(GetEditableComponentSpaceTransforms()))
	{
		return;
	}
	bNeedToFlipSpaceBaseBuffers = true;
	FinalizeBoneTransform();
	bHasValidBoneTransform = true;
	// (the followers' LOD is their leader's business: the body's, as when they followed it)
	const int32 Lod = From->GetPredictedLODLevel();
	for (const TWeakObjectPtr<USkinnedMeshComponent>& Follower : GetFollowerPoseComponents())
	{
		USkinnedMeshComponent* Garment = Follower.Get();
		const int32 Wanted = Garment && Garment->GetNumLODs() > 0 ? FMath::Clamp(Lod, 0, Garment->GetNumLODs() - 1) : 0;
		if (Garment && Garment->GetPredictedLODLevel() != Wanted)
		{
			Garment->SetPredictedLODLevel(Wanted);
			Garment->MarkRenderDynamicDataDirty();
		}
	}
}

void UMwhGarmentPoseComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	// (not the skinned mesh component's tick: there is no LOD to choose and nothing to draw)
	UActorComponent::TickComponent(DeltaTime, TickType, ThisTickFunction);
	Moves.Reset();
	if (GetMoves)
	{
		GetMoves(DeltaTime, Moves);
	}
	RefreshBoneTransforms(nullptr);
}

FBoxSphereBounds UMwhGarmentPoseComponent::CalcBounds(const FTransform& LocalToWorld) const
{
	return Body.IsValid() ? Body->CalcBounds(LocalToWorld) : FBoxSphereBounds(LocalToWorld.GetLocation(), FVector(100.0), 100.0);
}

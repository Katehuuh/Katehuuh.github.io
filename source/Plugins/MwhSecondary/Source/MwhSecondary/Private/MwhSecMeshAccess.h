#pragma once

#include "CoreMinimal.h"

class USkinnedMeshComponent;
class FSkeletalMeshLODRenderData;
class FSkinWeightVertexBuffer;

namespace MwhSec
{
	/**
	 * The CPU side of a skinned mesh component's LOD 0, as the GPU skins it now: rest positions and normals from the
	 * mesh's vertex buffers (which a host may rewrite at run time), skin weights from the component's override when it
	 * has one, the reference pose from the component's override when it has one.
	 *
	 * Init on the game thread; valid while the component and its mesh are. Read on another thread (UMwhSecondaryComponent::MakeWearer, the morph basis' task) only as
	 * long as nobody gives the component another reference pose or other weights: who does waits for those tasks, or they read the mesh's own LOD alone.
	 */
	class FMeshRead
	{
	public:
		/** False with a reason when the mesh keeps no CPU copy of its buffers (cooked without CPU access) */
		bool Init(const USkinnedMeshComponent& Component, FString& OutError);

		int32 NumVertices() const { return Num; }
		int32 NumBones() const { return RefBasesInv.Num(); }
		FVector3f Position(int32 Vertex) const;
		FVector3f Normal(int32 Vertex) const;
		/** A vertex's bones (indices into the mesh's reference skeleton) and weights, the weights summing to 1 */
		void Weights(int32 Vertex, TArray<TPair<int32, float>, TInlineAllocator<16>>& Out) const;
		/** A bone's inverse reference matrix, as the mesh is skinned with */
		const FMatrix44f& RefInverse(int32 Bone) const { return RefBasesInv[Bone]; }
		/** A bone's place in the reference pose (component space) */
		FVector3f RefPosition(int32 Bone) const;
		int32 FindBone(FName Name) const;
		const FSkeletalMeshLODRenderData& Lod() const { return *LodData; }

	private:
		const USkinnedMeshComponent* Component = nullptr;
		const FSkeletalMeshLODRenderData* LodData = nullptr;
		const FSkinWeightVertexBuffer* SkinWeights = nullptr;
		TConstArrayView<FMatrix44f> RefBasesInv;
		int32 Num = 0;
	};
}

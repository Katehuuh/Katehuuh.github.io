#include "MwhSecMeshAccess.h"

#include "Components/SkinnedMeshComponent.h"
#include "Engine/SkinnedAsset.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Rendering/SkinWeightVertexBuffer.h"

namespace MwhSec
{
	bool FMeshRead::Init(const USkinnedMeshComponent& InComponent, FString& OutError)
	{
		Component = &InComponent;
		const USkinnedAsset* Asset = InComponent.GetSkinnedAsset();
		const FSkeletalMeshRenderData* RenderData = Asset ? Asset->GetResourceForRendering() : nullptr;
		if (!RenderData || RenderData->LODRenderData.IsEmpty())
		{
			OutError = TEXT("the mesh has no render data");
			return false;
		}
		LodData = &RenderData->LODRenderData[0];
		const FPositionVertexBuffer& Positions = LodData->StaticVertexBuffers.PositionVertexBuffer;
		const FStaticMeshVertexBuffer& Tangents = LodData->StaticVertexBuffers.StaticMeshVertexBuffer;
		if (!Positions.GetVertexData() || !Tangents.GetTangentData())
		{
			OutError = TEXT("the mesh keeps no CPU copy of its LOD 0 vertex buffers (set Allow CPU Access on the LOD)");
			return false;
		}
		Num = int32(Positions.GetNumVertices());
		// (the component's skin weights: its override when a host set one, as the GPU uses)
		SkinWeights = InComponent.GetSkinWeightBuffer(0);
		if (!SkinWeights || !SkinWeights->GetDataVertexBuffer() || !SkinWeights->GetDataVertexBuffer()->GetWeightData()
			|| int32(SkinWeights->GetNumVertices()) != Num)
		{
			OutError = TEXT("the mesh keeps no CPU copy of its LOD 0 skin weights");
			return false;
		}
		const TArray<FMatrix44f>& FromAsset = Asset->GetRefBasesInvMatrix();
		const FSkelMeshRefPoseOverride* Override = InComponent.GetRefPoseOverride().Get();
		RefBasesInv = Override && Override->RefBasesInvMatrix.Num() == FromAsset.Num() ? MakeArrayView(Override->RefBasesInvMatrix) : MakeArrayView(FromAsset);
		return true;
	}

	FVector3f FMeshRead::Position(int32 Vertex) const
	{
		return LodData->StaticVertexBuffers.PositionVertexBuffer.VertexPosition(Vertex);
	}

	FVector3f FMeshRead::Normal(int32 Vertex) const
	{
		return FVector3f(LodData->StaticVertexBuffers.StaticMeshVertexBuffer.VertexTangentZ(Vertex));
	}

	void FMeshRead::Weights(int32 Vertex, TArray<TPair<int32, float>, TInlineAllocator<16>>& Out) const
	{
		Out.Reset();
		int32 SectionIndex = 0, Local = 0;
		LodData->GetSectionFromVertexIndex(Vertex, SectionIndex, Local);
		const TArray<FBoneIndexType>& BoneMap = LodData->RenderSections[SectionIndex].BoneMap;
		const FSkinWeightInfo Info = SkinWeights->GetVertexSkinWeights(uint32(Vertex));
		float Sum = 0.f;
		for (int32 Influence = 0; Influence < MAX_TOTAL_INFLUENCES; ++Influence)
		{
			if (Info.InfluenceWeights[Influence] > 0 && BoneMap.IsValidIndex(Info.InfluenceBones[Influence]))
			{
				const float Weight = float(Info.InfluenceWeights[Influence]);
				Out.Add({ int32(BoneMap[Info.InfluenceBones[Influence]]), Weight });
				Sum += Weight;
			}
		}
		for (TPair<int32, float>& Item : Out)
		{
			Item.Value /= Sum;
		}
	}

	FVector3f FMeshRead::RefPosition(int32 Bone) const
	{
		return FVector3f(RefBasesInv[Bone].Inverse().GetOrigin());
	}

	int32 FMeshRead::FindBone(FName Name) const
	{
		const USkinnedAsset* Asset = Component ? Component->GetSkinnedAsset() : nullptr;
		return Asset ? Asset->GetRefSkeleton().FindBoneIndex(Name) : INDEX_NONE;
	}
}

#include "MwhMeshBuffers.h"

#include "Engine/SkeletalMesh.h"
#include "RHICommandList.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Rendering/StaticMeshVertexBuffer.h"
#include "Misc/DefinePrivateMemberPtr.h"
#include "Misc/FileHelper.h"
#include "MwhPage.h"
#include "Rendering/ColorVertexBuffer.h"
#include "Rendering/RenderCommandPipes.h"
#include "RenderingThread.h"

// (the colour buffer's shader view is a private member with no setter: reached the way the engine provides for that, Misc/DefinePrivateMemberPtr.h)
UE_DEFINE_PRIVATE_MEMBER_PTR(FShaderResourceViewRHIRef, GMwhColorComponentsView, FColorVertexBuffer, ColorComponentsSRV);

void MwhMesh::MakeTangentMaskViews(USkeletalMesh* Mesh)
{
	FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
	if (!RenderData)
	{
		return;
	}
	// (the pipe the mesh's own buffers are initialised on, so this runs after them; the caller keeps the mesh, as for its other render commands)
	ENQUEUE_RENDER_COMMAND(MwhTangentMaskViews)(UE::RenderCommandPipe::SkeletalMesh, [RenderData, Name = Mesh->GetName()](FRHICommandList& RHICmdList)
	{
		int32 Masked = 0, Made = 0, NoBuffer = 0;
		for (FSkeletalMeshLODRenderData& Lod : RenderData->LODRenderData)
		{
			const bool bMasked = Lod.RenderSections.ContainsByPredicate([](const FSkelMeshRenderSection& Section)
			{
				return Section.bRecomputeTangent && Section.RecomputeTangentsVertexMaskChannel != ESkinVertexColorChannel::None;
			});
			FColorVertexBuffer& Colors = Lod.StaticVertexBuffers.ColorVertexBuffer;
			if (!bMasked || Colors.GetNumVertices() == 0)
			{
				continue;
			}
			++Masked;
			if (!Colors.VertexBufferRHI)
			{
				++NoBuffer;
			}
			else if (!Colors.GetColorComponentsSRV())
			{
				// (as FColorVertexBuffer::InitRHI makes it)
				Colors.*GMwhColorComponentsView = RHICmdList.CreateShaderResourceView(Colors.VertexBufferRHI,
					FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(PF_R8G8B8A8));
				++Made;
			}
		}
		if (Masked > 0)
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_TANGENT_MASK mesh=%s lods_masked=%d views_made=%d lods_without_buffer=%d"), *Name, Masked, Made, NoBuffer));
		}
	});
}

void MwhMesh::FindSeams(const FSkeletalMeshRenderData& RenderData, const TArray<FMwhFaceLodLayout>& Rest, FSeams& Out)
{
	Out.Reset();
	Out.SetNum(FMath::Min(RenderData.LODRenderData.Num(), Rest.Num()));
	TArray<int32> Order;
	for (int32 LodIndex = 0; LodIndex < Out.Num(); ++LodIndex)
	{
		const TArray<FSkelMeshRenderSection>& Sections = RenderData.LODRenderData[LodIndex].RenderSections;
		const TArray<FVector3f>& Positions = Rest[LodIndex].Positions;
		Out[LodIndex].SetNum(Sections.Num());
		for (int32 SectionIndex = 0; SectionIndex < Sections.Num(); ++SectionIndex)
		{
			const FSkelMeshRenderSection& Section = Sections[SectionIndex];
			const int32 Base = int32(Section.BaseVertexIndex);
			const int32 Num = int32(Section.NumVertices);
			if (Section.RecomputeTangentsVertexMaskChannel != ESkinVertexColorChannel::None || Base + Num > Positions.Num())
			{
				continue;
			}
			// (follows Epic's own: MeshUtilities.cpp, UpdateOverlappingVertices)
			// (as the engine's builder finds them, MeshUtilities.cpp, UpdateOverlappingVertices: sorted by height, each pair entered both ways)
			TMap<int32, TArray<int32>>& Twins = Out[LodIndex][SectionIndex];
			Order.Reset(Num);
			for (int32 Vertex = 0; Vertex < Num; ++Vertex)
			{
				Order.Add(Vertex);
			}
			Order.Sort([&Positions, Base](int32 A, int32 B) { return Positions[Base + A].Z < Positions[Base + B].Z; });
			for (int32 I = 0; I < Num; ++I)
			{
				const FVector3f& P = Positions[Base + Order[I]];
				for (int32 J = I + 1; J < Num; ++J)
				{
					const FVector3f& Q = Positions[Base + Order[J]];
					if (Q.Z - P.Z > UE_THRESH_POINTS_ARE_SAME)
					{
						break;
					}
					if (P.Equals(Q, UE_THRESH_POINTS_ARE_SAME))
					{
						Twins.FindOrAdd(Order[I]).Add(Order[J]);
						Twins.FindOrAdd(Order[J]).Add(Order[I]);
					}
				}
			}
		}
	}
}

void MwhMesh::GiveSeams(USkeletalMesh* Mesh, const TSharedPtr<const FSeams>& Seams)
{
	FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
	if (!RenderData || !Seams.IsValid())
	{
		return;
	}
	// (the pipe the mesh's own buffers are made on, so a table that came with the mesh is seen here; the mesh releases the ones made here with its own)
	ENQUEUE_RENDER_COMMAND(MwhGiveSeams)(UE::RenderCommandPipe::SkeletalMesh, [RenderData, Seams, Name = Mesh->GetName()](FRHICommandList& RHICmdList)
	{
		int32 Made = 0, Cooked = 0, Vertices = 0;
		for (int32 LodIndex = 0; LodIndex < Seams->Num() && LodIndex < RenderData->LODRenderData.Num(); ++LodIndex)
		{
			TArray<FSkelMeshRenderSection>& Sections = RenderData->LODRenderData[LodIndex].RenderSections;
			for (int32 SectionIndex = 0; SectionIndex < (*Seams)[LodIndex].Num() && SectionIndex < Sections.Num(); ++SectionIndex)
			{
				const TMap<int32, TArray<int32>>& Twins = (*Seams)[LodIndex][SectionIndex];
				FDuplicatedVerticesBuffer& Table = Sections[SectionIndex].DuplicatedVerticesBuffer;
				if (Twins.IsEmpty())
				{
					continue;
				}
				if (Table.IsInitialized() || Table.DupVertData.Num() > 0)
				{
					++Cooked;
					continue;
				}
				Table.Init(int32(Sections[SectionIndex].NumVertices), Twins);
				Table.InitResource(RHICmdList);
				++Made;
				Vertices += Twins.Num();
			}
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEAM_TABLE mesh=%s sections_made=%d vertices=%d sections_cooked=%d"), *Name, Made, Vertices, Cooked));
	});
}
int32 MwhMesh::SetPosedTangents(USkeletalMesh* Mesh, bool bPosed)
{
	FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
	if (!RenderData)
	{
		return 0;
	}
	int32 Sections = 0;
	for (FSkeletalMeshLODRenderData& Lod : RenderData->LODRenderData)
	{
		for (FSkelMeshRenderSection& Section : Lod.RenderSections)
		{
			// (a section cooked with a mask of where to recompute is left as it is: the Creator's own meshes)
			if (Section.RecomputeTangentsVertexMaskChannel == ESkinVertexColorChannel::None)
			{
				Section.bRecomputeTangent = bPosed;
				Sections += Section.NumTriangles > 0 ? 1 : 0;
			}
		}
	}
	return Sections;
}

bool MwhMesh::DumpLod0(USkeletalMesh* Mesh, const FString& Base, FString& OutReport)
{
	FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
	if (!RenderData || RenderData->LODRenderData.IsEmpty())
	{
		OutReport = TEXT("no render data");
		return false;
	}
	const FSkeletalMeshLODRenderData& Lod = RenderData->LODRenderData[0];
	const FPositionVertexBuffer& Positions = Lod.StaticVertexBuffers.PositionVertexBuffer;
	const FStaticMeshVertexBuffer& Tangents = Lod.StaticVertexBuffers.StaticMeshVertexBuffer;
	const int32 Num = int32(Positions.GetNumVertices());
	if (!Positions.GetVertexData() || !Tangents.GetTexCoordData() || int32(Tangents.GetNumVertices()) != Num)
	{
		OutReport = FString::Printf(TEXT("no CPU copy (positions %d, texture coordinates %d)"), Positions.GetVertexData() ? 1 : 0, Tangents.GetTexCoordData() ? 1 : 0);
		return false;
	}
	TArray<float> Pos, Uv;
	Pos.Reserve(Num * 3);
	Uv.Reserve(Num * 2);
	for (int32 Index = 0; Index < Num; ++Index)
	{
		const FVector3f P = Positions.VertexPosition(Index);
		Pos.Add(P.X);
		Pos.Add(P.Y);
		Pos.Add(P.Z);
		const FVector2f T = Tangents.GetVertexUV(Index, 0);
		Uv.Add(T.X);
		Uv.Add(T.Y);
	}
	TArray<uint32> Indices;
	Lod.MultiSizeIndexContainer.GetIndexBuffer(Indices);
	auto Save = [&Base](const TCHAR* Suffix, const void* Data, int64 Bytes)
	{
		return FFileHelper::SaveArrayToFile(TArrayView<const uint8>(static_cast<const uint8*>(Data), Bytes), *(Base + Suffix));
	};
	FString Sections;
	for (const FSkelMeshRenderSection& Section : Lod.RenderSections)
	{
		Sections += FString::Printf(TEXT("%s{\"material\":%d,\"base_index\":%u,\"triangles\":%u}"), Sections.IsEmpty() ? TEXT("") : TEXT(","), int32(Section.MaterialIndex), Section.BaseIndex, Section.NumTriangles);
	}
	const FString Meta = FString::Printf(TEXT("{\"vertices\":%d,\"indices\":%d,\"sections\":[%s]}"), Num, Indices.Num(), *Sections);
	const bool bOk = Save(TEXT("_pos.bin"), Pos.GetData(), int64(Pos.Num()) * sizeof(float)) && Save(TEXT("_uv.bin"), Uv.GetData(), int64(Uv.Num()) * sizeof(float))
		&& Save(TEXT("_idx.bin"), Indices.GetData(), int64(Indices.Num()) * sizeof(uint32)) && FFileHelper::SaveStringToFile(Meta, *(Base + TEXT("_meta.json")));
	OutReport = FString::Printf(TEXT("vertices=%d indices=%d"), Num, Indices.Num());
	return bOk;
}

bool MwhMesh::ReadLayouts(USkeletalMesh* Mesh, TArray<FMwhFaceLodLayout>& Out, FString& OutError)
{
	FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
	if (!RenderData || RenderData->LODRenderData.IsEmpty())
	{
		OutError = TEXT("the mesh has no render data");
		return false;
	}
	Out.Reset();
	for (int32 LodIndex = 0; LodIndex < RenderData->LODRenderData.Num(); ++LodIndex)
	{
		FSkeletalMeshLODRenderData& Lod = RenderData->LODRenderData[LodIndex];
		FPositionVertexBuffer& Positions = Lod.StaticVertexBuffers.PositionVertexBuffer;
		FStaticMeshVertexBuffer& Tangents = Lod.StaticVertexBuffers.StaticMeshVertexBuffer;
		FMwhFaceLodLayout& Layout = Out.AddDefaulted_GetRef();
		if (!Positions.GetVertexData() || !Tangents.GetTangentData() || Positions.GetNumVertices() != Tangents.GetNumVertices())
		{
			continue; // no CPU copy: this LOD is not updated
		}
		const int32 Num = int32(Positions.GetNumVertices());
		Layout.NumVertices = Num;
		Layout.bHighPrecisionTangents = Tangents.GetUseHighPrecisionTangentBasis();
		Layout.Positions.SetNumUninitialized(Num);
		FMemory::Memcpy(Layout.Positions.GetData(), Positions.GetVertexData(), Num * sizeof(FVector3f));
		Layout.TangentX.SetNumUninitialized(Num);
		Layout.BinormalSign.SetNumUninitialized(Num);
		for (int32 Vertex = 0; Vertex < Num; ++Vertex)
		{
			Layout.TangentX[Vertex] = FVector3f(Tangents.VertexTangentX(Vertex));
			Layout.BinormalSign[Vertex] = Tangents.VertexTangentZ(Vertex).W < 0.0f ? -1.0f : 1.0f;
		}
		Layout.PackedTangents.SetNumUninitialized(Tangents.GetTangentSize());
		FMemory::Memcpy(Layout.PackedTangents.GetData(), Tangents.GetTangentData(), Tangents.GetTangentSize());
	}
	if (Out[0].NumVertices == 0)
	{
		OutError = TEXT("the mesh was cooked without CPU access to its LOD0 vertex buffers");
		return false;
	}
	return true;
}

namespace MwhMeshImpl
{
	/**
	 * The bone a section has that stands in for a bone it lacks: the one fewest steps away in the skeleton, parents and children alike,
	 * so a hand's weight goes to the wrist bones a sleeve is skinned to and not up the arm to the clavicle (a shirt cut for another
	 * body skins its cuffs with the forearm's twist bones and has no hand, lower arm or upper arm bone: the old walk to the nearest
	 * ancestor gave the cuff's hand weight to the clavicle, and the cuff stretched into spikes as soon as the arm moved). Among bones
	 * equally near, the one whose joint lies closest to the missing bone's in the reference pose, then the lower index. INDEX_NONE:
	 * the section has no bone connected to it.
	 */
	struct FBoneSubstitution
	{
		explicit FBoneSubstitution(const FReferenceSkeleton& InRef) : Ref(InRef)
		{
			const int32 Num = Ref.GetRawBoneNum();
			Children.SetNum(Num);
			ComponentPos.SetNum(Num);
			const TArray<FTransform>& Pose = Ref.GetRawRefBonePose();
			TArray<FTransform> Component;
			Component.SetNum(Num);
			for (int32 Bone = 0; Bone < Num; ++Bone)
			{
				const int32 Parent = Ref.GetRawParentIndex(Bone);
				if (Parent != INDEX_NONE)
				{
					Children[Parent].Add(Bone);
				}
				// (parents come before their children in a reference skeleton)
				Component[Bone] = Parent == INDEX_NONE ? Pose[Bone] : Pose[Bone] * Component[Parent];
				ComponentPos[Bone] = Component[Bone].GetLocation();
			}
		}

		int32 Find(int32 Bone, const TBitArray<>& InSection) const
		{
			if (!Ref.IsValidRawIndex(Bone))
			{
				return INDEX_NONE;
			}
			TBitArray<> Visited(false, Ref.GetRawBoneNum());
			Visited[Bone] = true;
			TArray<int32> Frontier = { Bone };
			while (!Frontier.IsEmpty())
			{
				TArray<int32> Next;
				int32 Best = INDEX_NONE;
				double BestDistance = TNumericLimits<double>::Max();
				for (const int32 B : Frontier)
				{
					auto Visit = [&](int32 Neighbor)
					{
						if (Neighbor == INDEX_NONE || Visited[Neighbor])
						{
							return;
						}
						Visited[Neighbor] = true;
						Next.Add(Neighbor);
						if (InSection.IsValidIndex(Neighbor) && InSection[Neighbor])
						{
							const double Distance = FVector::DistSquared(ComponentPos[Neighbor], ComponentPos[Bone]);
							if (Distance < BestDistance || (Distance == BestDistance && Neighbor < Best))
							{
								Best = Neighbor;
								BestDistance = Distance;
							}
						}
					};
					Visit(Ref.GetRawParentIndex(B));
					for (const int32 Child : Children[B])
					{
						Visit(Child);
					}
				}
				if (Best != INDEX_NONE)
				{
					return Best;
				}
				Frontier = MoveTemp(Next);
			}
			return INDEX_NONE;
		}

		const FReferenceSkeleton& Ref;
		TArray<TArray<int32>> Children;
		TArray<FVector> ComponentPos;
	};
}

bool MwhMesh::SetWideSkinWeightOverride(USkinnedMeshComponent* Component, int32 LodIndex, const TArray<FSkelMeshSkinWeightInfo>& Weights, int32 MaxInfluences)
{
	// (follows Epic's own: SkinnedMeshComponent.cpp, SetSkinWeightOverride)
	// (the engine's SetSkinWeightOverride, step by step, with one change: the buffer's influence count)
	FSkeletalMeshRenderData* RenderData = Component ? Component->GetSkeletalMeshRenderData() : nullptr;
	if (!RenderData || !RenderData->LODRenderData.IsValidIndex(LodIndex))
	{
		return false;
	}
	Component->InitLODInfos();
	if (!Component->LODInfo.IsValidIndex(LodIndex))
	{
		return false;
	}
	FSkeletalMeshLODRenderData& LodData = RenderData->LODRenderData[LodIndex];
	if (Weights.Num() < int32(LodData.GetNumVertices()))
	{
		return false;
	}
	FSkelMeshComponentLODInfo& Info = Component->LODInfo[LodIndex];
	if (Info.OverrideSkinWeights)
	{
		Info.ReleaseOverrideSkinWeightsAndBlock();
	}
	Info.OverrideSkinWeights = MakeWideSkinWeights(LodData, Weights, MaxInfluences).Release();
	Info.OverrideSkinWeights->BeginInitResources();
	Component->MarkRenderStateDirty();
	return true;
}

TUniquePtr<FSkinWeightVertexBuffer> MwhMesh::MakeWideSkinWeights(const FSkeletalMeshLODRenderData& LodData, const TArray<FSkelMeshSkinWeightInfo>& Weights, int32 MaxInfluences, bool bAsCooked)
{
	// (follows Epic's own: SkinnedMeshComponent.cpp, CreateSkinWeightsArray)
	TUniquePtr<FSkinWeightVertexBuffer> Out = MakeUnique<FSkinWeightVertexBuffer>();
	if (Weights.Num() < int32(LodData.GetNumVertices()))
	{
		return nullptr;
	}
	Out->SetNeedsCPUAccess(true);
	Out->SetMaxBoneInfluences(FMath::Max<uint32>(uint32(FMath::Clamp(MaxInfluences, 1, int32(MAX_TOTAL_INFLUENCES))), LodData.GetVertexBufferMaxBoneInfluences()));
	// (a vertex carries the index of each of its bones in its section's bone map. The LOD's own buffer holds 8-bit indices when its cooked vertices name
	// none past the 256th bone of a map, whatever the map's length: a legacy garment's cooked weights name its first thirty bones, its sections' maps hold
	// all 342 of the body's, and the body's weights transferred to it name the ones at the map's end. In 8 bits those lose their high bits and the vertex
	// follows another bone: the hems of trousers went with a hand's fingers. So the override holds 16-bit indices as soon as a map is that long)
	bool bLongBoneMap = false;
	for (const FSkelMeshRenderSection& Section : LodData.RenderSections)
	{
		bLongBoneMap |= !bAsCooked && Section.BoneMap.Num() > 256;
	}
	Out->SetUse16BitBoneIndex(LodData.DoesVertexBufferUse16BitBoneIndex() || bLongBoneMap);
	// (each section's vertices carry the index of their bone in the section's bone map, 8 bit weights widened to 16)
	TArray<FSkinWeightInfo> Gpu;
	Gpu.SetNumZeroed(LodData.GetNumVertices());
	for (const FSkelMeshRenderSection& Section : LodData.RenderSections)
	{
		TMap<int32, int32> SectionBoneOf;
		for (int32 Index = 0; Index < Section.BoneMap.Num(); ++Index)
		{
			SectionBoneOf.Add(Section.BoneMap[Index], Index);
		}
		const int32 End = FMath::Min(int32(Section.BaseVertexIndex + Section.NumVertices), Gpu.Num());
		for (int32 Vertex = int32(Section.BaseVertexIndex); Vertex < End; ++Vertex)
		{
			const FSkelMeshSkinWeightInfo& Source = Weights[Vertex];
			FSkinWeightInfo& Target = Gpu[Vertex];
			for (int32 Influence = 0; Influence < MAX_TOTAL_INFLUENCES; ++Influence)
			{
				const uint16 Weight = uint16((uint32(Source.Weights[Influence]) << 8) | Source.Weights[Influence]);
				if (Weight > 0)
				{
					if (const int32* Found = SectionBoneOf.Find(Source.Bones[Influence]))
					{
						Target.InfluenceBones[Influence] = FBoneIndexType(*Found);
						Target.InfluenceWeights[Influence] = Weight;
					}
				}
			}
		}
	}
	*Out = Gpu;
	return Out;
}

namespace
{
	/** Weight buffers taken off a component that the renderer may still draw with: let go once the component's render state has been made anew (two frames on) and the render thread
	 *  is past that (the engine's way holds the game thread until the render thread has done all it has) */
	struct FMwhRetiredWeights
	{
		TUniquePtr<FSkinWeightVertexBuffer> Buffer;
		uint64 Frame = 0;
		bool bReleased = false;
		FRenderCommandFence Done;
	};
	TArray<TUniquePtr<FMwhRetiredWeights>> GMwhRetiredWeights;
}

void MwhMesh::RetireSkinWeights(USkinnedMeshComponent* Component, int32 LodIndex)
{
	if (Component && Component->LODInfo.IsValidIndex(LodIndex) && Component->LODInfo[LodIndex].OverrideSkinWeights)
	{
		TUniquePtr<FMwhRetiredWeights>& Old = GMwhRetiredWeights.Add_GetRef(MakeUnique<FMwhRetiredWeights>());
		Old->Buffer.Reset(Component->LODInfo[LodIndex].OverrideSkinWeights);
		Old->Frame = GFrameCounter;
		Component->LODInfo[LodIndex].OverrideSkinWeights = nullptr;
		Component->MarkRenderStateDirty();
	}
}

void MwhMesh::TickRetiredSkinWeights(bool bAll)
{
	bool bAny = false;
	for (TUniquePtr<FMwhRetiredWeights>& Old : GMwhRetiredWeights)
	{
		if (!Old->bReleased && (bAll || GFrameCounter > Old->Frame + 2))
		{
			Old->bReleased = true;
			Old->Buffer->BeginReleaseResources();
			Old->Done.BeginFence();
		}
		bAny = true;
	}
	if (bAll && bAny)
	{
		FlushRenderingCommands();
	}
	GMwhRetiredWeights.RemoveAll([bAll](const TUniquePtr<FMwhRetiredWeights>& Old) { return Old->bReleased && (bAll || Old->Done.IsFenceComplete()); });
}

bool MwhMesh::GiveSkinWeights(USkinnedMeshComponent* Component, int32 LodIndex, TUniquePtr<FSkinWeightVertexBuffer>&& Buffer)
{
	const FSkeletalMeshRenderData* RenderData = Component ? Component->GetSkeletalMeshRenderData() : nullptr;
	if (!Buffer || !RenderData || !RenderData->LODRenderData.IsValidIndex(LodIndex) || Buffer->GetNumVertices() != RenderData->LODRenderData[LodIndex].GetNumVertices())
	{
		return false;
	}
	Component->InitLODInfos();
	if (!Component->LODInfo.IsValidIndex(LodIndex))
	{
		return false;
	}
	RetireSkinWeights(Component, LodIndex);
	Component->LODInfo[LodIndex].OverrideSkinWeights = Buffer.Release();
	Component->LODInfo[LodIndex].OverrideSkinWeights->BeginInitResources();
	Component->MarkRenderStateDirty();
	return true;
}

void MwhMesh::FitWeightsToLod(TArray<FSkelMeshSkinWeightInfo>& Weights, const FSkeletalMeshLODRenderData& LodData, const FReferenceSkeleton& RefSkeleton, int32 MaxInfluences)
{
	// A section skins with the bones of its bone map only: a bone it leaves out gives its weight to the bone it has that is nearest in
	// the skeleton (MwhMeshImpl::FBoneSubstitution)
	const MwhMeshImpl::FBoneSubstitution Substitution(RefSkeleton);
	for (const FSkelMeshRenderSection& Section : LodData.RenderSections)
	{
		TBitArray<> InSection(false, RefSkeleton.GetRawBoneNum());
		for (const FBoneIndexType Bone : Section.BoneMap)
		{
			if (InSection.IsValidIndex(Bone))
			{
				InSection[Bone] = true;
			}
		}
		TMap<int32, int32> Substitutes;
		const int32 End = FMath::Min(int32(Section.BaseVertexIndex + Section.NumVertices), Weights.Num());
		for (int32 Vertex = int32(Section.BaseVertexIndex); Vertex < End; ++Vertex)
		{
			FSkelMeshSkinWeightInfo& W = Weights[Vertex];
			TArray<TPair<int32, int32>, TInlineAllocator<MAX_TOTAL_INFLUENCES>> Merged;
			for (int32 Index = 0; Index < MAX_TOTAL_INFLUENCES && W.Weights[Index] > 0; ++Index)
			{
				int32 Bone = W.Bones[Index];
				if (!InSection.IsValidIndex(Bone) || !InSection[Bone])
				{
					const int32* Known = Substitutes.Find(Bone);
					Bone = Known ? *Known : Substitutes.Add(Bone, Substitution.Find(Bone, InSection));
				}
				if (Bone == INDEX_NONE)
				{
					continue;
				}
				TPair<int32, int32>* Same = Merged.FindByPredicate([Bone](const TPair<int32, int32>& P) { return P.Key == Bone; });
				Same ? void(Same->Value += W.Weights[Index]) : void(Merged.Add({ Bone, int32(W.Weights[Index]) }));
			}
			Merged.Sort([](const TPair<int32, int32>& A, const TPair<int32, int32>& B) { return A.Value > B.Value || (A.Value == B.Value && A.Key < B.Key); });
			W = FSkelMeshSkinWeightInfo();
			if (Merged.IsEmpty())
			{
				Merged.Add({ Section.BoneMap.IsEmpty() ? 0 : int32(Section.BoneMap[0]), 255 });
			}
			for (int32 Index = 0; Index < Merged.Num(); ++Index)
			{
				W.Bones[Index] = Merged[Index].Key;
				W.Weights[Index] = uint8(FMath::Min(Merged[Index].Value, 255));
			}
		}
	}
	// (the influences come strongest first: past the buffer's count they are dropped)
	KeepStrongest(Weights, FMath::Clamp(MaxInfluences > 0 ? MaxInfluences : int32(LodData.GetVertexBufferMaxBoneInfluences()), 1, int32(MAX_TOTAL_INFLUENCES)));
}

void MwhMesh::KeepStrongest(TArray<FSkelMeshSkinWeightInfo>& Weights, int32 InMax)
{
	const int32 Max = FMath::Clamp(InMax, 1, int32(MAX_TOTAL_INFLUENCES));
	for (FSkelMeshSkinWeightInfo& W : Weights)
	{
		int32 Kept = 0;
		for (int32 Index = 0; Index < Max; ++Index)
		{
			Kept += W.Weights[Index];
		}
		if (Kept == 255 || Kept == 0)
		{
			continue;
		}
		int32 Total = 0;
		for (int32 Index = 0; Index < MAX_TOTAL_INFLUENCES; ++Index)
		{
			W.Weights[Index] = Index < Max ? uint8(FMath::RoundToInt32(W.Weights[Index] * 255.f / Kept)) : 0;
			Total += W.Weights[Index];
		}
		W.Weights[0] = uint8(FMath::Clamp(int32(W.Weights[0]) + 255 - Total, 0, 255));
	}
}

int32 MwhMesh::TangentStride(bool bHighPrecisionTangents)
{
	return bHighPrecisionTangents ? sizeof(TStaticMeshVertexTangentDatum<FPackedRGBA16N>) : sizeof(TStaticMeshVertexTangentDatum<FPackedNormal>);
}

void MwhMesh::WriteTangentFrame(uint8* PackedTangents, bool bHighPrecisionTangents, int32 Vertex, const FVector3f& CookedTangentX,
	float BinormalSign, const FVector3f& Normal)
{
	FVector3f TangentX = CookedTangentX - Normal * FVector3f::DotProduct(Normal, CookedTangentX);
	if (!TangentX.Normalize())
	{
		TangentX = FVector3f::CrossProduct(Normal, FMath::Abs(Normal.Z) < 0.9f ? FVector3f::UpVector : FVector3f::ForwardVector).GetSafeNormal();
	}
	const FVector3f TangentY = FVector3f::CrossProduct(Normal, TangentX) * BinormalSign;
	if (bHighPrecisionTangents)
	{
		PackTangents<FPackedRGBA16N>(PackedTangents, Vertex, TangentX, TangentY, Normal);
	}
	else
	{
		PackTangents<FPackedNormal>(PackedTangents, Vertex, TangentX, TangentY, Normal);
	}
}

FVector3f MwhMesh::CookedNormal(const uint8* PackedTangents, bool bHighPrecisionTangents, int32 Vertex)
{
	const uint8* Datum = PackedTangents + Vertex * TangentStride(bHighPrecisionTangents);
	return bHighPrecisionTangents
		? FVector3f(reinterpret_cast<const TStaticMeshVertexTangentDatum<FPackedRGBA16N>*>(Datum)->GetTangentZ())
		: FVector3f(reinterpret_cast<const TStaticMeshVertexTangentDatum<FPackedNormal>*>(Datum)->GetTangentZ());
}

FVector3f MwhMesh::CookedTangent(const uint8* PackedTangents, bool bHighPrecisionTangents, int32 Vertex)
{
	const uint8* Datum = PackedTangents + Vertex * TangentStride(bHighPrecisionTangents);
	return bHighPrecisionTangents
		? FVector3f(reinterpret_cast<const TStaticMeshVertexTangentDatum<FPackedRGBA16N>*>(Datum)->GetTangentX())
		: FVector3f(reinterpret_cast<const TStaticMeshVertexTangentDatum<FPackedNormal>*>(Datum)->GetTangentX());
}

namespace
{
	/**
	 * Render thread: the cloth mapping (which particles a render vertex is drawn from) of the vertices named, per LOD: Edit(LOD, index in that LOD's list, entry) changes an
	 * entry and says whether it did. The CPU copy (the engine keeps it, TSkeletalMeshVertexData<FMeshToMeshVertData>(true)), then the GPU buffer.
	 * Which(LOD, index): of a vertex drawn from several triangles, which of its entries is meant (INDEX_NONE: all)
	 */
	int32 EditClothMapping(FRHICommandListImmediate& RHICmdList, FSkeletalMeshRenderData* RenderData, const TArray<TArray<int32>>& Vertices,
		TFunctionRef<bool(int32, int32, FMeshToMeshVertData&)> Edit, TFunctionRef<int32(int32, int32)> Which)
	{
		int32 Changed = 0;
		for (int32 LodIndex = 0; LodIndex < Vertices.Num() && LodIndex < RenderData->LODRenderData.Num(); ++LodIndex)
		{
			FSkeletalMeshLODRenderData& Lod = RenderData->LODRenderData[LodIndex];
			FSkeletalMeshVertexClothBuffer& Cloth = Lod.ClothVertexBuffer;
			const TArray<FClothBufferIndexMapping>& Mapping = Cloth.GetClothIndexMapping();
			const uint32 NumEntries = Cloth.GetNumVertices();
			if (Vertices[LodIndex].IsEmpty() || NumEntries == 0 || Cloth.GetVertexDataSize() != NumEntries * sizeof(FMeshToMeshVertData))
			{
				continue;
			}
			int32 LodChanged = 0;
			for (int32 Index = 0; Index < Vertices[LodIndex].Num(); ++Index)
			{
				const uint32 Vertex = uint32(Vertices[LodIndex][Index]);
				for (int32 S = 0; S < Lod.RenderSections.Num() && S < Mapping.Num(); ++S)
				{
					const FSkelMeshRenderSection& Section = Lod.RenderSections[S];
					const FClothBufferIndexMapping& M = Mapping[S];
					if (Vertex < Section.BaseVertexIndex || Vertex >= Section.BaseVertexIndex + Section.NumVertices || M.LODBiasStride == 0 || Section.NumVertices == 0)
					{
						continue;
					}
					const uint32 Influences = FMath::Max(1u, M.LODBiasStride / Section.NumVertices);
					// (every LOD bias the section's mapping holds: up to the next section's mapping, or the buffer's end)
					uint32 End = NumEntries;
					for (int32 Next = S + 1; Next < Mapping.Num(); ++Next)
					{
						if (Mapping[Next].LODBiasStride > 0)
						{
							End = Mapping[Next].MappingOffset;
							break;
						}
					}
					for (uint32 Bias = M.MappingOffset; Bias + M.LODBiasStride <= End; Bias += M.LODBiasStride)
					{
						const int32 One = Which(LodIndex, Index);
						for (uint32 K = uint32(FMath::Max(One, 0)); K < (One < 0 ? Influences : FMath::Min(uint32(One) + 1, Influences)); ++K)
						{
							const uint32 Entry = Bias + (Vertex - Section.BaseVertexIndex) * Influences + K;
							if (Entry < NumEntries && Edit(LodIndex, Index, Cloth.MappingData(Entry)))
							{
								++LodChanged;
							}
						}
					}
					break;
				}
			}
			if (LodChanged > 0 && Cloth.VertexBufferRHI)
			{
				const uint32 Bytes = Cloth.GetVertexDataSize();
				void* Gpu = RHICmdList.LockBuffer(Cloth.VertexBufferRHI, 0, Bytes, RLM_WriteOnly);
				FMemory::Memcpy(Gpu, &Cloth.MappingData(0), Bytes);
				RHICmdList.UnlockBuffer(Cloth.VertexBufferRHI);
			}
			Changed += LodChanged;
		}
		return Changed;
	}
}

int32 MwhMesh::SetClothSkinned(FRHICommandListImmediate& RHICmdList, FSkeletalMeshRenderData* RenderData, const TArray<TArray<int32>>& Vertices)
{
	return EditClothMapping(RHICmdList, RenderData, Vertices, [](int32, int32, FMeshToMeshVertData& Entry)
		{
			const bool bChange = Entry.SourceMeshVertIndices[3] != 0xFFFF;
			Entry.SourceMeshVertIndices[3] = 0xFFFF;
			return bChange;
		}, [](int32, int32) { return int32(INDEX_NONE); });
}

int32 MwhMesh::SetClothMapping(FRHICommandListImmediate& RHICmdList, FSkeletalMeshRenderData* RenderData, const TArray<TArray<int32>>& Vertices,
	const TArray<TArray<FMeshToMeshVertData>>& Entries)
{
	return EditClothMapping(RHICmdList, RenderData, Vertices, [&Entries](int32 Lod, int32 Index, FMeshToMeshVertData& Entry)
		{
			if (!Entries.IsValidIndex(Lod) || !Entries[Lod].IsValidIndex(Index))
			{
				return false;
			}
			Entry = Entries[Lod][Index];
			return true;
		}, [&Entries](int32 Lod, int32 Index)
		{
			// (its number among the vertex's: ReadClothMapping)
			return Entries.IsValidIndex(Lod) && Entries[Lod].IsValidIndex(Index) ? int32(Entries[Lod][Index].Padding) - 1 : int32(INDEX_NONE);
		});
}

void MwhMesh::Upload(FRHICommandListImmediate& RHICmdList, FSkeletalMeshRenderData* RenderData, const TArray<TArray<FVector3f>>& NewPositions,
	const TArray<TArray<uint8>>& NewTangents)
{
	for (int32 LodIndex = 0; LodIndex < NewPositions.Num() && LodIndex < RenderData->LODRenderData.Num(); ++LodIndex)
	{
		const TArray<FVector3f>& LodPositions = NewPositions[LodIndex];
		if (LodPositions.IsEmpty())
		{
			continue;
		}
		FSkeletalMeshLODRenderData& Lod = RenderData->LODRenderData[LodIndex];
		FPositionVertexBuffer& Positions = Lod.StaticVertexBuffers.PositionVertexBuffer;
		if (int32(Positions.GetNumVertices()) == LodPositions.Num())
		{
			const uint32 Bytes = Positions.GetNumVertices() * Positions.GetStride();
			if (void* Cpu = Positions.GetVertexData())
			{
				FMemory::Memcpy(Cpu, LodPositions.GetData(), Bytes);
			}
			if (Positions.VertexBufferRHI)
			{
				void* Gpu = RHICmdList.LockBuffer(Positions.VertexBufferRHI, 0, Bytes, RLM_WriteOnly);
				FMemory::Memcpy(Gpu, LodPositions.GetData(), Bytes);
				RHICmdList.UnlockBuffer(Positions.VertexBufferRHI);
			}
		}
		FStaticMeshVertexBuffer& Tangents = Lod.StaticVertexBuffers.StaticMeshVertexBuffer;
		if (!NewTangents.IsValidIndex(LodIndex))
		{
			continue;
		}
		const TArray<uint8>& LodTangents = NewTangents[LodIndex];
		if (LodTangents.Num() == Tangents.GetTangentSize())
		{
			if (void* Cpu = Tangents.GetTangentData())
			{
				FMemory::Memcpy(Cpu, LodTangents.GetData(), LodTangents.Num());
			}
			if (Tangents.TangentsVertexBuffer.VertexBufferRHI)
			{
				void* Gpu = RHICmdList.LockBuffer(Tangents.TangentsVertexBuffer.VertexBufferRHI, 0, LodTangents.Num(), RLM_WriteOnly);
				FMemory::Memcpy(Gpu, LodTangents.GetData(), LodTangents.Num());
				RHICmdList.UnlockBuffer(Tangents.TangentsVertexBuffer.VertexBufferRHI);
			}
		}
	}
}

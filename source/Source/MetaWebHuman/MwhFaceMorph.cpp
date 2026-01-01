#include "MwhFaceMorph.h"

#include "Animation/MorphTarget.h"
#include "Async/ParallelFor.h"
#include "Components/SkeletalMeshComponent.h"
#include "DNAReader.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/Compression.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "MwhUtil.h"
#include "RHI.h"
#include "RHIGlobals.h"
#include "Rendering/MorphTargetVertexInfoBuffers.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "RenderingThread.h"

TSharedPtr<FMwhFaceMorphBuild> MwhFaceMorph::Build(const IDNAReader& Dna, TConstArrayView<int16> DnaMesh, TConstArrayView<int32> DnaVertex,
	const TArray<FIntPoint>& Sections, FString& OutError)
{
	const double Start = FPlatformTime::Seconds();
	const int32 NumRender = DnaMesh.Num();
	const int32 NumMeshes = Dna.GetMeshCount();
	if (NumRender == 0 || DnaVertex.Num() != NumRender)
	{
		OutError = TEXT("the face's vertex map has no LOD 0");
		return nullptr;
	}

	// DNA vertex -> the render vertices drawn from it (UV seams and the like copy a vertex): a counting sort per mesh
	TArray<int32> MeshOffset, VertexCount;
	MeshOffset.SetNumUninitialized(NumMeshes + 1);
	VertexCount.SetNumUninitialized(NumMeshes);
	int32 Total = 0;
	for (int32 Mesh = 0; Mesh < NumMeshes; ++Mesh)
	{
		MeshOffset[Mesh] = Total;
		VertexCount[Mesh] = int32(Dna.GetVertexPositionCount(uint16(Mesh)));
		Total += VertexCount[Mesh];
	}
	MeshOffset[NumMeshes] = Total;
	TArray<int32> First;
	First.SetNumZeroed(Total + 1);
	auto Slot = [&](int32 Render) -> int32
	{
		const int32 Mesh = DnaMesh[Render], Vertex = DnaVertex[Render];
		return Mesh >= 0 && Mesh < NumMeshes && Vertex >= 0 && Vertex < VertexCount[Mesh] ? MeshOffset[Mesh] + Vertex : INDEX_NONE;
	};
	for (int32 Render = 0; Render < NumRender; ++Render)
	{
		const int32 S = Slot(Render);
		if (S != INDEX_NONE)
		{
			++First[S + 1];
		}
	}
	for (int32 Index = 0; Index < Total; ++Index)
	{
		First[Index + 1] += First[Index];
	}
	TArray<int32> Where, Cursor = First;
	Where.SetNumUninitialized(First[Total]);
	for (int32 Render = 0; Render < NumRender; ++Render)
	{
		const int32 S = Slot(Render);
		if (S != INDEX_NONE)
		{
			Where[Cursor[S]++] = Render;
		}
	}
	TArray<int16> SectionOf;
	SectionOf.Init(-1, NumRender);
	for (int32 Section = 0; Section < Sections.Num(); ++Section)
	{
		for (int32 Vertex = Sections[Section].X; Vertex < Sections[Section].X + Sections[Section].Y && Vertex < NumRender; ++Vertex)
		{
			SectionOf[Vertex] = int16(Section);
		}
	}

	// the LOD 0 targets that have deltas
	struct FJob
	{
		uint16 Mesh;
		uint16 Target;
	};
	TArray<FJob> Jobs;
	for (const uint16 Mesh : Dna.GetMeshIndicesForLOD(0))
	{
		for (uint16 Target = 0; Target < Dna.GetBlendShapeTargetCount(Mesh); ++Target)
		{
			if (Dna.GetBlendShapeTargetDeltaCount(Mesh, Target) > 0)
			{
				Jobs.Add({ Mesh, Target });
			}
		}
	}
	if (Jobs.IsEmpty())
	{
		OutError = TEXT("the DNA has no blend shapes");
		return nullptr;
	}
	TSharedPtr<FMwhFaceMorphBuild> Out = MakeShared<FMwhFaceMorphBuild>();
	Out->NumRenderVertices = NumRender;
	Out->Targets.SetNum(Jobs.Num());
	Out->Models.SetNum(Jobs.Num());
	ParallelFor(Jobs.Num(), [&](int32 Index)
		{
			const FJob& Job = Jobs[Index];
			FMwhFaceMorphBuild::FTarget& Target = Out->Targets[Index];
			Target.Name = FName(*(Dna.GetMeshName(Job.Mesh) + TEXT("__") + Dna.GetBlendShapeChannelName(Dna.GetBlendShapeChannelIndex(Job.Mesh, Job.Target))));
			const TArrayView<const uint32> Vertices = Dna.GetBlendShapeTargetVertexIndices(Job.Mesh, Job.Target);
			const TArrayView<const float> Xs = Dna.GetBlendShapeTargetDeltaXs(Job.Mesh, Job.Target);
			const TArrayView<const float> Ys = Dna.GetBlendShapeTargetDeltaYs(Job.Mesh, Job.Target);
			const TArrayView<const float> Zs = Dna.GetBlendShapeTargetDeltaZs(Job.Mesh, Job.Target);
			FMorphTargetLODModel& Model = Out->Models[Index];
			Model.Vertices.Reserve(Vertices.Num() + Vertices.Num() / 8);
			const int32 Base = MeshOffset[Job.Mesh];
			for (int32 Delta = 0; Delta < Vertices.Num() && Delta < Xs.Num() && Delta < Ys.Num() && Delta < Zs.Num(); ++Delta)
			{
				if (int32(Vertices[Delta]) >= VertexCount[Job.Mesh])
				{
					continue;
				}
				const int32 S = Base + int32(Vertices[Delta]);
				for (int32 At = First[S]; At < First[S + 1]; ++At)
				{
					FMorphTargetDelta& D = Model.Vertices.AddDefaulted_GetRef();
					D.SourceIdx = uint32(Where[At]);
					// (the delta as the reader gives it: the DNA reader adapters return engine axes already, a cloud rig's as stored and a legacy rig's with Y and Z exchanged,
					// which is how the Creator's own import takes them (MetaHumanInterchangeDnaTranslator); converting them again exchanges Y and Z of every delta of a cloud rig)
					D.PositionDelta = FVector3f(Xs[Delta], Ys[Delta], Zs[Delta]);
					D.TangentZDelta = FVector3f::ZeroVector;
				}
			}
			Model.Vertices.Sort([](const FMorphTargetDelta& A, const FMorphTargetDelta& B) { return A.SourceIdx < B.SourceIdx; });
			Model.NumVertices = Model.Vertices.Num();
			Model.NumBaseMeshVerts = NumRender;
			Model.bGeneratedByEngine = false;
			for (const FMorphTargetDelta& D : Model.Vertices)
			{
				Target.Sections.AddUnique(SectionOf[D.SourceIdx]);
			}
			Model.SectionIndices = Target.Sections;
			Target.NumDeltas = Model.NumVertices;
		});
	for (const FMwhFaceMorphBuild::FTarget& Target : Out->Targets)
	{
		Out->NumDeltas += Target.NumDeltas;
	}
	Out->BuildMs = MwhUtil::MsSince(Start);
	Out->Report.Add(FString::Printf(TEXT("morph targets=%d deltas=%lld render_vertices=%d build_ms=%.0f"), Out->Targets.Num(), Out->NumDeltas, NumRender, Out->BuildMs));
	return Out;
}

namespace
{
	/** The mesh's render data when it has a LOD 0 (null, and why in OutError, otherwise) */
	FSkeletalMeshRenderData* RenderDataWithLod0(USkeletalMesh* Mesh, FString* OutError = nullptr)
	{
		FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
		if (!RenderData || RenderData->LODRenderData.IsEmpty())
		{
			if (OutError)
			{
				*OutError = TEXT("the face mesh has no render data");
			}
			return nullptr;
		}
		return RenderData;
	}

	/** What the engine's morph encoder takes: the build's LOD 0 deltas, and the mesh's position error tolerance */
	TArray<const FMorphTargetLODModel*> ModelsOf(const FMwhFaceMorphBuild& Build)
	{
		TArray<const FMorphTargetLODModel*> Models;
		for (const FMorphTargetLODModel& Model : Build.Models)
		{
			Models.Add(&Model);
		}
		return Models;
	}
	float PositionTolerance(const USkeletalMesh& Mesh)
	{
		const FSkeletalMeshLODInfo* LodInfo = Mesh.GetLODInfo(0);
		return LodInfo ? LodInfo->MorphTargetPositionErrorTolerance : 0.01f;
	}

	/** LOD 0's morph buffers released (the render thread is done with them when this returns) */
	void ReleaseLod0(FSkeletalMeshLODRenderData& Lod0)
	{
		if (Lod0.MorphTargetVertexInfoBuffers.IsInitialized())
		{
			BeginReleaseResource(&Lod0.MorphTargetVertexInfoBuffers);
			FlushRenderingCommands();
		}
	}
}

bool MwhFaceMorph::Apply(USkeletalMesh* Mesh, USkeletalMeshComponent* Component, FMwhFaceMorphBuild& Build, FString& OutError)
{
	FSkeletalMeshRenderData* RenderData = RenderDataWithLod0(Mesh, &OutError);
	if (!RenderData)
	{
		return false;
	}
	FSkeletalMeshLODRenderData& Lod0 = RenderData->LODRenderData[0];
	if (int32(Lod0.GetNumVertices()) != Build.NumRenderVertices)
	{
		OutError = FString::Printf(TEXT("the morph targets are for %d render vertices, the face mesh's LOD 0 has %d"), Build.NumRenderVertices, int32(Lod0.GetNumVertices()));
		return false;
	}

	// LOD 0's GPU data: the pack's buffers as the engine serialises them, or encoded by the engine's own morph encoder from the deltas;
	// then initialised on the render thread
	ReleaseLod0(Lod0);
	if (!Build.Encoded.IsEmpty())
	{
		FMemoryReader Reader(Build.Encoded);
		Reader << Lod0.MorphTargetVertexInfoBuffers;
	}
	else
	{
		Lod0.MorphTargetVertexInfoBuffers.InitMorphResourcesStreaming(GMaxRHIShaderPlatform, Lod0.RenderSections, ModelsOf(Build), int32(Lod0.GetNumVertices()),
			PositionTolerance(*Mesh));
	}
	BeginInitResource(&Lod0.MorphTargetVertexInfoBuffers);

	// the morph targets, in the buffers' order; none of them has deltas on another LOD
	TArray<TObjectPtr<UMorphTarget>>& Registered = Mesh->GetMorphTargets();
	Registered.Reset();
	for (int32 Index = 0; Index < Build.Targets.Num(); ++Index)
	{
		UMorphTarget* Morph = NewObject<UMorphTarget>(Mesh, Build.Targets[Index].Name, RF_Transient);
		Morph->BaseSkelMesh = Mesh;
		TArray<FMorphTargetLODModel>& Lods = Morph->GetMorphLODModels();
		Lods.SetNum(RenderData->LODRenderData.Num());
		Lods[0].NumVertices = Build.Targets[Index].NumDeltas;
		Lods[0].NumBaseMeshVerts = Build.NumRenderVertices;
		Lods[0].SectionIndices = Build.Targets[Index].Sections;
		Lods[0].bGeneratedByEngine = false;
#if WITH_EDITOR
		// (an editor build counts a morph target's deltas in Vertices, not in NumVertices: the real ones where the build has them, else as many
		// empty ones; the GPU data above is what is drawn)
		if (Index < Build.Models.Num() && !Build.Models[Index].Vertices.IsEmpty())
		{
			Lods[0].Vertices = Build.Models[Index].Vertices;
		}
		else
		{
			Lods[0].Vertices.SetNum(Build.Targets[Index].NumDeltas);
		}
#endif
		Registered.Add(Morph);
	}
	Mesh->InitMorphTargets();
	if (Component)
	{
		Component->MarkRenderStateDirty();
	}
	return true;
}

bool MwhFaceMorph::Encode(USkeletalMesh* Mesh, FMwhFaceMorphBuild& Build, FString& OutError)
{
	const FSkeletalMeshRenderData* RenderData = RenderDataWithLod0(Mesh, &OutError);
	if (!RenderData)
	{
		return false;
	}
	const FSkeletalMeshLODRenderData& Lod0 = RenderData->LODRenderData[0];
	// (a buffer object of its own: the mesh's render resources are not touched)
	FMorphTargetVertexInfoBuffers Buffers;
	Buffers.InitMorphResourcesStreaming(SP_PCD3D_SM5, Lod0.RenderSections, ModelsOf(Build), int32(Lod0.GetNumVertices()), PositionTolerance(*Mesh));
	if (!Buffers.IsMorphCPUDataValid())
	{
		OutError = TEXT("the engine's morph encoder made nothing");
		return false;
	}
	FMemoryWriter Writer(Build.Encoded);
	Writer << Buffers;
	Build.Models.Reset();
	return !Build.Encoded.IsEmpty();
}

bool MwhFaceMorph::WritePack(const FString& Path, const FMwhRigPack& Pack, FString& OutError)
{
	if (!Pack.Morph || Pack.Morph->Encoded.IsEmpty())
	{
		OutError = TEXT("the pack's morph targets are not encoded");
		return false;
	}
	TArray<uint8> Bytes;
	FMemoryWriter Ar(Bytes);
	FString Magic = TEXT("MWHRIGP1");
	FString Name = Pack.Name, Family = Pack.Family;
	Ar << Magic << Name << Family;
	int32 NumRender = Pack.Morph->NumRenderVertices, NumTargets = Pack.Morph->Targets.Num();
	Ar << NumRender << NumTargets;
	for (const FMwhFaceMorphBuild::FTarget& Target : Pack.Morph->Targets)
	{
		FString TargetName = Target.Name.ToString();
		int32 NumDeltas = Target.NumDeltas;
		TArray<int32> Sections = Target.Sections;
		Ar << TargetName << NumDeltas << Sections;
	}
	TArray<uint8> Encoded = Pack.Morph->Encoded;
	Ar << Encoded;
	// the DNA deflated
	int32 DnaRaw = Pack.Dna.Num();
	int32 BoundSize = FCompression::CompressMemoryBound(NAME_Zlib, DnaRaw);
	TArray<uint8> Packed;
	Packed.SetNumUninitialized(BoundSize);
	int32 PackedSize = BoundSize;
	if (!FCompression::CompressMemory(NAME_Zlib, Packed.GetData(), PackedSize, Pack.Dna.GetData(), DnaRaw))
	{
		OutError = TEXT("the DNA could not be compressed");
		return false;
	}
	Packed.SetNum(PackedSize);
	Ar << DnaRaw << Packed;
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
	if (!FFileHelper::SaveArrayToFile(Bytes, *Path))
	{
		OutError = TEXT("cannot write ") + Path;
		return false;
	}
	return true;
}

bool MwhFaceMorph::ReadPack(const FString& Path, FMwhRigPack& OutPack, FString& OutError)
{
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Path))
	{
		OutError = TEXT("cannot read ") + Path;
		return false;
	}
	FMemoryReader Ar(Bytes);
	FString Magic;
	Ar << Magic;
	if (Magic != TEXT("MWHRIGP1"))
	{
		OutError = TEXT("not a rig pack: ") + Path;
		return false;
	}
	TSharedPtr<FMwhFaceMorphBuild> Morph = MakeShared<FMwhFaceMorphBuild>();
	int32 NumTargets = 0;
	Ar << OutPack.Name << OutPack.Family << Morph->NumRenderVertices << NumTargets;
	Morph->Targets.SetNum(NumTargets);
	for (FMwhFaceMorphBuild::FTarget& Target : Morph->Targets)
	{
		FString TargetName;
		Ar << TargetName << Target.NumDeltas << Target.Sections;
		Target.Name = FName(*TargetName);
		Morph->NumDeltas += Target.NumDeltas;
	}
	Ar << Morph->Encoded;
	int32 DnaRaw = 0;
	TArray<uint8> Packed;
	Ar << DnaRaw << Packed;
	if (Ar.IsError() || DnaRaw <= 0)
	{
		OutError = TEXT("the rig pack is cut short: ") + Path;
		return false;
	}
	OutPack.Dna.SetNumUninitialized(DnaRaw);
	if (!FCompression::UncompressMemory(NAME_Zlib, OutPack.Dna.GetData(), DnaRaw, Packed.GetData(), Packed.Num()))
	{
		OutError = TEXT("the rig pack's DNA cannot be inflated: ") + Path;
		return false;
	}
	OutPack.Morph = Morph;
	return true;
}

void MwhFaceMorph::Clear(USkeletalMesh* Mesh, USkeletalMeshComponent* Component)
{
	FSkeletalMeshRenderData* RenderData = RenderDataWithLod0(Mesh);
	if (!RenderData || Mesh->GetMorphTargets().IsEmpty())
	{
		return;
	}
	FSkeletalMeshLODRenderData& Lod0 = RenderData->LODRenderData[0];
	ReleaseLod0(Lod0);
	Lod0.MorphTargetVertexInfoBuffers.InitMorphResourcesStreaming(GMaxRHIShaderPlatform, Lod0.RenderSections, TConstArrayView<const FMorphTargetLODModel*>(), int32(Lod0.GetNumVertices()), 0.01f);
	Mesh->GetMorphTargets().Reset();
	Mesh->InitMorphTargets();
	if (Component)
	{
		Component->MarkRenderStateDirty();
	}
}

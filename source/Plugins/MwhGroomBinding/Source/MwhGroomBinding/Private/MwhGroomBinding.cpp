#include "MwhGroomBinding.h"

#include "Components/SkeletalMeshComponent.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "Engine/SkeletalMesh.h"
#include "GlobalShader.h"
#include "GroomBindingAsset.h"
#include "GroomComponent.h"
#include "GroomInstance.h"
#include "GroomResources.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/FileHelper.h"
#include "RHIGPUReadback.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "RenderingThread.h"
#include "ShaderCore.h"
#include "ShaderParameterStruct.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhGroomBinding, Log, All);

namespace
{
	TAutoConsoleVariable<bool> CVarBindNormals(TEXT("mwh.Hair.BindNormals"), true,
		TEXT("Grooms bound to a mesh whose shape changes at run time hold the mesh's vertex normals as they are now (after each "
			"committed change), as a binding built again on that mesh would (MwhGroomBinding.h); 0: the normals of the mesh the "
			"binding was built on"));

	class FMwhGroomRestNormalsCS : public FGlobalShader
	{
		DECLARE_GLOBAL_SHADER(FMwhGroomRestNormalsCS);
		SHADER_USE_PARAMETER_STRUCT(FMwhGroomRestNormalsCS, FGlobalShader);

		BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
			SHADER_PARAMETER(uint32, UniqueTriangleCount)
			SHADER_PARAMETER(uint32, SectionCount)
			SHADER_PARAMETER(uint32, TotalIndexCount)
			SHADER_PARAMETER(uint32, TotalVertexCount)
			SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SectionBaseIndices)
			SHADER_PARAMETER_SRV(Buffer<uint>, MeshIndexBuffer)
			SHADER_PARAMETER_SRV(Buffer<float4>, MeshTangentBuffer)
			SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, UniqueTriangleIndices)
			SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<float4>, RestPositions)
			SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float4>, OutRestPositions)
		END_SHADER_PARAMETER_STRUCT()

		static constexpr uint32 GroupSize = 64;

		static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
		{
			return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
		}
	};
	IMPLEMENT_GLOBAL_SHADER(FMwhGroomRestNormalsCS, "/Plugin/MwhGroomBinding/Private/MwhGroomRestNormals.usf", "MainCS", SF_Compute);

	/** What a rest root LOD resource was last written with (render thread) */
	struct FWritten
	{
		const FRDGPooledBuffer* Buffer = nullptr;
		uint32 AvailableCurves = 0;
		uint32 Serial = 0;
		bool operator==(const FWritten&) const = default;
	};
	TMap<const FHairStrandsLODRestRootResource*, FWritten> GWritten;

	void Rewrite(FRDGBuilder& GraphBuilder, FHairStrandsLODRestRootResource& Root, const FSkeletalMeshLODRenderData& Lod)
	{
		FRHIShaderResourceView* IndexSRV = Lod.MultiSizeIndexContainer.IsIndexBufferValid() ? Lod.MultiSizeIndexContainer.GetIndexBuffer()->GetSRV() : nullptr;
		FRHIShaderResourceView* TangentSRV = Lod.StaticVertexBuffers.StaticMeshVertexBuffer.GetTangentsSRV();
		const uint32 Elements = Root.RestUniqueTrianglePositionBuffer.Buffer->Desc.NumElements;
		const uint32 Triangles = FMath::Min(Root.GetBulkData().Header.UniqueTriangleCount, Elements / 3);
		if (!IndexSRV || !TangentSRV || Triangles == 0 || Lod.RenderSections.IsEmpty())
		{
			return;
		}
		TArray<uint32> SectionBases;
		for (const FSkelMeshRenderSection& Section : Lod.RenderSections)
		{
			SectionBases.Add(Section.BaseIndex);
		}
		FRDGBufferRef Sections = CreateVertexBuffer(GraphBuilder, TEXT("MwhGroom.SectionBaseIndices"),
			FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), SectionBases.Num()), SectionBases.GetData(), SectionBases.Num() * sizeof(uint32));
		FRDGBufferRef Rest = GraphBuilder.RegisterExternalBuffer(Root.RestUniqueTrianglePositionBuffer.Buffer);
		FRDGBufferRef UniqueTriangles = GraphBuilder.RegisterExternalBuffer(Root.UniqueTriangleIndexBuffer.Buffer);
		FRDGBufferRef Out = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(FVector4f), Triangles * 3), TEXT("MwhGroom.RestPositions"));

		FMwhGroomRestNormalsCS::FParameters* Parameters = GraphBuilder.AllocParameters<FMwhGroomRestNormalsCS::FParameters>();
		Parameters->UniqueTriangleCount = Triangles;
		Parameters->SectionCount = uint32(SectionBases.Num());
		Parameters->TotalIndexCount = uint32(Lod.MultiSizeIndexContainer.GetIndexBuffer()->Num());
		Parameters->TotalVertexCount = Lod.StaticVertexBuffers.StaticMeshVertexBuffer.GetNumVertices();
		Parameters->SectionBaseIndices = GraphBuilder.CreateSRV(Sections, PF_R32_UINT);
		Parameters->MeshIndexBuffer = IndexSRV;
		Parameters->MeshTangentBuffer = TangentSRV;
		Parameters->UniqueTriangleIndices = GraphBuilder.CreateSRV(UniqueTriangles, PF_R32_UINT);
		Parameters->RestPositions = GraphBuilder.CreateSRV(Rest, PF_A32B32G32R32F);
		Parameters->OutRestPositions = GraphBuilder.CreateUAV(Out, PF_A32B32G32R32F);
		TShaderMapRef<FMwhGroomRestNormalsCS> Shader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("MwhGroomBinding::RestNormals(%u)", Triangles), Shader, Parameters,
			FComputeShaderUtils::GetGroupCount(Triangles, FMwhGroomRestNormalsCS::GroupSize));
		AddCopyBufferPass(GraphBuilder, Rest, 0, Out, 0, uint64(Triangles) * 3 * sizeof(FVector4f));
		GraphBuilder.SetBufferAccessFinal(Rest, ERHIAccess::SRVMask);
	}
}

namespace MwhGroomBinding
{
	void Update(TConstArrayView<UGroomComponent*> Grooms, USkeletalMeshComponent* Target, uint32 ShapeSerial)
	{
		USkeletalMesh* Mesh = Target ? Target->GetSkeletalMeshAsset() : nullptr;
		FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
		if (!RenderData || !CVarBindNormals.GetValueOnGameThread())
		{
			return;
		}
		TArray<FHairStrandsRestRootResource*> Resources;
		for (UGroomComponent* Groom : Grooms)
		{
			UGroomBindingAsset* Binding = Groom && Groom->GroomAsset ? Groom->BindingAsset.Get() : nullptr;
			if (!Binding || Binding->GetTargetSkeletalMesh() != Mesh)
			{
				continue;
			}
			for (UGroomBindingAsset::FHairGroupResource& Group : Binding->GetHairGroupResources())
			{
				Resources.Add(Group.SimRootResources);
				Resources.Add(Group.RenRootResources);
				Resources.Append(Group.CardsRootResources);
			}
		}
		Resources.Remove(nullptr);
		if (Resources.IsEmpty())
		{
			return;
		}
		ENQUEUE_RENDER_COMMAND(MwhGroomBindingRestNormals)([Resources = MoveTemp(Resources), RenderData, ShapeSerial](FRHICommandListImmediate& RHICmdList)
			{
				TShaderMapRef<FMwhGroomRestNormalsCS> Shader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
				if (!Shader.IsValid())
				{
					return;
				}
				TArray<TPair<FHairStrandsLODRestRootResource*, int32>> Todo;
				TSet<const FHairStrandsLODRestRootResource*> Seen;
				for (FHairStrandsRestRootResource* Resource : Resources)
				{
					for (int32 LodIndex = 0; LodIndex < Resource->LODs.Num() && LodIndex < RenderData->LODRenderData.Num(); ++LodIndex)
					{
						FHairStrandsLODRestRootResource* Root = Resource->LODs[LodIndex];
						if (!Root || !Root->IsBulkDataValid() || !Root->IsDataValid() || !Root->RestUniqueTrianglePositionBuffer.Buffer
							|| !Root->UniqueTriangleIndexBuffer.Buffer)
						{
							continue;
						}
						Seen.Add(Root);
						const FWritten Now{ Root->RestUniqueTrianglePositionBuffer.Buffer.GetReference(), Root->AvailableCurveCount, ShapeSerial };
						const FWritten* Was = GWritten.Find(Root);
						if (!Was || !(*Was == Now))
						{
							Todo.Add({ Root, LodIndex });
							GWritten.Add(Root, Now);
						}
					}
				}
				// (the resources of grooms no longer worn: a freed resource's address can come back for a new one)
				for (auto It = GWritten.CreateIterator(); It; ++It)
				{
					if (!Seen.Contains(It.Key()))
					{
						It.RemoveCurrent();
					}
				}
				if (Todo.IsEmpty())
				{
					return;
				}
				FRDGBuilder GraphBuilder(RHICmdList, RDG_EVENT_NAME("MwhGroomBinding"));
				for (const TPair<FHairStrandsLODRestRootResource*, int32>& Job : Todo)
				{
					Rewrite(GraphBuilder, *Job.Key, RenderData->LODRenderData[Job.Value]);
				}
				GraphBuilder.Execute();
			});
	}

	bool DumpStrandPoints(UGroomComponent* Groom, const FString& PathBase, FString& OutReport)
	{
		OutReport.Reset();
		if (!Groom)
		{
			OutReport = TEXT("no groom");
			return false;
		}
		bool bAny = false;
		for (uint32 Group = 0; Group < Groom->GetGroupCount(); ++Group)
		{
			FHairGroupInstance* Instance = Groom->GetGroupInstance(int32(Group));
			if (!Instance || !Instance->Strands.IsValid() || !Instance->Strands.DeformedResource)
			{
				OutReport += FString::Printf(TEXT("group%u: no deformed strands; "), Group);
				continue;
			}
			FHairStrandsDeformedResource* Deformed = Instance->Strands.DeformedResource;
			const uint32 PointCount = Instance->Strands.GetData().GetNumPoints();
			const uint32 CurveCount = Instance->Strands.GetData().GetNumCurves();
			FRDGExternalBuffer& External = Deformed->GetBuffer(FHairStrandsDeformedResource::Current);
			if (!External.Buffer.IsValid())
			{
				OutReport += FString::Printf(TEXT("group%u: no position buffer; "), Group);
				continue;
			}
			FRHIBuffer* Source = External.Buffer->GetRHI();
			const uint32 Bytes = FMath::Min<uint32>(External.Buffer->GetSize(), PointCount * uint32(sizeof(FHairStrandsPositionFormat::Type)));
			const FVector Offset = Deformed->GetPositionOffset(FHairStrandsDeformedResource::Current);
			TSharedRef<FRHIGPUBufferReadback> Readback = MakeShared<FRHIGPUBufferReadback>(TEXT("MwhStrandPoints"));
			ENQUEUE_RENDER_COMMAND(MwhStrandPointsReadback)([Readback, Source, Bytes](FRHICommandListImmediate& RHICmdList)
				{
					RHICmdList.Transition(FRHITransitionInfo(Source, ERHIAccess::Unknown, ERHIAccess::CopySrc));
					Readback->EnqueueCopy(RHICmdList, Source, Bytes);
					RHICmdList.Transition(FRHITransitionInfo(Source, ERHIAccess::CopySrc, ERHIAccess::SRVMask));
					RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				});
			FlushRenderingCommands();
			const double Start = FPlatformTime::Seconds();
			while (!Readback->IsReady() && FPlatformTime::Seconds() - Start < 10.0)
			{
				FPlatformProcess::Sleep(0.01f);
			}
			if (!Readback->IsReady())
			{
				OutReport += FString::Printf(TEXT("group%u: readback timed out; "), Group);
				continue;
			}
			TSharedRef<TArray<uint8>> Copy = MakeShared<TArray<uint8>>();
			ENQUEUE_RENDER_COMMAND(MwhStrandPointsLock)([Readback, Copy, Bytes](FRHICommandListImmediate&)
			{
				const void* Data = Readback->Lock(Bytes);
				Copy->SetNumUninitialized(int32(Bytes));
				FMemory::Memcpy(Copy->GetData(), Data, Bytes);
				Readback->Unlock();
			});
			FlushRenderingCommands();
			const FTransform& Local = Groom->GetComponentTransform();
			const FString Json = FString::Printf(
				TEXT("{\"points\":%u,\"curves\":%u,\"bytes\":%u,\"offset\":[%.6f,%.6f,%.6f],\"component_location\":[%.5f,%.5f,%.5f],\"component_rotation\":[%.5f,%.5f,%.5f,%.5f],\"component_scale\":[%.5f,%.5f,%.5f]}"),
				PointCount, CurveCount, Bytes, Offset.X, Offset.Y, Offset.Z,
				Local.GetLocation().X, Local.GetLocation().Y, Local.GetLocation().Z,
				Local.GetRotation().X, Local.GetRotation().Y, Local.GetRotation().Z, Local.GetRotation().W,
				Local.GetScale3D().X, Local.GetScale3D().Y, Local.GetScale3D().Z);
			const FString Base = FString::Printf(TEXT("%s_g%u"), *PathBase, Group);
			TArrayView<const uint8> View(Copy->GetData(), Copy->Num());
			const bool bOk = FFileHelper::SaveArrayToFile(View, *(Base + TEXT(".bin"))) && FFileHelper::SaveStringToFile(Json, *(Base + TEXT(".json")));
			OutReport += FString::Printf(TEXT("group%u: points=%u curves=%u ok=%d; "), Group, PointCount, CurveCount, bOk ? 1 : 0);
			bAny |= bOk;
		}
		return bAny;
	}
}

class FMwhGroomBindingModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("MwhGroomBinding"));
		check(Plugin.IsValid());
		AddShaderSourceDirectoryMapping(TEXT("/Plugin/MwhGroomBinding"), FPaths::Combine(Plugin->GetBaseDir(), TEXT("Shaders")));
	}
};

IMPLEMENT_MODULE(FMwhGroomBindingModule, MwhGroomBinding)

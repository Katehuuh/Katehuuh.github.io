// Follows Epic's own code or material graph step by step: under Epic's terms (the Unreal Engine EULA), not under this repository's MIT licence (LICENSE).
#include "MwhHairVoxelsPasses.h"

#include "DataDrivenShaderPlatformInfo.h"
#include "DeferredShadingRenderer.h"		// FGlobalIlluminationPluginResources (Renderer private)
#include "GlobalShader.h"
#include "HAL/IConsoleManager.h"
#include "HairStrands/HairStrandsData.h"	// FHairStrandsViewData, FHairStrandsVoxelResources (Renderer private)
#include "HairStrandsDefinitions.h"
#include "HairStrandsInterface.h"
#include "RenderGraphBlackboard.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RHI.h"
#include "RHIGPUReadback.h"
#include "ScenePrivate.h"
#include "SceneViewState.h"				// FSceneViewState (Renderer private)
#include "SceneRendering.h"					// FViewInfo (Renderer private)
#include "ShaderParameterStruct.h"

#include <atomic>

DEFINE_LOG_CATEGORY(LogMwhHairVoxels);

/** Per render graph: the opaque scene depth kept for each view (KeepOpaqueDepth), for the handler that runs later in the same graph. */
struct FMwhHairVoxelsOpaqueDepths
{
	static const int32 MaxViews = 8;
	int32 Num = 0;
	const FSceneView* Views[MaxViews] = {};
	FRDGTextureRef Depths[MaxViews] = {};
};
RDG_REGISTER_BLACKBOARD_STRUCT(FMwhHairVoxelsOpaqueDepths);

namespace
{
	TAutoConsoleVariable<int32> CVarMode(
		TEXT("r.MwhHairVoxels"), 1,
		TEXT("Fills the engine's hair voxel pages through a storage buffer instead of atomics on the page texture.\n")
		TEXT(" 0: off\n")
		TEXT(" 1: on where hair voxelization is enabled and the shading language has no texture atomics (WebGPU)\n")
		TEXT(" 2: on wherever hair voxelization is enabled; the plugin's voxels replace the engine's (tests)"),
		ECVF_RenderThreadSafe);

	TAutoConsoleVariable<int32> CVarPasses(
		TEXT("r.MwhHairVoxels.Passes"), 1,
		TEXT("0: the plugin keeps its slot in the frame but adds no pass that changes the voxels (tests)."),
		ECVF_RenderThreadSafe);

	TAutoConsoleVariable<int32> CVarStats(
		TEXT("r.MwhHairVoxels.Stats"), 0,
		TEXT("N > 0: every N frames, reads back and logs what the hair voxel pages hold (page counts, voxel counts, a hash per mip)."),
		ECVF_RenderThreadSafe);

	TAutoConsoleVariable<int32> CVarStrandSamples(
		TEXT("r.MwhHairVoxels.StrandSamples"), 8,
		TEXT("Draws hair strands as wide as with this many visibility samples where the platform gives the hair fewer.\n")
		TEXT("The engine never draws a strand thinner than a visibility sample's footprint, and that is twice as wide at the\n")
		TEXT("web's 4 samples as at 8: the hair is lighter and wirier there.\n")
		TEXT(" 0: off\n")
		TEXT(" N: on WebGPU (which cannot have more than 4 samples)\n")
		TEXT("-N: on every platform (tests)"),
		ECVF_RenderThreadSafe);

	// What the strands' minimum radii of a view are multiplied with (1: nothing to do); set on the game thread
	std::atomic<float> GStrandRadiusScale{ 1.f };

	// The engine's share of a pixel that one visibility sample stands for (HairStrandsUtils.cpp, SampleCountToSubPixelSize;
	// Tools/generate_shaders.py checks the engine still has these numbers)
	float SubPixelSize(int32 SampleCount)
	{
		switch (SampleCount)
		{
		case 2: return 8.f / 16.f;
		case 4: return 8.f / 16.f;
		case 8: return 4.f / 16.f;
		default: return 1.f;
		}
	}

	// The thread group the engine builds its per-page indirect dispatch arguments for: X runs over the voxels of a page,
	// Z over the allocated pages (HairStrandsVoxelization.cpp, GHairVoxel_GroupSize_NumVoxelPerPage_1_NumAllocatedPage;
	// Tools/generate_shaders.py checks the engine still has these numbers)
	const FIntVector PageGroupSize(64, 0, 16);
	const uint32 LinearGroupSize = 64;
	const uint32 StatCount = 24;

	void SetPageGroupSize(FShaderCompilerEnvironment& OutEnvironment)
	{
		OutEnvironment.SetDefine(TEXT("GROUP_SIZE_X"), PageGroupSize.X);
		OutEnvironment.SetDefine(TEXT("GROUP_SIZE_Y"), PageGroupSize.Y);
		OutEnvironment.SetDefine(TEXT("GROUP_SIZE_Z"), PageGroupSize.Z);
	}

	bool SupportsHairStrands(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsHairStrandsSupported(EHairStrandsShaderType::Strands, Parameters.Platform);
	}

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Shaders. The scatter and the opaque injection are the engine's (FVoxelRasterComputeCS, FVirtualVoxelInjectOpaqueCS)
	// from the generated file: the same parameters, the page texture replaced by the buffer. The two mip shaders are the
	// engine's own file compiled as it compiles it (its shader classes are private to the Renderer).

	class FMwhHairVoxelScatterCS : public FGlobalShader
	{
		DECLARE_GLOBAL_SHADER(FMwhHairVoxelScatterCS);
		SHADER_USE_PARAMETER_STRUCT(FMwhHairVoxelScatterCS, FGlobalShader);

		class FCulling : SHADER_PERMUTATION_BOOL("PERMUTATION_CULLING");
		using FPermutationDomain = TShaderPermutationDomain<FCulling>;

		BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
			SHADER_PARAMETER_STRUCT(FHairStrandsVoxelCommonParameters, VirtualVoxelParams)
			SHADER_PARAMETER(uint32, MacroGroupId)
			SHADER_PARAMETER(uint32, MaxRasterCount)
			SHADER_PARAMETER(uint32, FrameIdMod8)
			SHADER_PARAMETER_STRUCT_INCLUDE(FHairStrandsInstanceParameters, HairInstance)
			SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, OutVoxelBuffer)
			SHADER_PARAMETER(uint32, VertexCount)
			SHADER_PARAMETER(float, CoverageScale)
		END_SHADER_PARAMETER_STRUCT()

	public:
		static uint32 GetGroupSize() { return HAIR_VERTEXCOUNT_GROUP_SIZE; }
		static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters) { return SupportsHairStrands(Parameters); }
		static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
		{
			FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
			OutEnvironment.SetDefine(TEXT("SHADER_RASTERCOMPUTE"), 1);
			OutEnvironment.SetDefine(TEXT("GROUP_SIZE"), GetGroupSize());
		}
	};

	class FMwhHairVoxelInjectOpaqueCS : public FGlobalShader
	{
		DECLARE_GLOBAL_SHADER(FMwhHairVoxelInjectOpaqueCS);
		SHADER_USE_PARAMETER_STRUCT(FMwhHairVoxelInjectOpaqueCS, FGlobalShader);

		BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
			SHADER_PARAMETER_STRUCT(FHairStrandsVoxelCommonParameters, VirtualVoxelParams)
			SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneDepthTexture)
			SHADER_PARAMETER(uint32, MacroGroupId)
			SHADER_PARAMETER(FVector2f, SceneDepthResolution)
			SHADER_PARAMETER(uint32, VoxelBiasCount)
			SHADER_PARAMETER(uint32, VoxelMarkCount)
			RDG_BUFFER_ACCESS(IndirectDispatchArgs, ERHIAccess::IndirectArgs)
			SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, OutVoxelBuffer)
			SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, ViewUniformBuffer)
		END_SHADER_PARAMETER_STRUCT()

	public:
		static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters) { return SupportsHairStrands(Parameters); }
		static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
		{
			FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
			OutEnvironment.SetDefine(TEXT("SHADER_INJECTOPAQUE_VIRTUALVOXEL"), 1);
			SetPageGroupSize(OutEnvironment);
		}
	};

	class FMwhHairVoxelCopyDepthCS : public FGlobalShader
	{
		DECLARE_GLOBAL_SHADER(FMwhHairVoxelCopyDepthCS);
		SHADER_USE_PARAMETER_STRUCT(FMwhHairVoxelCopyDepthCS, FGlobalShader);

		BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
			SHADER_PARAMETER_RDG_TEXTURE(Texture2D, SceneDepthTexture)
			SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float>, OutDepth)
		END_SHADER_PARAMETER_STRUCT()

	public:
		static const uint32 GroupSize = 8;
		static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters) { return SupportsHairStrands(Parameters); }
		static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
		{
			FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
			OutEnvironment.SetDefine(TEXT("SHADER_COPY_DEPTH"), 1);
			OutEnvironment.SetDefine(TEXT("GROUP_SIZE"), GroupSize);
		}
	};

	class FMwhHairVoxelResolveCS : public FGlobalShader
	{
		DECLARE_GLOBAL_SHADER(FMwhHairVoxelResolveCS);
		SHADER_USE_PARAMETER_STRUCT(FMwhHairVoxelResolveCS, FGlobalShader);

		BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
			SHADER_PARAMETER(uint32, PageResolution)
			SHADER_PARAMETER(uint32, PageCount)
			SHADER_PARAMETER(FIntVector, PageCountResolution)
			SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, AllocatedPageCountBuffer)
			SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, VoxelBuffer)
			SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D<uint>, OutPageTexture)
			RDG_BUFFER_ACCESS(IndirectDispatchArgs, ERHIAccess::IndirectArgs)
		END_SHADER_PARAMETER_STRUCT()

	public:
		static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters) { return SupportsHairStrands(Parameters); }
		static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
		{
			FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
			OutEnvironment.SetDefine(TEXT("SHADER_RESOLVE"), 1);
			SetPageGroupSize(OutEnvironment);
		}
	};

	class FMwhHairVoxelPageToPageIndexCS : public FGlobalShader
	{
		DECLARE_GLOBAL_SHADER(FMwhHairVoxelPageToPageIndexCS);
		SHADER_USE_PARAMETER_STRUCT(FMwhHairVoxelPageToPageIndexCS, FGlobalShader);

		BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
			SHADER_PARAMETER(uint32, PageIndexCount)
			SHADER_PARAMETER(uint32, PageCount)
			SHADER_PARAMETER(uint32, PageResolution)
			SHADER_PARAMETER(uint32, MacroGroupCount)
			SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, PageIndexBuffer)
			SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FPackedVirtualVoxelNodeDesc>, NodeDescBuffer)
			SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, OutPageToPageIndexBuffer)
		END_SHADER_PARAMETER_STRUCT()

	public:
		static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters) { return SupportsHairStrands(Parameters); }
		static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
		{
			FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
			OutEnvironment.SetDefine(TEXT("SHADER_PAGE_TO_PAGE_INDEX"), 1);
			OutEnvironment.SetDefine(TEXT("GROUP_SIZE"), LinearGroupSize);
		}
	};

	// The engine's FVirtualVoxelGenerateMipCS
	class FMwhHairVoxelMipCS : public FGlobalShader
	{
		DECLARE_GLOBAL_SHADER(FMwhHairVoxelMipCS);
		SHADER_USE_PARAMETER_STRUCT(FMwhHairVoxelMipCS, FGlobalShader);

		class FAggregate : SHADER_PERMUTATION_BOOL("PERMUTATION_MIP_AGGREGATE");
		using FPermutationDomain = TShaderPermutationDomain<FAggregate>;

		BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
			SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer, AllocatedPageCountBuffer)
			SHADER_PARAMETER(FIntVector, PageCountResolution)
			SHADER_PARAMETER(uint32, PageResolution)
			SHADER_PARAMETER(uint32, SourceMip)
			SHADER_PARAMETER(uint32, TargetMip)
			SHADER_PARAMETER(uint32, bPatchEmptyPage)
			SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, PageToPageIndexBuffer)
			SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, OutPageIndexBuffer)
			RDG_BUFFER_ACCESS(IndirectDispatchArgs, ERHIAccess::IndirectArgs)
			SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture3D, InDensityTexture)
			SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D, OutDensityTexture)
			SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D, OutDensityTexture2)
			SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture3D, OutDensityTexture1)
		END_SHADER_PARAMETER_STRUCT()

	public:
		static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters) { return SupportsHairStrands(Parameters); }
		static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
		{
			FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
			OutEnvironment.SetDefine(TEXT("SHADER_MIP_VIRTUALVOXEL"), 1);
			SetPageGroupSize(OutEnvironment);
		}
	};

	// The engine's FVirtualVoxelIndirectArgMipCS
	class FMwhHairVoxelMipIndirectArgsCS : public FGlobalShader
	{
		DECLARE_GLOBAL_SHADER(FMwhHairVoxelMipIndirectArgsCS);
		SHADER_USE_PARAMETER_STRUCT(FMwhHairVoxelMipIndirectArgsCS, FGlobalShader);

		BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
			SHADER_PARAMETER(uint32, PageResolution)
			SHADER_PARAMETER(uint32, TargetMipIndex)
			SHADER_PARAMETER(FIntVector, DispatchGroupSize)
			SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer, InIndirectArgs)
			SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer, OutIndirectArgs)
		END_SHADER_PARAMETER_STRUCT()

	public:
		static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters) { return SupportsHairStrands(Parameters); }
		static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
		{
			FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
			OutEnvironment.SetDefine(TEXT("SHADER_MIP_INDIRECTARGS"), 1);
		}
	};

	class FMwhHairVoxelStatsCS : public FGlobalShader
	{
		DECLARE_GLOBAL_SHADER(FMwhHairVoxelStatsCS);
		SHADER_USE_PARAMETER_STRUCT(FMwhHairVoxelStatsCS, FGlobalShader);

		BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
			SHADER_PARAMETER(uint32, PageResolution)
			SHADER_PARAMETER(uint32, PageCount)
			SHADER_PARAMETER(uint32, PageIndexCount)
			SHADER_PARAMETER(uint32, MipCount)
			SHADER_PARAMETER(FIntVector, PageCountResolution)
			SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, AllocatedPageCountBuffer)
			SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, PageIndexBuffer)
			SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, PageToPageIndexBuffer)
			SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FPackedVirtualVoxelNodeDesc>, NodeDescBuffer)
			SHADER_PARAMETER_RDG_TEXTURE(Texture3D<uint>, PageTexture)
			SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, OutStats)
			RDG_BUFFER_ACCESS(IndirectDispatchArgs, ERHIAccess::IndirectArgs)
		END_SHADER_PARAMETER_STRUCT()

	public:
		static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters) { return SupportsHairStrands(Parameters); }
		static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
		{
			FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
			OutEnvironment.SetDefine(TEXT("SHADER_STATS"), 1);
			SetPageGroupSize(OutEnvironment);
		}
	};

	// The generated file (Tools/generate_shaders.py), the plugin's own, and the engine's
	#define MWH_GENERATED_SCATTER_FILE "/Plugin/MwhHairVoxels/Private/Generated/HairVoxelScatter.usf"
	#define MWH_RESOLVE_FILE "/Plugin/MwhHairVoxels/Private/HairVoxelResolve.usf"
	#define MWH_ENGINE_VOXEL_FILE "/Engine/Private/HairStrands/HairStrandsVoxelRasterCompute.usf"

	IMPLEMENT_GLOBAL_SHADER(FMwhHairVoxelScatterCS, MWH_GENERATED_SCATTER_FILE, "MainCS", SF_Compute);
	IMPLEMENT_GLOBAL_SHADER(FMwhHairVoxelInjectOpaqueCS, MWH_GENERATED_SCATTER_FILE, "MainCS", SF_Compute);
	IMPLEMENT_GLOBAL_SHADER(FMwhHairVoxelCopyDepthCS, MWH_RESOLVE_FILE, "CopyDepthCS", SF_Compute);
	IMPLEMENT_GLOBAL_SHADER(FMwhHairVoxelResolveCS, MWH_RESOLVE_FILE, "ResolveCS", SF_Compute);
	IMPLEMENT_GLOBAL_SHADER(FMwhHairVoxelPageToPageIndexCS, MWH_RESOLVE_FILE, "PageToPageIndexCS", SF_Compute);
	IMPLEMENT_GLOBAL_SHADER(FMwhHairVoxelStatsCS, MWH_RESOLVE_FILE, "StatsCS", SF_Compute);
	IMPLEMENT_GLOBAL_SHADER(FMwhHairVoxelMipCS, MWH_ENGINE_VOXEL_FILE, "MainCS", SF_Compute);
	IMPLEMENT_GLOBAL_SHADER(FMwhHairVoxelMipIndirectArgsCS, MWH_ENGINE_VOXEL_FILE, "MainCS", SF_Compute);

	///////////////////////////////////////////////////////////////////////////////////////////////////
	// Render thread state

	struct FStatsReadback
	{
		TUniquePtr<FRHIGPUBufferReadback> Readback;
		uint32 FrameNumber = 0;
		bool bPluginVoxels = false;
	};

	struct FRenderState
	{
		// One uint per texel of the voxel page texture's first mip. All zero between frames: the resolve pass leaves it so
		TRefCountPtr<FRDGPooledBuffer> VoxelBuffer;
		uint32 LastFillFrame = 0;
		TArray<FStatsReadback> Readbacks;
		uint32 LastStatsFrame = 0;
		bool bWarnedDepth = false;
	};

	FRenderState& GetRenderState()
	{
		static FRenderState State;
		return State;
	}

	// The engine's voxelization settings that the plugin's passes repeat (the engine keeps them in file-statics of the
	// Renderer, behind console variables). Written on the game thread (UpdateEngineSettings), read on the render thread;
	// the initial values are the engine's defaults.
	struct FEngineSettings
	{
		std::atomic<bool> bInjectOpaqueDepth{ true };
		std::atomic<int32> InjectOpaqueBiasCount{ 3 };
		std::atomic<int32> InjectOpaqueMarkCount{ 6 };
		std::atomic<int32> MaxRasterCount{ 32 };
		std::atomic<bool> bPatchEmptyPages{ true };
	};
	FEngineSettings GEngineSettings;

	int32 EngineVoxelInt(const TCHAR* Name, int32 EngineDefault)
	{
		const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
		return Variable ? Variable->GetInt() : EngineDefault;
	}

	struct FVoxelInstance
	{
		uint32 MacroGroupId = 0;
		const FHairGroupPublicData* Data = nullptr;
	};

	// As the engine's GetHairStrandsInstanceParameters (HairStrandsVisibility.cpp, not exported) with its buffers
	// registered from their pooled buffers: the frame's own references are gone once the hair pre-pass has ended
	void SetInstanceParameters(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FHairGroupPublicData& Data, bool bCulling, FHairStrandsInstanceParameters& Out)
	{
		const FHairGroupPublicData::FVertexFactoryInput& VFInput = Data.VFInput;

		FHairStrandsInstanceCommonParameters& Common = Out.HairStrandsVF.Common;
		Common = VFInput.Strands.Common;
		Common.LocalToWorldPrimitiveTransform = FMatrix44f(VFInput.LocalToWorldTransform.ToMatrixWithScale());
		FTransform LocalToTranslatedWorld = VFInput.LocalToWorldTransform;
		LocalToTranslatedWorld.AddToTranslation(View.ViewMatrices.GetPreViewTranslation());
		Common.LocalToTranslatedWorldPrimitiveTransform = FMatrix44f(LocalToTranslatedWorld.ToMatrixWithScale());

		FHairStrandsInstanceResourceParameters& Resources = Out.HairStrandsVF.Resources;
		Resources.PositionBuffer = Register(GraphBuilder, VFInput.Strands.PositionBufferExternal, ERDGImportedBufferFlags::CreateSRV).SRV;
		Resources.PositionOffsetBuffer = Register(GraphBuilder, VFInput.Strands.PositionOffsetBufferExternal, ERDGImportedBufferFlags::CreateSRV).SRV;
		Resources.CurveBuffer = Register(GraphBuilder, VFInput.Strands.CurveBufferExternal, ERDGImportedBufferFlags::CreateSRV).SRV;
		Resources.PointToCurveBuffer = Register(GraphBuilder, VFInput.Strands.PointToCurveBufferExternal, ERDGImportedBufferFlags::CreateSRV).SRV;
		Resources.CurveAttributeBuffer = Register(GraphBuilder, VFInput.Strands.CurveAttributeBufferExternal, ERDGImportedBufferFlags::CreateSRV).SRV;
		Resources.PointAttributeBuffer = Register(GraphBuilder, VFInput.Strands.PointAttributeBufferExternal, ERDGImportedBufferFlags::CreateSRV).SRV;
		Resources.CurveMappingBuffer = Register(GraphBuilder, VFInput.Strands.CurveMappingBufferExternal, ERDGImportedBufferFlags::CreateSRV).SRV;
		Resources.PointMappingBuffer = Register(GraphBuilder, VFInput.Strands.PointMappingBufferExternal, ERDGImportedBufferFlags::CreateSRV).SRV;

		FHairStrandsInstanceCullingParameters& Culling = Out.HairStrandsVF.Culling;
		Culling.bCullingEnable = 0;
		if (bCulling)
		{
			const FRDGImportedBuffer IndirectBuffer = Register(GraphBuilder, Data.GetDrawIndirectRasterComputeBuffer(), ERDGImportedBufferFlags::CreateSRV);
			Culling.bCullingEnable = 1;
			Culling.CullingIndirectBuffer = IndirectBuffer.SRV;
			Culling.CullingIndexBuffer = RegisterAsSRV(GraphBuilder, Data.GetCulledVertexIdBuffer());
			Culling.CullingIndirectBufferArgs = IndirectBuffer.Buffer;
		}
	}

	FRDGBufferRef RegisterVoxelBuffer(FRDGBuilder& GraphBuilder, FRenderState& State, uint32 VoxelCount)
	{
		if (State.VoxelBuffer.IsValid() && State.VoxelBuffer->Desc.NumElements == VoxelCount)
		{
			return GraphBuilder.RegisterExternalBuffer(State.VoxelBuffer);
		}
		FRDGBufferRef Buffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), VoxelCount), TEXT("MwhHairVoxels.VoxelBuffer"));
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Buffer), 0u);
		State.VoxelBuffer = GraphBuilder.ConvertToExternalBuffer(Buffer);
		UE_LOG(LogMwhHairVoxels, Log, TEXT("voxel buffer: %u voxels, %.1f MB"), VoxelCount, VoxelCount * sizeof(uint32) / (1024.0 * 1024.0));
		return Buffer;
	}

	// The inverse of the engine's page index buffer, for the pages its entries name now
	FRDGBufferRef AddPageToPageIndexPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FHairStrandsVoxelCommonParameters& Common)
	{
		FRDGBufferRef PageToPageIndex = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), Common.PageCount), TEXT("MwhHairVoxels.PageToPageIndex"));
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(PageToPageIndex, PF_R32_UINT), 0xFFFFFFFFu);

		FMwhHairVoxelPageToPageIndexCS::FParameters* Parameters = GraphBuilder.AllocParameters<FMwhHairVoxelPageToPageIndexCS::FParameters>();
		Parameters->PageIndexCount = Common.PageIndexCount;
		Parameters->PageCount = Common.PageCount;
		Parameters->PageResolution = Common.PageResolution;
		Parameters->MacroGroupCount = Common.NodeDescCount;
		Parameters->PageIndexBuffer = Common.PageIndexBuffer;
		Parameters->NodeDescBuffer = Common.NodeDescBuffer;
		Parameters->OutPageToPageIndexBuffer = GraphBuilder.CreateUAV(PageToPageIndex, PF_R32_UINT);
		TShaderMapRef<FMwhHairVoxelPageToPageIndexCS> Shader(View.ShaderMap);
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("MwhHairVoxels::PageToPageIndex"), Shader, Parameters,
			FIntVector(FMath::DivideAndRoundUp(Common.PageIndexCount, LinearGroupSize), 1, 1));
		return PageToPageIndex;
	}

	// The engine's AddVirtualVoxelGenerateMipPass (HairStrandsVoxelization.cpp), with the plugin's own page table
	void AddMipPasses(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FHairStrandsVoxelResources& Voxels, FRDGBufferRef PageToPageIndex)
	{
		const FHairStrandsVoxelCommonParameters& Common = Voxels.Parameters.Common;
		const uint32 MipCount = Voxels.PageTexture->Desc.NumMips;
		if (MipCount < 4)
		{
			return;
		}

		TArray<FRDGBufferRef, TInlineAllocator<8>> MipIndirectArgs;
		for (uint32 TargetMip = 1; TargetMip < MipCount; ++TargetMip)
		{
			FRDGBufferRef Args = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateIndirectDesc<FRHIDispatchIndirectParameters>(), TEXT("MwhHairVoxels.MipIndirectArgs"));
			MipIndirectArgs.Add(Args);

			FMwhHairVoxelMipIndirectArgsCS::FParameters* Parameters = GraphBuilder.AllocParameters<FMwhHairVoxelMipIndirectArgsCS::FParameters>();
			Parameters->PageResolution = Common.PageResolution;
			Parameters->TargetMipIndex = TargetMip;
			Parameters->DispatchGroupSize = PageGroupSize;
			Parameters->InIndirectArgs = GraphBuilder.CreateSRV(Voxels.IndirectArgsBuffer);
			Parameters->OutIndirectArgs = GraphBuilder.CreateUAV(Args);
			TShaderMapRef<FMwhHairVoxelMipIndirectArgsCS> Shader(View.ShaderMap);
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("MwhHairVoxels::MipIndirectArgs"), Shader, Parameters, FIntVector(1, 1, 1));
		}

		// (the engine leaves the pages alone on AMD PC hardware)
		const bool bPatchEmptyPages = GEngineSettings.bPatchEmptyPages.load(std::memory_order_relaxed) && !(IsPCPlatform(View.GetShaderPlatform()) && IsRHIDeviceAMD());
		FRDGBufferSRVRef PageToPageIndexSRV = GraphBuilder.CreateSRV(PageToPageIndex, PF_R32_UINT);
		FRDGBufferUAVRef PageIndexUAV = GraphBuilder.CreateUAV(Voxels.PageIndexBuffer, PF_R32_UINT);

		// The last pass writes the three smallest mips at once
		for (uint32 SourceMip = 0; SourceMip < MipCount - 3; ++SourceMip)
		{
			const uint32 TargetMip = SourceMip + 1;
			const bool bAggregate = (Common.PageResolution >> TargetMip) <= 4;

			FMwhHairVoxelMipCS::FParameters* Parameters = GraphBuilder.AllocParameters<FMwhHairVoxelMipCS::FParameters>();
			Parameters->InDensityTexture = GraphBuilder.CreateSRV(FRDGTextureSRVDesc::CreateForMipLevel(Voxels.PageTexture, SourceMip));
			Parameters->OutDensityTexture = GraphBuilder.CreateUAV(FRDGTextureUAVDesc(Voxels.PageTexture, TargetMip));
			Parameters->PageResolution = Common.PageResolution;
			Parameters->PageCountResolution = Common.PageCountResolution;
			Parameters->SourceMip = SourceMip;
			Parameters->TargetMip = TargetMip;
			Parameters->AllocatedPageCountBuffer = Common.AllocatedPageCountBuffer;
			Parameters->IndirectDispatchArgs = MipIndirectArgs[SourceMip];
			Parameters->bPatchEmptyPage = bPatchEmptyPages ? 1u : 0u;
			if (bAggregate)
			{
				Parameters->PageToPageIndexBuffer = PageToPageIndexSRV;
				Parameters->OutPageIndexBuffer = PageIndexUAV;
				Parameters->OutDensityTexture2 = GraphBuilder.CreateUAV(FRDGTextureUAVDesc(Voxels.PageTexture, MipCount - 2));
				Parameters->OutDensityTexture1 = GraphBuilder.CreateUAV(FRDGTextureUAVDesc(Voxels.PageTexture, MipCount - 1));
			}

			FMwhHairVoxelMipCS::FPermutationDomain Permutation;
			Permutation.Set<FMwhHairVoxelMipCS::FAggregate>(bAggregate);
			TShaderMapRef<FMwhHairVoxelMipCS> Shader(View.ShaderMap, Permutation);
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("MwhHairVoxels::Mip(%u)", TargetMip), Shader, Parameters, Parameters->IndirectDispatchArgs, 0);
		}
	}

	// The opaque depth kept for the view in this graph, or the scene depth as it is now
	FRDGTextureRef GetOpaqueDepth(FRDGBuilder& GraphBuilder, const FViewInfo& View, FRDGTextureRef SceneDepthNow, FRenderState& State)
	{
		if (const FMwhHairVoxelsOpaqueDepths* Kept = GraphBuilder.Blackboard.Get<FMwhHairVoxelsOpaqueDepths>())
		{
			for (int32 Index = 0; Index < Kept->Num; ++Index)
			{
				if (Kept->Views[Index] == &View)
				{
					return Kept->Depths[Index];
				}
			}
		}
		if (!State.bWarnedDepth)
		{
			State.bWarnedDepth = true;
			UE_LOG(LogMwhHairVoxels, Warning, TEXT("no scene depth was kept after the base pass for a view: its opaque injection reads a depth that already holds dense hair"));
		}
		return SceneDepthNow;
	}

	void AddFillPasses(FRDGBuilder& GraphBuilder, const FViewInfo& View, FRDGTextureRef SceneDepthNow, const FHairStrandsViewData& HairData, FRenderState& State)
	{
		const FHairStrandsVoxelResources& Voxels = HairData.VirtualVoxelResources;
		const FHairStrandsVoxelCommonParameters& Common = Voxels.Parameters.Common;

		// The instances and macro groups the engine voxelizes (VoxelizeHairStrands)
		TArray<FVoxelInstance, TInlineAllocator<16>> Instances;
		TArray<uint32, TInlineAllocator<16>> MacroGroupIds;
		for (const FHairStrandsMacroGroupData& MacroGroup : HairData.MacroGroupDatas)
		{
			if (!MacroGroup.bSupportVoxelization)
			{
				continue;
			}
			MacroGroupIds.Add(MacroGroup.MacroGroupId);
			for (const FHairStrandsMacroGroupData::PrimitiveInfo& PrimitiveInfo : MacroGroup.PrimitivesInfos)
			{
				const FHairGroupPublicData* Data = PrimitiveInfo.PublicDataPtr;
				if (Data && Data->VFInput.Strands.PositionBufferExternal.Buffer && Data->DoesSupportVoxelization())
				{
					Instances.Add({ MacroGroup.MacroGroupId, Data });
				}
			}
		}
		if (MacroGroupIds.IsEmpty())
		{
			return;
		}

		const FIntVector TextureResolution = Common.PageTextureResolution;
		FRDGBufferRef VoxelBuffer = RegisterVoxelBuffer(GraphBuilder, State, uint32(TextureResolution.X) * uint32(TextureResolution.Y) * uint32(TextureResolution.Z));
		State.LastFillFrame = GFrameNumberRenderThread;
		// (the scatter and injection passes only add into the buffer: no barrier is needed between them)
		FRDGBufferUAVRef ScatterUAV = GraphBuilder.CreateUAV(VoxelBuffer, ERDGUnorderedAccessViewFlags::SkipBarrier);

		// 1. Strands into the buffer: the engine's raster, one thread per strand segment
		{
			FMwhHairVoxelScatterCS::FPermutationDomain CullingOff;
			FMwhHairVoxelScatterCS::FPermutationDomain CullingOn;
			CullingOff.Set<FMwhHairVoxelScatterCS::FCulling>(false);
			CullingOn.Set<FMwhHairVoxelScatterCS::FCulling>(true);
			TShaderMapRef<FMwhHairVoxelScatterCS> ShaderCullingOff(View.ShaderMap, CullingOff);
			TShaderMapRef<FMwhHairVoxelScatterCS> ShaderCullingOn(View.ShaderMap, CullingOn);

			const uint32 MaxRasterCount = FMath::Clamp(GEngineSettings.MaxRasterCount.load(std::memory_order_relaxed), 1, 256);
			const uint32 FrameIdMod8 = View.ViewState ? (View.ViewState->GetFrameIndex() % 8) : 0;
			for (const FVoxelInstance& Instance : Instances)
			{
				const bool bCulling = Instance.Data->GetCullingResultAvailable();

				FMwhHairVoxelScatterCS::FParameters* Parameters = GraphBuilder.AllocParameters<FMwhHairVoxelScatterCS::FParameters>();
				Parameters->VirtualVoxelParams = Common;
				Parameters->MacroGroupId = Instance.MacroGroupId;
				Parameters->MaxRasterCount = MaxRasterCount;
				Parameters->FrameIdMod8 = FrameIdMod8;
				Parameters->OutVoxelBuffer = ScatterUAV;
				Parameters->VertexCount = Instance.Data->GetActiveStrandsPointCount();
				Parameters->CoverageScale = Instance.Data->GetActiveStrandsCoverageScale();
				SetInstanceParameters(GraphBuilder, View, *Instance.Data, bCulling, Parameters->HairInstance);

				if (bCulling)
				{
					FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("MwhHairVoxels::Scatter(culling=on)"), ShaderCullingOn, Parameters,
						Parameters->HairInstance.HairStrandsVF.Culling.CullingIndirectBufferArgs, 0);
				}
				else
				{
					FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("MwhHairVoxels::Scatter(culling=off)"), ShaderCullingOff, Parameters,
						FIntVector(FMath::DivideAndRoundUp(Parameters->VertexCount, FMwhHairVoxelScatterCS::GetGroupSize()), 1, 1));
				}
			}
		}

		// 2. Opaque surfaces into the buffer: the engine's depth injection, per macro group
		FRDGTextureRef SceneDepth = GEngineSettings.bInjectOpaqueDepth.load(std::memory_order_relaxed) ? GetOpaqueDepth(GraphBuilder, View, SceneDepthNow, State) : nullptr;
		if (SceneDepth)
		{
			TShaderMapRef<FMwhHairVoxelInjectOpaqueCS> Shader(View.ShaderMap);
			for (const uint32 MacroGroupId : MacroGroupIds)
			{
				FMwhHairVoxelInjectOpaqueCS::FParameters* Parameters = GraphBuilder.AllocParameters<FMwhHairVoxelInjectOpaqueCS::FParameters>();
				Parameters->VirtualVoxelParams = Common;
				Parameters->SceneDepthTexture = SceneDepth;
				Parameters->MacroGroupId = MacroGroupId;
				Parameters->SceneDepthResolution = FVector2f(SceneDepth->Desc.Extent);
				Parameters->VoxelBiasCount = FMath::Max(0, GEngineSettings.InjectOpaqueBiasCount.load(std::memory_order_relaxed));
				Parameters->VoxelMarkCount = FMath::Max(0, GEngineSettings.InjectOpaqueMarkCount.load(std::memory_order_relaxed));
				Parameters->IndirectDispatchArgs = Voxels.IndirectArgsBuffer;
				Parameters->OutVoxelBuffer = ScatterUAV;
				Parameters->ViewUniformBuffer = View.ViewUniformBuffer;
				// (the engine writes the global arguments at index 0 and each macro group's at 1 + its id)
				FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("MwhHairVoxels::InjectOpaque"), Shader, Parameters,
					Voxels.IndirectArgsBuffer, sizeof(FRHIDispatchIndirectParameters) * (1u + MacroGroupId));
			}
		}

		// 3. The buffer into the page texture's first mip (and back to zero)
		{
			FMwhHairVoxelResolveCS::FParameters* Parameters = GraphBuilder.AllocParameters<FMwhHairVoxelResolveCS::FParameters>();
			Parameters->PageResolution = Common.PageResolution;
			Parameters->PageCount = Common.PageCount;
			Parameters->PageCountResolution = Common.PageCountResolution;
			Parameters->AllocatedPageCountBuffer = Common.AllocatedPageCountBuffer;
			Parameters->VoxelBuffer = GraphBuilder.CreateUAV(VoxelBuffer);
			Parameters->OutPageTexture = GraphBuilder.CreateUAV(FRDGTextureUAVDesc(Voxels.PageTexture));
			Parameters->IndirectDispatchArgs = Voxels.IndirectArgsBuffer;
			TShaderMapRef<FMwhHairVoxelResolveCS> Shader(View.ShaderMap);
			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("MwhHairVoxels::Resolve"), Shader, Parameters, Voxels.IndirectArgsBuffer, 0);
		}

		// 4. The mips, with the engine's shader, which also unlinks the pages left without hair
		AddMipPasses(GraphBuilder, View, Voxels, AddPageToPageIndexPass(GraphBuilder, View, Common));
	}

	void AddStatsPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FHairStrandsVoxelResources& Voxels, bool bPluginVoxels, FRenderState& State)
	{
		const FHairStrandsVoxelCommonParameters& Common = Voxels.Parameters.Common;

		FRDGBufferRef Stats = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), StatCount), TEXT("MwhHairVoxels.Stats"));
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Stats), 0u);

		FMwhHairVoxelStatsCS::FParameters* Parameters = GraphBuilder.AllocParameters<FMwhHairVoxelStatsCS::FParameters>();
		Parameters->PageResolution = Common.PageResolution;
		Parameters->PageCount = Common.PageCount;
		Parameters->PageIndexCount = Common.PageIndexCount;
		Parameters->MipCount = Voxels.PageTexture->Desc.NumMips;
		Parameters->PageCountResolution = Common.PageCountResolution;
		Parameters->AllocatedPageCountBuffer = Common.AllocatedPageCountBuffer;
		Parameters->PageIndexBuffer = Common.PageIndexBuffer;
		Parameters->PageToPageIndexBuffer = GraphBuilder.CreateSRV(AddPageToPageIndexPass(GraphBuilder, View, Common), PF_R32_UINT);
		Parameters->NodeDescBuffer = Common.NodeDescBuffer;
		Parameters->PageTexture = Voxels.PageTexture;
		Parameters->OutStats = GraphBuilder.CreateUAV(Stats);
		Parameters->IndirectDispatchArgs = Voxels.IndirectArgsBuffer;
		TShaderMapRef<FMwhHairVoxelStatsCS> Shader(View.ShaderMap);
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("MwhHairVoxels::Stats"), Shader, Parameters, Voxels.IndirectArgsBuffer, 0);

		FStatsReadback& Readback = State.Readbacks.AddDefaulted_GetRef();
		Readback.Readback = MakeUnique<FRHIGPUBufferReadback>(TEXT("MwhHairVoxels.StatsReadback"));
		Readback.FrameNumber = GFrameNumberRenderThread;
		Readback.bPluginVoxels = bPluginVoxels;
		AddEnqueueCopyPass(GraphBuilder, Readback.Readback.Get(), Stats, StatCount * sizeof(uint32));
	}

	float AsFloat(uint32 Bits)
	{
		float Value;
		FMemory::Memcpy(&Value, &Bits, sizeof(Value));
		return Value;
	}

	void LogReadyStats(FRenderState& State)
	{
		for (int32 Index = 0; Index < State.Readbacks.Num();)
		{
			FStatsReadback& Readback = State.Readbacks[Index];
			if (!Readback.Readback->IsReady())
			{
				++Index;
				continue;
			}
			if (const uint32* S = static_cast<const uint32*>(Readback.Readback->Lock(StatCount * sizeof(uint32))))
			{
				// (stat indices: HairVoxelResolve.usf)
				UE_LOG(LogMwhHairVoxels, Display,
					TEXT("MWHHAIRVOX STATS frame=%u source=%s pages=%u linked=%u hair_voxels=%u opaque_voxels=%u noshadow_voxels=%u density_sum=%u ")
					TEXT("hash=%08x.%08x.%08x.%08x.%08x.%08x node0=%08x.%08x page_indices=%u ok=%d min=(%.4f %.4f %.4f) max=(%.4f %.4f %.4f) layout=%08x"),
					Readback.FrameNumber, Readback.bPluginVoxels ? TEXT("plugin") : TEXT("engine"), S[0], S[1], S[2], S[3], S[4], S[5],
					S[6], S[7], S[8], S[9], S[10], S[11], S[12], S[13], S[14], S[15] == 0x4D574856 ? 1 : 0,
					AsFloat(S[16]), AsFloat(S[17]), AsFloat(S[18]), AsFloat(S[19]), AsFloat(S[20]), AsFloat(S[21]), S[22]);
				Readback.Readback->Unlock();
			}
			State.Readbacks.RemoveAtSwap(Index);
		}
	}
}

bool MwhHairVoxels::TakesSlot(EShaderPlatform Platform)
{
	const int32 Mode = CVarMode.GetValueOnAnyThread();
	// (the engine voxelizes only where the platform data says volume texture atomics are supported)
	if (Mode <= 0 || !IsHairStrandsSupported(EHairStrandsShaderType::Strands, Platform) || !RHISupportsVolumeTextureAtomics(Platform))
	{
		return false;
	}
	return Mode >= 2 || !FDataDrivenShaderPlatformInfo::GetSupportsTextureAtomics(Platform);
}

bool MwhHairVoxels::FillsVoxels(EShaderPlatform Platform)
{
	return TakesSlot(Platform) && CVarPasses.GetValueOnAnyThread() != 0;
}

void MwhHairVoxels::UpdateEngineSettings(bool bPatchEmptyPages)
{
	check(IsInGameThread());
	GEngineSettings.bInjectOpaqueDepth.store(EngineVoxelInt(TEXT("r.HairStrands.Voxelization.InjectOpaqueDepth"), 1) > 0, std::memory_order_relaxed);
	GEngineSettings.InjectOpaqueBiasCount.store(EngineVoxelInt(TEXT("r.HairStrands.Voxelization.InjectOpaque.BiasCount"), 3), std::memory_order_relaxed);
	GEngineSettings.InjectOpaqueMarkCount.store(EngineVoxelInt(TEXT("r.HairStrands.Voxelization.InjectOpaque.MarkCount"), 6), std::memory_order_relaxed);
	GEngineSettings.MaxRasterCount.store(EngineVoxelInt(TEXT("r.HairStrands.Voxelization.Virtual.ComputeRasterMaxVoxelCount"), 32), std::memory_order_relaxed);
	GEngineSettings.bPatchEmptyPages.store(bPatchEmptyPages, std::memory_order_relaxed);
}

void MwhHairVoxels::UpdateStrandWidth(EShaderPlatform Platform)
{
	check(IsInGameThread());
	float Scale = 1.f;
	const int32 Wanted = CVarStrandSamples.GetValueOnGameThread();
	const bool bWeb = IsWebGPUShaderPlatform(Platform);
	// (only the multisampled visibility method has a minimum radius that follows the sample count)
	if (Wanted != 0 && (Wanted < 0 || bWeb) && IsHairStrandsSupported(EHairStrandsShaderType::Strands, Platform) &&
		EngineVoxelInt(TEXT("r.HairStrands.Visibility.PPLL"), 0) <= 0 && EngineVoxelInt(TEXT("r.HairStrands.Visibility.ComputeRaster"), 0) <= 0)
	{
		// the samples the hair has here: the console variable as the engine rounds it, and its limit on the web
		// (HairStrandsVisibility.cpp, GetMaxSamplePerPixel)
		const int32 Asked = EngineVoxelInt(TEXT("r.HairStrands.Visibility.MSAA.SamplePerPixel"), 8);
		const int32 Has = bWeb ? (Asked <= 1 ? 1 : 4) : (Asked <= 1 ? 1 : (Asked == 2 ? 2 : (Asked <= 4 ? 4 : 8)));
		const int32 Reference = FMath::Abs(Wanted) <= 1 ? 1 : (FMath::Abs(Wanted) == 2 ? 2 : (FMath::Abs(Wanted) <= 4 ? 4 : 8));
		if (Has < Reference)
		{
			Scale = SubPixelSize(Reference) / SubPixelSize(Has);
		}
	}
	GStrandRadiusScale.store(Scale, std::memory_order_relaxed);
}

void MwhHairVoxels::MatchStrandWidth(FRDGBuilder& GraphBuilder, FSceneView& InView)
{
	const float Scale = GStrandRadiusScale.load(std::memory_order_relaxed);
	if (Scale >= 1.f || !InView.bIsViewInfo)
	{
		return;
	}
	FViewInfo& View = static_cast<FViewInfo&>(InView);
	if (!View.ViewUniformBuffer.IsValid() || !View.CachedViewUniformShaderParameters.IsValid())
	{
		return;
	}
	// The view's parameters as they are now, with the strands' minimum radii (ordinary, stable, velocity) as the engine
	// would have computed them for the reference sample count. The hair's visibility pass draws with the view's own
	// uniform buffer; its coverage pass computes its own radii (one sample a pixel at any sample count) and is not touched.
	// The copy is taken here, where the cached parameters are still those of the view's buffer: the hair's passes change
	// the cached ones in place later while the graph is built.
	FViewUniformShaderParameters* Parameters = GraphBuilder.AllocObject<FViewUniformShaderParameters>(*View.CachedViewUniformShaderParameters);
	Parameters->HairRenderInfo.X *= Scale;
	Parameters->HairRenderInfo.Y *= Scale;
	Parameters->HairRenderInfo.Z *= Scale;
	TUniformBufferRef<FViewUniformShaderParameters> Buffer = View.ViewUniformBuffer;
	GraphBuilder.AddPass(RDG_EVENT_NAME("MwhHairVoxels::StrandWidth"), ERDGPassFlags::NeverCull, [Buffer, Parameters](FRHICommandListImmediate& RHICmdList) mutable
		{
			Buffer.UpdateUniformBufferImmediate(RHICmdList, *Parameters);
		});
}

void MwhHairVoxels::KeepOpaqueDepth(FRDGBuilder& GraphBuilder, const FSceneView& View, FRDGTextureRef SceneDepth)
{
	if (!SceneDepth || SceneDepth->Desc.NumSamples > 1 || !FillsVoxels(View.GetShaderPlatform()) ||
		!GEngineSettings.bInjectOpaqueDepth.load(std::memory_order_relaxed))
	{
		return;
	}
	FMwhHairVoxelsOpaqueDepths& Kept = GraphBuilder.Blackboard.GetOrCreate<FMwhHairVoxelsOpaqueDepths>();
	if (Kept.Num >= FMwhHairVoxelsOpaqueDepths::MaxViews)
	{
		return;
	}

	// (the graph drops this pass when no injection reads the copy: a view without hair pays nothing)
	const FIntPoint Extent = SceneDepth->Desc.Extent;
	FRDGTextureRef Copy = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(Extent, PF_R32_FLOAT, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV),
		TEXT("MwhHairVoxels.OpaqueDepth"));
	FMwhHairVoxelCopyDepthCS::FParameters* Parameters = GraphBuilder.AllocParameters<FMwhHairVoxelCopyDepthCS::FParameters>();
	Parameters->SceneDepthTexture = SceneDepth;
	Parameters->OutDepth = GraphBuilder.CreateUAV(Copy);
	TShaderMapRef<FMwhHairVoxelCopyDepthCS> Shader(GetGlobalShaderMap(View.GetFeatureLevel()));
	FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("MwhHairVoxels::KeepOpaqueDepth"), Shader, Parameters,
		FComputeShaderUtils::GetGroupCount(Extent, FMwhHairVoxelCopyDepthCS::GroupSize));

	Kept.Views[Kept.Num] = &View;
	Kept.Depths[Kept.Num] = Copy;
	++Kept.Num;
}

void MwhHairVoxels::Render(const FScene& Scene, const FViewInfo& View, FRDGBuilder& GraphBuilder, FGlobalIlluminationPluginResources& Resources)
{
	check(IsInRenderingThread());
	FRenderState& State = GetRenderState();
	LogReadyStats(State);

	const EShaderPlatform Platform = View.GetShaderPlatform();
	const FHairStrandsViewData& HairData = View.HairStrandsViewData;
	const FHairStrandsVoxelResources& Voxels = HairData.VirtualVoxelResources;
	// (without voxelization, or without hair in the view, the engine binds dummy resources: no page, nothing to fill)
	const bool bHasVoxels = TakesSlot(Platform) && HairData.MacroGroupDatas.Num() > 0 && Voxels.IsValid() && Voxels.Parameters.Common.PageCount > 0 &&
		Voxels.PageIndexBuffer && Voxels.IndirectArgsBuffer;
	if (!bHasVoxels)
	{
		// The buffer goes when no view has had hair for a while
		if (State.VoxelBuffer.IsValid() && GFrameNumberRenderThread - State.LastFillFrame > 600)
		{
			State.VoxelBuffer = nullptr;
		}
		return;
	}

	RDG_EVENT_SCOPE(GraphBuilder, "MwhHairVoxels");
	const bool bFill = FillsVoxels(Platform);
	if (bFill)
	{
		AddFillPasses(GraphBuilder, View, Resources.SceneDepthZ, HairData, State);
	}

	const int32 StatsInterval = CVarStats.GetValueOnRenderThread();
	if (StatsInterval > 0 && GFrameNumberRenderThread - State.LastStatsFrame >= uint32(StatsInterval) && State.Readbacks.Num() < 4)
	{
		State.LastStatsFrame = GFrameNumberRenderThread;
		AddStatsPass(GraphBuilder, View, Voxels, bFill, State);
	}
}

void MwhHairVoxels::ReleaseRenderResources()
{
	check(IsInRenderingThread());
	FRenderState& State = GetRenderState();
	State.VoxelBuffer = nullptr;
	State.Readbacks.Empty();
}

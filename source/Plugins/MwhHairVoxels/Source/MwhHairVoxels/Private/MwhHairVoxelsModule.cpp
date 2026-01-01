#include "MwhHairVoxelsPasses.h"

#include "DeferredShadingRenderer.h"	// FGlobalIlluminationPluginDelegates (Renderer private)
#include "Engine/Engine.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "RenderGraphResources.h"
#include "RenderingThread.h"
#include "RHIGlobals.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "ShaderCore.h"

namespace
{
	// The engine's own switch for unlinking the voxel pages that hold no hair. Its mip pass applies it to the pages as
	// its raster left them; where the plugin fills the pages afterwards, that pass must leave them linked and the
	// plugin's mip pass applies the switch instead.
	const TCHAR* EnginePatchEmptyPages = TEXT("r.HairStrands.Voxelization.Virtual.InvalidateEmptyPageIndex");

	/**
	 * Gives the plugin its place in the frame. The only renderer hook between the engine's hair voxelization and the
	 * lights that read the voxels is the global illumination plugin delegate, which the renderer calls for a view whose
	 * dynamic global illumination method is Plugin. Views whose Lumen global illumination can run keep it (and get no
	 * voxels from the plugin: a warning says so).
	 */
	class FMwhHairVoxelsViewExtension : public FSceneViewExtensionBase
	{
	public:
		FMwhHairVoxelsViewExtension(const FAutoRegister& AutoRegister) : FSceneViewExtensionBase(AutoRegister) {}
		virtual ~FMwhHairVoxelsViewExtension() { RestoreEnginePatch(); }

		virtual void SetupViewFamily(FSceneViewFamily& InViewFamily) override
		{
			SyncEnginePatch(MwhHairVoxels::FillsVoxels(GMaxRHIShaderPlatform));
			MwhHairVoxels::UpdateStrandWidth(GMaxRHIShaderPlatform);
		}

		virtual void SetupView(FSceneViewFamily& InViewFamily, FSceneView& InView) override
		{
			if (!MwhHairVoxels::TakesSlot(InView.GetShaderPlatform()))
			{
				return;
			}
			TEnumAsByte<EDynamicGlobalIlluminationMethod::Type>& Method = InView.FinalPostProcessSettings.DynamicGlobalIlluminationMethod;
			if (Method == EDynamicGlobalIlluminationMethod::Lumen && IsLumenGlobalIlluminationAllowed())
			{
				if (!bWarnedLumen)
				{
					bWarnedLumen = true;
					UE_LOG(LogMwhHairVoxels, Warning, TEXT("a view uses Lumen global illumination: the plugin cannot fill its hair voxels (set r.Lumen.DiffuseIndirect.Allow 0, or another global illumination method)"));
				}
				return;
			}
			Method = EDynamicGlobalIlluminationMethod::Plugin;
		}

		virtual void BeginRenderViewFamily(FSceneViewFamily& InViewFamily) override {}

		virtual void PostRenderBasePassDeferred_RenderThread(FRDGBuilder& GraphBuilder, FSceneView& InView, const FRenderTargetBindingSlots& RenderTargets,
			TRDGUniformBufferRef<FSceneTextureUniformParameters> SceneTextures) override
		{
			MwhHairVoxels::MatchStrandWidth(GraphBuilder, InView);
			MwhHairVoxels::KeepOpaqueDepth(GraphBuilder, InView, RenderTargets.DepthStencil.GetTexture());
		}

	private:
		static bool IsLumenGlobalIlluminationAllowed()
		{
			static const IConsoleVariable* Allow = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Lumen.DiffuseIndirect.Allow"));
			return !Allow || Allow->GetInt() != 0;
		}

		void SyncEnginePatch(bool bPluginFills)
		{
			static IConsoleVariable* EnginePatch = IConsoleManager::Get().FindConsoleVariable(EnginePatchEmptyPages);
			if (!EnginePatch)
			{
				return;
			}
			if (bPluginFills)
			{
				if (!bHoldsEnginePatch)
				{
					EnginePatchWish = EnginePatch->GetInt();
					bHoldsEnginePatch = true;
				}
				if (EnginePatch->GetInt() != 0)
				{
					EnginePatch->Set(0, ECVF_SetByCode);
					if (EnginePatch->GetInt() != 0 && !bWarnedEnginePatch)
					{
						// (set from the console, which outranks code: the engine then unlinks every page before the plugin fills them)
						bWarnedEnginePatch = true;
						UE_LOG(LogMwhHairVoxels, Warning, TEXT("%s must stay 0 while the plugin fills the hair voxels: hair will be unshadowed"), EnginePatchEmptyPages);
					}
				}
				MwhHairVoxels::UpdateEngineSettings(EnginePatchWish != 0);
			}
			else
			{
				RestoreEnginePatch();
			}
		}

		void RestoreEnginePatch()
		{
			if (bHoldsEnginePatch)
			{
				bHoldsEnginePatch = false;
				if (IConsoleVariable* EnginePatch = IConsoleManager::Get().FindConsoleVariable(EnginePatchEmptyPages))
				{
					EnginePatch->Set(EnginePatchWish, ECVF_SetByCode);
				}
			}
		}

		bool bHoldsEnginePatch = false;
		int32 EnginePatchWish = 1;
		bool bWarnedEnginePatch = false;
		bool bWarnedLumen = false;
	};
}

class FMwhHairVoxelsModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("MwhHairVoxels"));
		check(Plugin.IsValid());
		AddShaderSourceDirectoryMapping(TEXT("/Plugin/MwhHairVoxels"), FPaths::Combine(Plugin->GetBaseDir(), TEXT("Shaders")));

		RenderHandle = FGlobalIlluminationPluginDelegates::RenderDiffuseIndirectLight().AddStatic(&MwhHairVoxels::Render);
		// (view extensions belong to the engine object, which does not exist yet when shader modules load)
		PostEngineInitHandle = FCoreDelegates::GetOnPostEngineInit().AddLambda([this]()
		{
			if (GEngine)
			{
				ViewExtension = FSceneViewExtensions::NewExtension<FMwhHairVoxelsViewExtension>();
			}
		});
	}

	virtual void ShutdownModule() override
	{
		FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
		FGlobalIlluminationPluginDelegates::RenderDiffuseIndirectLight().Remove(RenderHandle);
		ViewExtension.Reset();
		if (GIsRHIInitialized)
		{
			ENQUEUE_RENDER_COMMAND(MwhHairVoxelsRelease)([](FRHICommandListImmediate&) { MwhHairVoxels::ReleaseRenderResources(); });
			FlushRenderingCommands();
		}
	}

private:
	FDelegateHandle RenderHandle;
	FDelegateHandle PostEngineInitHandle;
	TSharedPtr<FMwhHairVoxelsViewExtension, ESPMode::ThreadSafe> ViewExtension;
};

IMPLEMENT_MODULE(FMwhHairVoxelsModule, MwhHairVoxels)

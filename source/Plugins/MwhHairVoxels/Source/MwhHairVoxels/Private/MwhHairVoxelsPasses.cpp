// PUBLIC STUB. The plugin's render passes (they rebuild the engine's hair voxel bookkeeping, so their source is not published) are not in this source set: the plugin
// takes no view's slot and fills no voxels, and the engine's own hair voxelization is what draws the hair's shadow.
#include "MwhHairVoxelsPasses.h"

DEFINE_LOG_CATEGORY(LogMwhHairVoxels);

namespace MwhHairVoxels
{
	bool TakesSlot(EShaderPlatform Platform) { return false; }
	bool FillsVoxels(EShaderPlatform Platform) { return false; }
	void UpdateEngineSettings(bool bPatchEmptyPages) {}
	void UpdateStrandWidth(EShaderPlatform Platform) {}
	void MatchStrandWidth(FRDGBuilder& GraphBuilder, FSceneView& View) {}
	void KeepOpaqueDepth(FRDGBuilder& GraphBuilder, const FSceneView& View, FRDGTextureRef SceneDepth) {}
	void Render(const FScene& Scene, const FViewInfo& View, FRDGBuilder& GraphBuilder, FGlobalIlluminationPluginResources& Resources) {}
	void ReleaseRenderResources() {}
}
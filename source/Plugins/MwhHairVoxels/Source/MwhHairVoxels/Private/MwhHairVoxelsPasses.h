#pragma once

#include "CoreMinimal.h"
#include "RHIShaderPlatform.h"

class FGlobalIlluminationPluginResources;
class FRDGBuilder;
class FRDGTexture;
class FScene;
class FSceneView;
class FViewInfo;
using FRDGTextureRef = FRDGTexture*;

DECLARE_LOG_CATEGORY_EXTERN(LogMwhHairVoxels, Log, All);

namespace MwhHairVoxels
{
	/** The plugin has a view's global illumination plugin slot on this platform (r.MwhHairVoxels). */
	bool TakesSlot(EShaderPlatform Platform);

	/** The plugin fills the voxel pages on this platform: it has the slot and its passes are on (r.MwhHairVoxels.Passes). */
	bool FillsVoxels(EShaderPlatform Platform);

	/** Game thread, every frame the plugin fills voxels: takes the settings of the engine's voxelization that the plugin's
	 *  passes repeat (the engine keeps them in console variables that are not safe to read on the render thread).
	 *  bPatchEmptyPages: whether the plugin's mip pass unlinks the pages that ended up empty, as the engine's own does when
	 *  r.HairStrands.Voxelization.Virtual.InvalidateEmptyPageIndex is on. */
	void UpdateEngineSettings(bool bPatchEmptyPages);

	/** Game thread, every frame: whether and by how much the strands' minimum radius is corrected on this platform
	 *  (r.MwhHairVoxels.StrandSamples: strands as wide as at 8 visibility samples where the platform has 4). */
	void UpdateStrandWidth(EShaderPlatform Platform);

	/** After the base pass, before any hair is drawn: gives the view's uniform buffer the strands' minimum radii of the
	 *  reference sample count (the engine computes them from the platform's count when the view is set up). */
	void MatchStrandWidth(FRDGBuilder& GraphBuilder, FSceneView& View);

	/** After the base pass, before any hair is drawn: keeps the view's scene depth for the opaque injection (the hair's
	 *  visibility pass writes hair into the scene depth before the plugin's handler runs). */
	void KeepOpaqueDepth(FRDGBuilder& GraphBuilder, const FSceneView& View, FRDGTextureRef SceneDepth);

	/** The global illumination plugin delegate's handler: fills the view's hair voxel pages. */
	void Render(const FScene& Scene, const FViewInfo& View, FRDGBuilder& GraphBuilder, FGlobalIlluminationPluginResources& Resources);

	/** Releases the render thread's resources (the scatter buffer, pending readbacks). */
	void ReleaseRenderResources();
}

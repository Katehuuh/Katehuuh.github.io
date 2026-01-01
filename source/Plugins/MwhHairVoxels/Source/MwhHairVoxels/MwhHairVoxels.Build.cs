using System.IO;
using UnrealBuildTool;

public class MwhHairVoxels : ModuleRules
{
	public MwhHairVoxels(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PrivateDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "Projects", "RenderCore", "Renderer", "RHI" });
		// HairStrandsDefinitions.h (the constants the engine shares with its hair shaders)
		PrivateIncludePathModuleNames.Add("Shaders");
		// The view's hair voxel resources (FViewInfo::HairStrandsViewData) and the global illumination plugin delegates
		// are Renderer private headers, as for the engine's own HairStrandsDeformer module
		PrivateIncludePaths.AddRange(new string[] {
			Path.Combine(EngineDirectory, "Source/Runtime/Renderer/Private"),
			Path.Combine(EngineDirectory, "Source/Runtime/Renderer/Internal"),
		});
	}
}

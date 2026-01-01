using UnrealBuildTool;

public class MwhSecondaryEditor : ModuleRules
{
	public MwhSecondaryEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "MwhSecondary" });
		PublicDependencyModuleNames.Add("ClothingSystemRuntimeInterface");
		PrivateDependencyModuleNames.AddRange(new string[] { "UnrealEd", "AssetRegistry", "Json", "Projects", "RenderCore", "RHI",
			// clothing assets for garments (FMwhSecClothAssetBuilder)
			"ClothingSystemRuntimeCommon", "SkeletalMeshEditor", "GeometryCore", "MeshDescription", "StaticMeshDescription" });
	}
}

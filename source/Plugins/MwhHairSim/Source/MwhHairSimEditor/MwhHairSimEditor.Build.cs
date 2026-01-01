using UnrealBuildTool;

public class MwhHairSimEditor : ModuleRules
{
	public MwhHairSimEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "MwhHairSim" });
		PrivateDependencyModuleNames.AddRange(new string[] { "UnrealEd", "AssetRegistry", "AssetTools", "HairStrandsCore", "RenderCore", "RHI" });
	}
}

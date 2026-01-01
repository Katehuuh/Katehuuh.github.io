using UnrealBuildTool;

public class MwhGroomBinding : ModuleRules
{
	public MwhGroomBinding(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine" });
		PrivateDependencyModuleNames.AddRange(new string[] { "HairStrandsCore", "Projects", "RenderCore", "RHI" });
	}
}

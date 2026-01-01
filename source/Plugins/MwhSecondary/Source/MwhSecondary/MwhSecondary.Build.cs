using UnrealBuildTool;

public class MwhSecondary : ModuleRules
{
	public MwhSecondary(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "ClothingSystemRuntimeInterface" });
		// (AnimationCore: the engine's two-bone IK, for the limb fix)
		PrivateDependencyModuleNames.AddRange(new string[] { "RenderCore", "RHI", "ClothingSystemRuntimeCommon", "AnimationCore", "PhysicsCore" });
	}
}

using UnrealBuildTool;

public class MwhRigLabEditor : ModuleRules
{
	public MwhRigLabEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"UnrealEd",
			"HTTP",
			"Json",
			"RigLogicModule",
			"RigLogicLib",
			"MetaHumanSDKEditor",
			"MetaHumanSDKRuntime",
			"MetaHumanCoreTechLib",
			"MetaHumanCoreTech",
			"MetaHumanCharacter",
			"MetaHumanCharacterEditor",
		});
	}
}

using UnrealBuildTool;

public class MwhBakeEditor : ModuleRules
{
	public MwhBakeEditor(ReadOnlyTargetRules Target) : base(Target)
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
			"Slate",
			"SlateCore",
			"HTTP",
			"Json",
			"ImageCore",
			"RigLogicModule",
			"RigLogicLib",
			"MetaHumanSDKEditor",
			"MetaHumanSDKRuntime",
			"MetaHumanCoreTechLib",
			"MetaHumanCoreTech",
			"MetaHumanCharacter",
			"MetaHumanCharacterEditor",
			"MetaHumanCharacterPalette",
			"InteractiveToolsFramework",
			"ScriptableToolsFramework",
		});
	}
}

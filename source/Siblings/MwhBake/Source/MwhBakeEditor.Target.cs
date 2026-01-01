using UnrealBuildTool;

public class MwhBakeEditorTarget : TargetRules
{
	public MwhBakeEditorTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Editor;
		DefaultBuildSettings = BuildSettingsVersion.Latest;
		IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
		ExtraModuleNames.Add("MwhBakeEditor");
	}
}

using UnrealBuildTool;

public class MetaWebHumanEditorTarget : TargetRules
{
	public MetaWebHumanEditorTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Editor;
		DefaultBuildSettings = BuildSettingsVersion.Latest;
		IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
		ExtraModuleNames.AddRange(new string[] { "MetaWebHuman", "MwhEditor" });
	}
}

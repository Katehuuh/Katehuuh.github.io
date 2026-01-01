using UnrealBuildTool;

public class MwhRigLabEditorTarget : TargetRules
{
	public MwhRigLabEditorTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Editor;
		DefaultBuildSettings = BuildSettingsVersion.Latest;
		IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
		ExtraModuleNames.Add("MwhRigLabEditor");
	}
}

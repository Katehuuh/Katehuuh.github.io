using System;
using UnrealBuildTool;

public class MetaWebHumanTarget : TargetRules
{
	public MetaWebHumanTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Game;
		DefaultBuildSettings = BuildSettingsVersion.Latest;
		IncludeOrderVersion = EngineIncludeOrderVersion.Latest;
		ExtraModuleNames.Add("MetaWebHuman");

		if (Target.Platform.ToString() == "Wasm")
		{
			// MwhCore (the Creator core tech) throws and catches internally. UBT takes its base clang flags from
			// `em++ --cflags`, which carry -fignore-exceptions (no catch handlers) unless em++ is told that exception catching is
			// on. Tools/build_web.ps1 sets EMCC_CFLAGS=-sDISABLE_EXCEPTION_CATCHING=0 for the whole build: the flags then carry
			// -femscripten-exceptions and the link takes the exception-catching libc++ (BuildThirdParty.py libcxx-eh).
			string EmccCFlags = Environment.GetEnvironmentVariable("EMCC_CFLAGS") ?? "";
			if (!EmccCFlags.Contains("DISABLE_EXCEPTION_CATCHING=0"))
			{
				throw new Exception("MetaWebHuman Wasm builds need EMCC_CFLAGS=-sDISABLE_EXCEPTION_CATCHING=0: use Tools/build_web.ps1");
			}
		}
	}
}

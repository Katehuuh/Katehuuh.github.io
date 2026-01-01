# The hair simulation's data (H1, Docs/H1_HAIR_INTEGRATION.md): one MwhHairSim asset per groom the Creator simulates, built
# from its binding by the plugin's own commandlet beside the binding (-run=MwhHairSimBuild -Beside: the groom's folder is its
# download unit and its chunk), then linked into the groom library (MwhWardrobeData -Mode=HairSim). Headless, -nullrhi, muted.
# Run after the bindings (Tools\wardrobe_data.ps1 -Mode Grooms) and again whenever they are built again.
# Usage: Tools\hair_sim_data.ps1 [-Engine <UE root>]
param([string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE))
$ErrorActionPreference = 'Stop'
foreach ($n in 'UE-LocalDataCachePath', 'UE-ZenDataPath') {
	$v = [Environment]::GetEnvironmentVariable($n, 'User')
	if (-not $v) { throw "user variable $n is not set" }
	[Environment]::SetEnvironmentVariable($n, $v, 'Process')
}
$project = (Resolve-Path (Join-Path $PSScriptRoot '..\MetaWebHuman.uproject')).Path
$saved = Join-Path (Split-Path $project) 'Saved'
New-Item -ItemType Directory -Force (Join-Path $saved 'Logs') | Out-Null
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$out = Join-Path $saved "Logs\hair_sim_build_$stamp.stdout.txt"
# every groom binding of the wardrobe (a groom that never simulates is skipped by the commandlet)
$argList = @("`"$project`"", '-run=MwhHairSimBuild', '-BindingsPath=/Game/MetaWebHuman/Creator/Optional/Grooms/GroomAssets', '-Beside', '-nullrhi',
	'-unattended', '-nosplash', '-nosound', '-NoMetaHumanAccountPortalLoginFallback', "-log=MetaWebHuman_hair_sim_build_$stamp.log", '-stdout', '-FullStdOutLogOutput')
& (Join-Path $PSScriptRoot 'wait_game.ps1') | Out-Null
& (Join-Path $PSScriptRoot 'wait_heavy.ps1') | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'another heavy Unreal job is still running' }
$p = Start-Process -FilePath (Join-Path $Engine 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe') -ArgumentList $argList -WindowStyle Hidden `
	-PassThru -RedirectStandardOutput $out -RedirectStandardError "$out.err"
$null = $p.Handle
$p.WaitForExit()
Get-Content $out | Select-String -Pattern 'MWHHAIR build|Error: |Fatal' | ForEach-Object { $_.Line.Substring(0, [Math]::Min(300, $_.Line.Length)) }
"hair sim build exit $($p.ExitCode) (stdout: $out)"
if ($p.ExitCode -ne 0) { exit $p.ExitCode }
& (Join-Path $PSScriptRoot 'wardrobe_data.ps1') -Mode HairSim -Engine $Engine
exit $LASTEXITCODE

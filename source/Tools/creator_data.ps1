# Runs MwhEditor's MwhCreatorData commandlet headless (UnrealEditor-Cmd, -nullrhi, muted) for one mode and prints its
# report. Modes (see Source/MwhEditor/MwhCreatorDataCommandlet.h): Inspect, CopyCreator, SkinMaterial, SkinModel, Presets,
# AnimatedMaps, AnimatedMaterial, Chunks, Verify, Reference. The order to build the P3 content from scratch: CopyCreator,
# SkinMaterial, SkinModel, Presets, AnimatedMaps (the wrinkle maps, AN-12), AnimatedMaterial (their synthesis in the skin
# material), Chunks (then Verify and Reference for the checks).
# Usage: Tools\creator_data.ps1 -Mode SkinModel [-Args "-Indices=0-19"] [-Engine <UE root>]
param(
	[Parameter(Mandatory = $true)][string]$Mode,
	[string]$Args = '',
	[string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE)
)
$ErrorActionPreference = 'Stop'
# Unreal's cache locations are user variables with '-' in their names, which some launchers drop: copy them into this
# process so the DDC and the Zen store stay where the machine keeps them
foreach ($n in 'UE-LocalDataCachePath', 'UE-ZenDataPath') {
	$v = [Environment]::GetEnvironmentVariable($n, 'User')
	if ($v) { [Environment]::SetEnvironmentVariable($n, $v, 'Process') }
}
$project = (Resolve-Path (Join-Path $PSScriptRoot '..\MetaWebHuman.uproject')).Path
$saved = Join-Path (Split-Path $project) 'Saved'
New-Item -ItemType Directory -Force (Join-Path $saved 'P3') | Out-Null
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$out = Join-Path $saved "Logs\creator_$($Mode.ToLower())_$stamp.stdout.txt"
$argList = @("`"$project`"", '-run=MwhCreatorData', "-Mode=$Mode", '-nullrhi', '-unattended', '-nosplash', '-nosound',
	'-NoMetaHumanAccountPortalLoginFallback', "-log=MetaWebHuman_creator_$($Mode.ToLower())_$stamp.log", '-stdout', '-FullStdOutLogOutput')
if ($Args -ne '') { $argList += $Args.Split(' ', [StringSplitOptions]::RemoveEmptyEntries) }
$p = Start-Process -FilePath (Join-Path $Engine 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe') -ArgumentList $argList -WindowStyle Hidden `
	-PassThru -RedirectStandardOutput $out -RedirectStandardError "$out.err"
$p.WaitForExit()
Get-Content $out | Select-String -Pattern 'MWH |Error: |error:|Fatal' | Select-Object -Last 40 | ForEach-Object { $_.Line.Substring(0, [Math]::Min(400, $_.Line.Length)) }
"creator_data $Mode exit $($p.ExitCode) (stdout: $out, report: $(Join-Path $saved "P3\creator_$($Mode.ToLower()).json"))"
exit $p.ExitCode

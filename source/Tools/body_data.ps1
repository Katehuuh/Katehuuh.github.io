# Runs MwhEditor's MwhBodyData commandlet headless (UnrealEditor-Cmd, -nullrhi, muted) for one mode and prints its report.
# Modes (see Source/MwhEditor/MwhBodyDataCommandlet.h): Copy (the body mesh, skeleton, material, textures, animations, maps,
# kit), Chunks (the body's on-demand containers). Needs P3's content first (MwhCreatorData -Mode=CopyCreator, SkinMaterial).
# Usage: Tools\body_data.ps1 -Mode Copy [-Args "-Animations=Idle=<path>;..."] [-Engine <UE root>]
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
New-Item -ItemType Directory -Force (Join-Path $saved 'P4') | Out-Null
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$out = Join-Path $saved "Logs\body_$($Mode.ToLower())_$stamp.stdout.txt"
$argList = @("`"$project`"", '-run=MwhBodyData', "-Mode=$Mode", '-nullrhi', '-unattended', '-nosplash', '-nosound',
	'-NoMetaHumanAccountPortalLoginFallback', "-log=MetaWebHuman_body_$($Mode.ToLower())_$stamp.log", '-stdout', '-FullStdOutLogOutput')
if ($Args -ne '') { $argList += $Args.Split(' ', [StringSplitOptions]::RemoveEmptyEntries) }
$p = Start-Process -FilePath (Join-Path $Engine 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe') -ArgumentList $argList -WindowStyle Hidden `
	-PassThru -RedirectStandardOutput $out -RedirectStandardError "$out.err"
$p.WaitForExit()
Get-Content $out | Select-String -Pattern 'MWH |Error: |error:|Fatal' | Select-Object -Last 40 | ForEach-Object { $_.Line.Substring(0, [Math]::Min(400, $_.Line.Length)) }
"body_data $Mode exit $($p.ExitCode) (stdout: $out, report: $(Join-Path $saved "P4\body_$($Mode.ToLower()).json"))"
exit $p.ExitCode

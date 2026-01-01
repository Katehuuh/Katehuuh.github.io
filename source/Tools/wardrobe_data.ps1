# Runs MwhEditor's MwhWardrobeData commandlet headless (UnrealEditor-Cmd, -nullrhi, muted) for one mode and prints its report.
# Modes (see Source/MwhEditor/MwhWardrobeDataCommandlet.h): Grooms (grooms, groom heads, bindings, groom library), Outfits (the
# Core Data outfit's sizes, RBF, skin weight relax selections and hidden-face maps, outfit library), Presets (what each preset
# wears), Chunks, Verify, ResizeGraph (the Creator's outfit resize graph and the outfit's cloth layout, as data).
# Needs P2's face mesh, P3's presets and P4's body first.
# Usage: Tools\wardrobe_data.ps1 -Mode Grooms [-Args "-Items=Hair_S_Coil,Eyebrows_M_SlightArch"] [-Engine <UE root>]
#        Tools\wardrobe_data.ps1 -Mode Grooms -AllGrooms [-Batch 12]   (every groom item of the Creator, a batch per process:
#        the library is added to, and one process holds one batch of grooms in memory)
param(
	[Parameter(Mandatory = $true)][string]$Mode,
	[string]$Args = '',
	[switch]$AllGrooms,
	[int]$Batch = 12,
	[string]$Engine = ''   # default: Tools\mwh_path.ps1 MWH_ENGINE (asked for below: PowerShell 5.1 leaves $PSScriptRoot empty in the defaults of a script started with -File)
)
$ErrorActionPreference = 'Stop'
if (-not $Engine) { $Engine = & (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE }
if ($AllGrooms) {
	$items = Get-ChildItem (Join-Path $Engine 'Engine\Plugins\MetaHuman\MetaHumanCharacter\Content\Optional\Grooms\Bindings') -Recurse -Filter 'WI_*.uasset' |
		ForEach-Object { $_.BaseName.Substring(3) } | Sort-Object
	$code = 0
	for ($i = 0; $i -lt $items.Count; $i += $Batch) {
		$slice = $items[$i..([Math]::Min($i + $Batch, $items.Count) - 1)] -join ','
		& (Join-Path $PSScriptRoot 'wait_heavy.ps1') | Out-Null
		& $PSCommandPath -Mode $Mode -Args "-Items=$slice $Args" -Engine $Engine
		if ($LASTEXITCODE -ne 0) { $code = $LASTEXITCODE }
		$report = Join-Path $PSScriptRoot "..\Saved\P5\wardrobe_$($Mode.ToLower()).json"
		if (Test-Path $report) { Copy-Item $report ($report -replace '\.json$', "_batch$([int]($i / $Batch)).json") -Force }
	}
	"wardrobe_data $Mode all: $($items.Count) items, exit $code"
	exit $code
}
# Unreal's cache locations are user variables with '-' in their names, which some launchers drop: copy them into this
# process so the DDC and the Zen store stay where the machine keeps them
foreach ($n in 'UE-LocalDataCachePath', 'UE-ZenDataPath') {
	$v = [Environment]::GetEnvironmentVariable($n, 'User')
	if (-not $v) { throw "user variable $n is not set" }
	[Environment]::SetEnvironmentVariable($n, $v, 'Process')
}
$project = (Resolve-Path (Join-Path $PSScriptRoot '..\MetaWebHuman.uproject')).Path
$saved = Join-Path (Split-Path $project) 'Saved'
if ($Mode -eq 'Outfits') {
	# an outfit is made afresh: its folder goes before the editor starts (replacing its meshes in a running editor is not safe)
	$item = if ($Args -match '-WardrobeItem=\S*/WI_(\S+)') { $Matches[1] } else { 'DefaultGarment' }
	$folder = Join-Path (Split-Path $project) "Content\MetaWebHuman\Wardrobe\Outfits\$item"
	if (Test-Path $folder) { Remove-Item -Recurse -Force $folder }
}
New-Item -ItemType Directory -Force (Join-Path $saved 'P5') | Out-Null
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$out = Join-Path $saved "Logs\wardrobe_$($Mode.ToLower())_$stamp.stdout.txt"
$argList = @("`"$project`"", '-run=MwhWardrobeData', "-Mode=$Mode", '-nullrhi', '-unattended', '-nosplash', '-nosound',
	'-NoMetaHumanAccountPortalLoginFallback', "-log=MetaWebHuman_wardrobe_$($Mode.ToLower())_$stamp.log", '-stdout', '-FullStdOutLogOutput')
if ($Args -ne '') { $argList += $Args.Split(' ', [StringSplitOptions]::RemoveEmptyEntries) }
# (a game being played, or another project's heavy Unreal job: wait for it)
& (Join-Path $PSScriptRoot 'wait_game.ps1') | Out-Null
& (Join-Path $PSScriptRoot 'wait_heavy.ps1') | Out-Null
$p = Start-Process -FilePath (Join-Path $Engine 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe') -ArgumentList $argList -WindowStyle Hidden `
	-PassThru -RedirectStandardOutput $out -RedirectStandardError "$out.err"
# (the handle taken now: without it, a redirected process's exit code reads empty)
$null = $p.Handle
$p.WaitForExit()
Get-Content $out | Select-String -Pattern 'MWH |Error: |error:|Fatal' | Select-Object -Last 60 | ForEach-Object { $_.Line.Substring(0, [Math]::Min(400, $_.Line.Length)) }
"wardrobe_data $Mode exit $($p.ExitCode) (stdout: $out, report: $(Join-Path $saved "P5\wardrobe_$($Mode.ToLower()).json"))"
exit $p.ExitCode

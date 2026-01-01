# The secondary motion's content (Docs/SM_INTEGRATION.md), headless (UnrealEditor-Cmd, -nullrhi, muted), in order:
#  1. the body mesh's flesh asset, by the MwhSecondary plugin's own commandlet from its region description
#     (Plugins/MwhSecondary/Config/MetaHumanBody.json): -run=MwhSecBuild -Mesh=<body mesh> -Out=<asset>, in the body's folder
#     (its download unit and chunk: it is fetched with the body);
#  2. MwhWardrobeData -Mode=Secondary: the body's skin material compiled for morph targets; each outfit size's clothing assets
#     for the engine's Chaos cloth (from the Creator's own simulation meshes) and its materials compiled for clothing;
#  3. the animation preview's clips again with the run (MwhAnimData -Mode=Copy, then -Mode=Chunks for their container).
# Run after the body (MwhBodyData), the outfits (Tools\wardrobe_data.ps1 -Mode Outfits) and the clips; again whenever the body
# mesh, the region description or an outfit size is made again. Steps: -Steps Flesh,Cloth,Clips (default all).
# Usage: Tools\secondary_data.ps1 [-Steps Flesh,Cloth,Clips] [-Engine <UE root>]
param(
	[string[]]$Steps = @('Flesh', 'Cloth', 'Clips'),
	[string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE)
)
$ErrorActionPreference = 'Stop'
foreach ($n in 'UE-LocalDataCachePath', 'UE-ZenDataPath') {
	$v = [Environment]::GetEnvironmentVariable($n, 'User')
	if (-not $v) { throw "user variable $n is not set" }
	[Environment]::SetEnvironmentVariable($n, $v, 'Process')
}
$Steps = @($Steps | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
$project = (Resolve-Path (Join-Path $PSScriptRoot '..\MetaWebHuman.uproject')).Path
$saved = Join-Path (Split-Path $project) 'Saved'
New-Item -ItemType Directory -Force (Join-Path $saved 'Logs') | Out-Null
$code = 0
if ($Steps -contains 'Flesh') {
	$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
	$out = Join-Path $saved "Logs\sec_flesh_build_$stamp.stdout.txt"
	$argList = @("`"$project`"", '-run=MwhSecBuild', '-Mesh=/Game/MetaWebHuman/Body/SKM_MwhBody', '-Out=/Game/MetaWebHuman/Body/FA_MwhBody', '-nullrhi',
		'-unattended', '-nosplash', '-nosound', '-NoMetaHumanAccountPortalLoginFallback', "-log=MetaWebHuman_sec_flesh_build_$stamp.log", '-stdout', '-FullStdOutLogOutput')
	$p = Start-Process -FilePath (Join-Path $Engine 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe') -ArgumentList $argList -WindowStyle Hidden `
		-PassThru -RedirectStandardOutput $out -RedirectStandardError "$out.err"
	$null = $p.Handle
	$p.WaitForExit()
	Get-Content $out | Select-String -Pattern 'MWHSEC build|Error: |Fatal' | ForEach-Object { $_.Line.Substring(0, [Math]::Min(300, $_.Line.Length)) }
	"flesh asset build exit $($p.ExitCode) (stdout: $out)"
	if ($p.ExitCode -ne 0) { exit $p.ExitCode }
}
if ($Steps -contains 'Cloth') {
	& (Join-Path $PSScriptRoot 'wardrobe_data.ps1') -Mode Secondary -Engine $Engine
	if ($LASTEXITCODE -ne 0) { $code = $LASTEXITCODE }
}
if ($Steps -contains 'Clips') {
	& (Join-Path $PSScriptRoot 'anim_data.ps1') -Mode Copy -Engine $Engine
	if ($LASTEXITCODE -ne 0) { $code = $LASTEXITCODE }
	& (Join-Path $PSScriptRoot 'anim_data.ps1') -Mode Chunks -Engine $Engine
	if ($LASTEXITCODE -ne 0) { $code = $LASTEXITCODE }
}
"secondary_data exit $code"
exit $code

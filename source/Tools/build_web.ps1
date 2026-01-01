# Build, cook and stage MetaWebHuman for the web (Wasm). Sets the environment the build needs:
#  - WASM_EMSDK_ROOT: emsdk 6.0.10 (MWH_EMSDK, Tools/mwh_path.ps1)
#  - EMCC_CFLAGS: exception catching on (MwhCore throws and catches); see Source/MetaWebHuman.Target.cs
# Usage: Tools\build_web.ps1 [-Config Development|Shipping] [-Out <folder>] [-SkipBuild] [-SkipCook] [-Incremental] [-UbtArgs "..."]
#  -UbtArgs      more UnrealBuildTool arguments, e.g. "-NoWasmLowerMemory64 -WasmMaximumMemoryMB=8192" (the S0 Memory64 spike)
#  -Incremental  cook only what changed since the last cook (the cooker's -CookIncremental; the default is a full cook)
#  -PackageOptions  the Wasm packager's switches, e.g. "-WasmNoBrotli": no .br siblings (the on-demand publish reads none, and Brotli quality 11
#                of every file of a full stage is most of the packaging time; the stock page and Play_MetaWebHuman.bat would find none)
param(
	[string]$Config = 'Development',
	[string]$Out = (Join-Path $PSScriptRoot '..\Saved\Out'),
	[switch]$SkipBuild,
	[switch]$SkipCook,
	[switch]$Incremental,
	[string]$UbtArgs = '',
	[string]$PackageOptions = ''
)
$ErrorActionPreference = 'Stop'
# Unreal's cache locations are user variables with '-' in their names, which some launchers (bash) drop: set them here
# so the DDC and the Zen store stay on E: (the machine's C: must stay clean)
foreach ($n in 'UE-LocalDataCachePath', 'UE-ZenDataPath') {
	$v = [Environment]::GetEnvironmentVariable($n, 'User')
	if (-not $v) { throw "user variable $n is not set" }
	[Environment]::SetEnvironmentVariable($n, $v, 'Process')
}
$env:WASM_EMSDK_ROOT = & (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_EMSDK
$env:EMCC_CFLAGS = '-sDISABLE_EXCEPTION_CATCHING=0'
$uat = Join-Path (& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE) 'Engine\Build\BatchFiles\RunUAT.bat'
$project = (Resolve-Path (Join-Path $PSScriptRoot '..\MetaWebHuman.uproject')).Path
$Out = [IO.Path]::GetFullPath($Out)
$steps = @()
if (-not $SkipBuild) { $steps += '-build' }
if (-not $SkipCook) { $steps += '-cook' } else { $steps += '-skipcook' }
if ($Incremental -and -not $SkipCook) { $steps += '-additionalcookeroptions=-CookIncremental' }
if ($UbtArgs) { $steps += "-ubtargs=`"$UbtArgs`"" }
if ($PackageOptions) { $steps += "-AdditionalPackageOptions=`"$PackageOptions`"" }
$log = Join-Path (Split-Path $project) "Saved\bcr_wasm_$Config.log"
New-Item -ItemType Directory -Force (Split-Path $log) | Out-Null
& $uat BuildCookRun "-project=$project" -platform=Wasm "-clientconfig=$Config" @steps -stage -pak -iostore -package -archive `
	"-archivedirectory=$Out" -nocompileeditor -unattended -utf8output *> $log
$code = $LASTEXITCODE
Get-Content $log | Select-String -Pattern ': error|error:|Result: |BUILD SUCCESSFUL|AutomationTool exiting' | Select-Object -First 40 |
	ForEach-Object { $_.Line.Substring(0, [Math]::Min(420, $_.Line.Length)) }
"build_web exit $code (log: $log)"
exit $code

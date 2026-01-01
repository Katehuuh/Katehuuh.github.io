# Compiles and links the game module for the web (Wasm) and nothing else: no cook, no stage. The quick check that the code and MwhCore build,
# and, with -Stage, the step that puts a rebuilt module into an existing stage (update_stage_binaries.py).
# Sets the environment the build needs (as Tools\build_web.ps1 does):
#  - WASM_EMSDK_ROOT: emsdk 6.0.10 (MWH_EMSDK, Tools/mwh_path.ps1)
#  - EMCC_CFLAGS: exception catching on (MwhCore throws and catches); see Source/MetaWebHuman.Target.cs
# Usage: Tools\build_web_module.ps1 [-Config Development|Shipping] [-Stage <folder with wasm-cache.json>]
param(
	[string]$Config = 'Development',
	[string]$Stage = '',
	[string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE)
)
$ErrorActionPreference = 'Stop'
foreach ($n in 'UE-LocalDataCachePath', 'UE-ZenDataPath') {
	$v = [Environment]::GetEnvironmentVariable($n, 'User')
	if (-not $v) { throw "user variable $n is not set" }
	[Environment]::SetEnvironmentVariable($n, $v, 'Process')
}
$env:WASM_EMSDK_ROOT = & (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_EMSDK
$env:EMCC_CFLAGS = '-sDISABLE_EXCEPTION_CATCHING=0'
$project = (Resolve-Path (Join-Path $PSScriptRoot '..\MetaWebHuman.uproject')).Path
$saved = Join-Path (Split-Path $project) 'Saved'
New-Item -ItemType Directory -Force $saved | Out-Null
$log = Join-Path $saved "build_web_module_$Config.log"
& (Join-Path $Engine 'Engine\Build\BatchFiles\Build.bat') MetaWebHuman Wasm $Config "-Project=$project" -WaitMutex -NoHotReloadFromIDE *> $log
$code = $LASTEXITCODE
Get-Content $log | Select-String -Pattern ': error|error:|Result: |Total execution time' | Select-Object -First 30 | ForEach-Object { $_.Line.Substring(0, [Math]::Min(300, $_.Line.Length)) }
if ($code -ne 0) { "web module build failed ($code), log: $log"; exit $code }
if ($Stage) {
	$py = Join-Path $Engine 'Engine\Binaries\ThirdParty\Python3\Win64\python.exe'
	& $py -I (Join-Path $Engine 'Engine\Platforms\Wasm\Build\Tools\web\update_stage_binaries.py') --project $project --stage (Resolve-Path $Stage).Path
	$code = $LASTEXITCODE
}
"build_web_module exit $code (log: $log)"
exit $code
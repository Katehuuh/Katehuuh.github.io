# Builds the MetaWebHuman editor target (Win64 Development). Copies Unreal's cache variables (names with '-', which
# some launchers drop) from the user registry into this process first, so the DDC and the Zen store stay where they are.
# Usage: Tools\build_editor.ps1 [-Engine <UE root>]
param([string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE))
$ErrorActionPreference = 'Stop'
foreach ($n in 'UE-LocalDataCachePath', 'UE-ZenDataPath') {
	$v = [Environment]::GetEnvironmentVariable($n, 'User')
	if ($v) { [Environment]::SetEnvironmentVariable($n, $v, 'Process') }
}
$project = (Resolve-Path (Join-Path $PSScriptRoot '..\MetaWebHuman.uproject')).Path
$log = Join-Path (Split-Path $project) 'Saved\build_editor.log'
New-Item -ItemType Directory -Force (Split-Path $log) | Out-Null
& (Join-Path $Engine 'Engine\Build\BatchFiles\Build.bat') MetaWebHumanEditor Win64 Development "-Project=$project" -WaitMutex -NoHotReloadFromIDE *> $log
$code = $LASTEXITCODE
Get-Content $log | Select-String -Pattern 'error|warning C|Result: |Total execution time' | Select-Object -First 60 |
	ForEach-Object { $_.Line.Substring(0, [Math]::Min(400, $_.Line.Length)) }
"build_editor exit $code (log: $log)"
exit $code

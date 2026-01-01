# Builds mwh_oodle.dll for Tools/start_pack.py and Tools/shader_archive.py: the engine ships Oodle's data codec as a static library only, the
# publish tools read the cook's shaders with it. Needs the Visual Studio the engine builds with. The DLL is Epic's code: it is never committed or published.
# Usage: Tools\oodle_shim\build.ps1 [-Out <folder>]      prints the DLL's path (default: Saved\oodle_shim\mwh_oodle.dll)
param(
	[string]$Out = (Join-Path $PSScriptRoot '..\..\Saved\oodle_shim'),
	[string]$Engine = $(& (Join-Path $PSScriptRoot '..\mwh_path.ps1') MWH_ENGINE)
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$dll = Join-Path $Out 'mwh_oodle.dll'
if (Test-Path $dll) { $dll; exit 0 }
$sdk = Get-ChildItem (Join-Path $Engine 'Engine\Source\Runtime\OodleDataCompression\Sdks') -Directory | Sort-Object { [version]$_.Name } | Select-Object -Last 1
$lib = Join-Path $sdk.FullName 'lib\Win64\oo2core_win64.lib'
if (-not (Test-Path $lib)) { throw "no Oodle library in $($sdk.FullName)" }
$where = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $where -latest -products * -property installationPath
$cmd = "`"$(Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat')`" >nul 2>&1 && cd /d `"$Out`" && cl /nologo /O2 /LD /MD /I`"$($sdk.FullName)\include`" `"$(Join-Path $PSScriptRoot 'mwh_oodle.c')`" /Fe:mwh_oodle.dll /link `"$lib`""
cmd /c $cmd | Out-Null
if (-not (Test-Path $dll)) { throw 'the Oodle DLL did not build' }
$dll

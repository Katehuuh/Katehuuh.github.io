# Builds only the MwhRigLabEditor module of this project (never touches other projects).
# Runs UBT directly (not Build.bat, whose global lock would wait for any other build of this engine) with -NoMutex,
# few parallel actions and below-normal priority so a concurrent build elsewhere is not starved. Needs MWH_ENGINE (the engine root).
param([int]$Parallel = 4)
$ErrorActionPreference = "Stop"
if (-not $env:MWH_ENGINE) { throw "set MWH_ENGINE to the engine root (the folder that holds Engine\)" }
$Engine = Join-Path $env:MWH_ENGINE "Engine"
$Root = Split-Path $PSScriptRoot
$DotnetDir = "$Engine\Binaries\ThirdParty\DotNet\10.0\win-x64"
$env:PATH = "$DotnetDir;$env:PATH"
$env:DOTNET_ROOT = $DotnetDir
$env:DOTNET_MULTILEVEL_LOOKUP = "0"
$env:DOTNET_ROLL_FORWARD = "LatestMajor"
$env:UE_DOTNET_VERSION = "10.0"
$TmpDir = Join-Path $Root "Saved\tmp"
New-Item -ItemType Directory -Force $TmpDir | Out-Null
$env:TMP = $TmpDir; $env:TEMP = $TmpDir
# Unreal's cache folders are user variables with '-' in their names, which some launchers drop: copy them into this process.
foreach ($n in 'UE-LocalDataCachePath', 'UE-ZenDataPath') {
    $v = [Environment]::GetEnvironmentVariable($n, 'User')
    if ($v) { [Environment]::SetEnvironmentVariable($n, $v, 'Process') }
}
New-Item -ItemType Directory -Force (Join-Path $Root "Saved\Logs") | Out-Null
$Log = Join-Path $Root "Saved\Logs\UBT_MwhRigLabEditor.txt"
$Project = Join-Path $Root "MwhRigLab.uproject"
Push-Location "$Engine\Source"
try {
    $p = Start-Process -FilePath "$DotnetDir\dotnet.exe" -NoNewWindow -PassThru -Wait:$false -ArgumentList @(
        "`"$Engine\Binaries\DotNET\UnrealBuildTool\UnrealBuildTool.dll`"",
        "MwhRigLabEditor", "Win64", "Development",
        "-Project=`"$Project`"",
        "-NoMutex", "-MaxParallelActions=$Parallel", "-NoHotReloadFromIDE",
        "-log=`"$Log`""
    )
    try { $p.PriorityClass = "BelowNormal" } catch {}
    $p.WaitForExit()
    "UBT exit code: $($p.ExitCode)"
} finally { Pop-Location }
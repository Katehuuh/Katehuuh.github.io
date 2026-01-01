# Launches one rig-lab Python script inside UnrealEditor-Cmd (commandlet, no windows, muted) on the MwhRigLab project.
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File Scripts\run_riglab.ps1 -Script riglab_tests.py -Name t1 -ScriptArgs "--test identity" -Wait
# The script args are passed through the MWH_ARGS environment variable (avoids commandlet quoting issues).
# Needs MWH_ENGINE (the engine root, the folder that holds Engine\). MWH_CLOUD is where the bakes write (default <project>\Saved\Cloud).
param(
    [Parameter(Mandatory = $true)][string]$Script,
    [string]$Name = "",
    [string]$ScriptArgs = "",
    [string]$ExtraArgs = "",   # extra editor arguments, e.g. "-DDC=(ZenLocal(ReadOnly=true))"
    [switch]$Wait
)
$ErrorActionPreference = "Stop"
if (-not $env:MWH_ENGINE) { throw "set MWH_ENGINE to the engine root (the folder that holds Engine\)" }
$Root = Split-Path $PSScriptRoot
$Engine  = Join-Path $env:MWH_ENGINE "Engine\Binaries\Win64\UnrealEditor-Cmd.exe"
$Project = Join-Path $Root "MwhRigLab.uproject"
$ScriptDir = Join-Path $Root "Scripts"
if (-not $env:MWH_CLOUD) { $env:MWH_CLOUD = Join-Path $Root "Saved\Cloud" }
$LogDir  = Join-Path $env:MWH_CLOUD "riglab\logs"
New-Item -ItemType Directory -Force $LogDir | Out-Null
if ($Name -eq "") { $Name = [IO.Path]::GetFileNameWithoutExtension($Script) }
$Stamp = Get-Date -Format "yyyyMMdd_HHmmss"
$ScriptPath = if ([IO.Path]::IsPathRooted($Script)) { $Script } else { Join-Path $ScriptDir $Script }

# Unreal's cache folders are user variables with '-' in their names, which some launchers drop: copy them into this process.
foreach ($n in 'UE-LocalDataCachePath', 'UE-ZenDataPath') {
    $v = [Environment]::GetEnvironmentVariable($n, 'User')
    if ($v) { [Environment]::SetEnvironmentVariable($n, $v, 'Process') }
}
# The editor would otherwise run Build.bat -Mode=ValidatePlatforms at startup, which waits on the Build.bat lock
# held by any other UBT build of this engine. SDK validation is irrelevant for the bake.
$env:UE_SKIP_UBT_SDK_SETUP = "1"
$TmpDir = Join-Path $Root "Saved\tmp"
New-Item -ItemType Directory -Force $TmpDir | Out-Null
$env:TMP = $TmpDir
$env:TEMP = $TmpDir
$env:MWH_ARGS = $ScriptArgs
$env:MWH_PROJECT_DIR = $Root
$env:MWH_RUN_NAME = $Name
$env:PYTHONDONTWRITEBYTECODE = "1"

$UeLog = "RigLab_${Name}_$Stamp.log"   # lands in <project>\Saved\Logs
$ArgList = @(
    "`"$Project`"",
    "-run=pythonscript",
    "-script=`"$ScriptPath`"",
    "-unattended", "-nosplash", "-nosound", "-nullrhi", "-NoSound",
    "-NoMetaHumanAccountPortalLoginFallback",
    "-log=$UeLog",
    "-stdout", "-FullStdOutLogOutput"
)
if (${env:UE-ZenDataPath}) { $ArgList += "-ZenDataPath=$(${env:UE-ZenDataPath})" }
if (${env:UE-LocalDataCachePath}) { $ArgList += "-LocalDataCachePath=$(${env:UE-LocalDataCachePath})" }
if ($ExtraArgs -ne "") { $ArgList += $ExtraArgs.Split(" ", [StringSplitOptions]::RemoveEmptyEntries) }
$Out = Join-Path $LogDir "${Name}_$Stamp.stdout.txt"
$Err = Join-Path $LogDir "${Name}_$Stamp.stderr.txt"
$p = Start-Process -FilePath $Engine -ArgumentList $ArgList -WindowStyle Hidden -PassThru `
        -RedirectStandardOutput $Out -RedirectStandardError $Err
"PID=$($p.Id) STDOUT=$Out UELOG=$(Join-Path $Root "Saved\Logs\$UeLog")"
if ($Wait) { $p.WaitForExit(); "EXIT=$($p.ExitCode)" }
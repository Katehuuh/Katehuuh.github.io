# Runs one editor Python script headless in UnrealEditor-Cmd (a commandlet: no window, muted) and waits for it.
# Usage: Tools\run_editor_cmd.ps1 -Script <file.py> [-Project <uproject>] [-ScriptArgs "<text>"] [-Render] [-Name <log tag>]
#   -Render : give the commandlet a GPU device (-AllowCommandletRendering); default is -nullrhi
#   -ScriptArgs reaches the script as the environment variable MWH_ARGS
# Logs: <project>\Saved\Logs\<project>_<name>_<stamp>.log
param(
	[Parameter(Mandatory = $true)][string]$Script,
	[string]$Project = (Join-Path $PSScriptRoot '..\MetaWebHuman.uproject'),
	[string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE),
	[string]$ScriptArgs = '',
	[string]$Name = '',
	[switch]$Render,
	[string]$ExtraArgs = ''
)
$ErrorActionPreference = 'Stop'
$Project = (Resolve-Path $Project).Path
$ScriptPath = (Resolve-Path $Script).Path
# Unreal's cache locations are user variables with '-' in their names, which some launchers drop: copy them into this
# process so the DDC and the Zen store stay where the machine keeps them
foreach ($n in 'UE-LocalDataCachePath', 'UE-ZenDataPath') {
	$v = [Environment]::GetEnvironmentVariable($n, 'User')
	if ($v) { [Environment]::SetEnvironmentVariable($n, $v, 'Process') }
}
$env:MWH_ARGS = $ScriptArgs
$env:PYTHONDONTWRITEBYTECODE = '1'
if ($Name -eq '') { $Name = [IO.Path]::GetFileNameWithoutExtension($ScriptPath) }
$ProjName = [IO.Path]::GetFileNameWithoutExtension($Project)
$Stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$UeLog = "${ProjName}_${Name}_$Stamp.log"
$LogDir = Join-Path (Split-Path $Project) 'Saved\Logs'
$ArgList = @("`"$Project`"", '-run=pythonscript', "-script=`"$ScriptPath`"", '-unattended', '-nosplash', '-nosound',
	'-NoMetaHumanAccountPortalLoginFallback', "-log=$UeLog", '-stdout', '-FullStdOutLogOutput')
if ($Render) { $ArgList += '-AllowCommandletRendering' } else { $ArgList += '-nullrhi' }
if ($ExtraArgs -ne '') { $ArgList += $ExtraArgs.Split(' ', [StringSplitOptions]::RemoveEmptyEntries) }
New-Item -ItemType Directory -Force $LogDir | Out-Null
$Out = Join-Path $LogDir "${Name}_$Stamp.stdout.txt"
$Err = Join-Path $LogDir "${Name}_$Stamp.stderr.txt"
$Exe = Join-Path $Engine 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe'
$p = Start-Process -FilePath $Exe -ArgumentList $ArgList -WindowStyle Hidden -PassThru -RedirectStandardOutput $Out -RedirectStandardError $Err
"PID=$($p.Id) LOG=$(Join-Path $LogDir $UeLog)"
$p.WaitForExit()
"EXIT=$($p.ExitCode)"
Get-Content $Out | Select-String -Pattern 'MWH |Error: |LogPython: Error|Traceback' | Select-Object -Last 60 | ForEach-Object { $_.Line.Substring(0, [Math]::Min(400, $_.Line.Length)) }
exit $p.ExitCode

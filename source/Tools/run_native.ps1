# Runs MetaWebHuman natively (UnrealEditor.exe -game, D3D12), 1920x1080 (-ResX/-ResY), window off-screen, muted, with a script of
# mwh.* console commands (comma separated, run one after another once the face is ready; end with mwh.quit).
# Shots land in Saved\MwhP2\shots, dumps in Saved\MwhP2. Usage:
#   Tools\run_native.ps1 -Cmds "mwh.handles,mwh.shot a,mwh.quit" [-Tag <name>] [-TimeoutS 600] [-NullRhi] [-ExtraArgs "..."]
param(
	[Parameter(Mandatory = $true)][string]$Cmds,
	[string]$Tag = 'native',
	[int]$TimeoutS = 600,
	[switch]$NullRhi,
	[string]$ExtraArgs = '',
	# the window's size
	[int]$ResX = 1920,
	[int]$ResY = 1080,
	[string]$Engine = ''   # default: Tools\mwh_path.ps1 MWH_ENGINE (asked for below: PowerShell 5.1 leaves $PSScriptRoot empty in the defaults of a script started with -File)
)
$ErrorActionPreference = 'Stop'
if (-not $Engine) { $Engine = & (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE }
foreach ($n in 'UE-LocalDataCachePath', 'UE-ZenDataPath') {
	$v = [Environment]::GetEnvironmentVariable($n, 'User')
	if ($v) { [Environment]::SetEnvironmentVariable($n, $v, 'Process') }
}
$project = (Resolve-Path (Join-Path $PSScriptRoot '..\MetaWebHuman.uproject')).Path
$saved = Join-Path (Split-Path $project) 'Saved'
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$ueLog = "MetaWebHuman_${Tag}_$stamp.log"
$argList = @("`"$project`"", '-game', '-windowed', "-ResX=$ResX", "-ResY=$ResY", '-WinX=-32000', '-WinY=-32000', '-nosound', '-NoSound',
	'-unattended', '-nosplash', '-NoVerifyGC', "-log=$ueLog", '-dpcvars=t.MaxFPS=0,r.VSync=0', "-ExecCmds=`"$Cmds`"")
if ($NullRhi) { $argList += '-nullrhi' }
if ($ExtraArgs -ne '') { $argList += $ExtraArgs.Split(' ', [StringSplitOptions]::RemoveEmptyEntries) }
$p = Start-Process -FilePath (Join-Path $Engine 'Engine\Binaries\Win64\UnrealEditor.exe') -ArgumentList $argList -WindowStyle Hidden -PassThru
if (-not $p.WaitForExit($TimeoutS * 1000)) { Stop-Process -Id $p.Id -Force; "TIMEOUT after $TimeoutS s (killed $($p.Id))" }
$log = Join-Path $saved "Logs\$ueLog"
Get-Content $log | Select-String -Pattern 'UE_RUN|MWH |Error: |Fatal|Ensure' | Select-Object -Last 120 | ForEach-Object { $_.Line.Substring(0, [Math]::Min(500, $_.Line.Length)) }
"run_native done (log: $log)"

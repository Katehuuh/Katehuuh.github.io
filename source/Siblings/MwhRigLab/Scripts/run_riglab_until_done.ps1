# Runs a rig-lab script in the MwhRigLab commandlet (via run_riglab.ps1) and relaunches it after a crash (the scripts resume from what is on disk).
# Stops for good on a clean "end", on STOP_LOGIN_REQUIRED / STOP_FATAL / STOP_TOO_MANY_FAILURES, or after -MaxRestarts.
# Example (background, hidden, muted):
#   Start-Process powershell -WindowStyle Hidden -ArgumentList '-NoProfile -ExecutionPolicy Bypass -File Scripts\run_riglab_until_done.ps1 -Script <MwhBake>\Scripts\bake_rig_harvest.py -Name rig_harvest -ScriptArgs "--phases P,R,H,V1,V2,V3 --random 600"'
# Needs MWH_ENGINE (see run_riglab.ps1); MWH_CLOUD is where the progress logs are (default <project>\Saved\Cloud).
param(
    [Parameter(Mandatory = $true)][string]$Script,
    [Parameter(Mandatory = $true)][string]$Name,
    [string]$ScriptArgs = "",
    [string]$ExtraArgs = "",
    [int]$MaxRestarts = 5
)
$Root = Split-Path $PSScriptRoot
if (-not $env:MWH_CLOUD) { $env:MWH_CLOUD = Join-Path $Root "Saved\Cloud" }
$Progress = Join-Path $env:MWH_CLOUD "riglab\logs\$Name.progress.jsonl"
$Runner = Join-Path $PSScriptRoot "run_riglab.ps1"
for ($i = 0; $i -le $MaxRestarts; $i++) {
    $a = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $Runner, "-Script", $Script, "-Name", $Name, "-Wait")
    if ($ScriptArgs -ne "") { $a += @("-ScriptArgs", "`"$ScriptArgs`"") }
    if ($ExtraArgs -ne "") { $a += @("-ExtraArgs", "`"$ExtraArgs`"") }
    & powershell @a | Out-Null
    $last = if (Test-Path $Progress) { Get-Content $Progress -Tail 1 } else { "" }
    if ($last -match '"event": "end"' -or $last -match '"event": "STOP_') { break }
    Add-Content $Progress ('{"t": "' + (Get-Date -Format s) + '", "event": "watchdog_restart", "attempt": ' + ($i + 1) + '}')
    Start-Sleep -Seconds 120
}
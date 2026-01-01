# One heavy job at a time across all agents: Unreal editor/game/cook/link/UBT AND browser performance runs.
# Usage:
#   powershell -File heavy_lock.ps1 acquire -Owner "<agent/label>"   # blocks until the lock is ours
#   powershell -File heavy_lock.ps1 release -Owner "<agent/label>"
# The lock is a directory (created atomically). owner.txt holds the holder's name, a PID and the start time; a lock whose PID
# is no longer alive, or that is older than MaxHours, is treated as stale and taken over.
param(
    [Parameter(Mandatory)][ValidateSet('acquire', 'release', 'status')][string]$Action,
    [string]$Owner = 'unknown',
    [int]$HolderPid = $PID,
    [double]$MaxHours = 3
)
$lock = & (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_LOCK_DIR -Optional
if (-not $lock) { $lock = Join-Path (Split-Path $PSScriptRoot) 'Saved\locks\heavy' }   # MWH_LOCK_DIR: the folder every agent of the machine shares
New-Item -ItemType Directory -Force (Split-Path $lock) | Out-Null

function Read-Holder {
    $f = Join-Path $lock 'owner.txt'
    if (Test-Path $f) { return (Get-Content $f -Raw | ConvertFrom-Json) }
    return $null
}

switch ($Action) {
    'status' { if (Test-Path $lock) { Read-Holder | ConvertTo-Json -Compress } else { 'free' } }
    'release' {
        $h = Read-Holder
        # (two runs that carry the same owner name must not free each other's hold: a release that names the holder's PID, -HolderPid,
        # frees only that PID's hold; every caller that acquired with -HolderPid passes the same one here)
        if ($h -and $h.owner -eq $Owner -and $PSBoundParameters.ContainsKey('HolderPid') -and [int]$h.pid -ne $HolderPid) { "not released: held by $($h.owner) (pid $($h.pid), not $HolderPid)" }
        elseif ($h -and $h.owner -eq $Owner) { Remove-Item -LiteralPath $lock -Recurse -Force; "released by $Owner" }
        elseif (-not (Test-Path $lock)) { 'already free' }
        else { "not released: held by $($h.owner)" }
    }
    'acquire' {
        while ($true) {
            try {
                New-Item -ItemType Directory -Path $lock -ErrorAction Stop | Out-Null
                @{ owner = $Owner; pid = $HolderPid; since = (Get-Date).ToString('o') } | ConvertTo-Json -Compress |
                    Set-Content -Encoding utf8 (Join-Path $lock 'owner.txt')
                "acquired by $Owner"; break
            } catch {
                $h = Read-Holder
                $stale = $false
                if ($h) {
                    $alive = Get-Process -Id ([int]$h.pid) -ErrorAction SilentlyContinue
                    $age = ((Get-Date) - [datetime]$h.since).TotalHours
                    if (-not $alive -or $age -gt $MaxHours) { $stale = $true }
                } elseif ((Get-Item $lock).CreationTime -lt (Get-Date).AddMinutes(-2)) { $stale = $true }
                if ($stale) { Remove-Item -LiteralPath $lock -Recurse -Force -ErrorAction SilentlyContinue; continue }
                Start-Sleep -Seconds 20
            }
        }
    }
}

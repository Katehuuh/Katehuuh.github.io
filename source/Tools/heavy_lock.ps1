# One heavy job at a time across all processes: Unreal editor/game/cook/link/UBT AND browser performance runs.
# Usage:
#   powershell -File heavy_lock.ps1 acquire -Owner "<label>"     # blocks until the lock is ours
#   powershell -File heavy_lock.ps1 release -Owner "<label>"
# The lock is a directory (created atomically). owner.txt holds the holder's name, a PID and the start time; a lock whose PID
# is no longer alive, or that is older than MaxHours, is treated as stale and taken over.
param(
    [Parameter(Mandatory)][ValidateSet('acquire', 'release', 'status')][string]$Action,
    [string]$Owner = 'unknown',
    [int]$HolderPid = $PID,
    [double]$MaxHours = 3
)
$lock = & (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_LOCK_DIR -Optional
if (-not $lock) { $lock = Join-Path (Split-Path $PSScriptRoot) 'Saved\locks\heavy' }   # MWH_LOCK_DIR: a folder that every job on the machine shares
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
        elseif ($h -and $h.owner -eq $Owner) {
            # (moved aside first, which happens whole or not at all: a folder half removed while somebody read owner.txt held the machine for hours. And a hold that the next one takes at once is not touched)
            $gone = '{0}_gone_{1}' -f $lock, [Guid]::NewGuid().ToString('N'); $done = $false
            for ($try = 0; -not $done -and $try -lt 60; ++$try) { try { [IO.Directory]::Move($lock, $gone); $done = $true } catch { Start-Sleep -Milliseconds 250 } }
            if ($done) { Remove-Item -LiteralPath $gone -Recurse -Force -ErrorAction SilentlyContinue; "released by $Owner" } else { "NOT RELEASED: $lock is in use" }
        }
        elseif (-not (Test-Path $lock)) { 'already free' }
        else { "not released: held by $($h.owner)" }
    }
    'acquire' {
        # (first come, first served: each waiter leaves a ticket, <time>_<pid>, and tries only while its own is the oldest of the ones whose process lives.
        # Without it a run that takes the lock again at once, one job after another, starved everyone who looked only every 20 s)
        $queue = "${lock}_queue"
        New-Item -ItemType Directory -Force $queue | Out-Null
        $ticket = Join-Path $queue ('{0:D20}_{1}' -f [DateTime]::UtcNow.Ticks, $HolderPid)
        Set-Content -LiteralPath $ticket -Value $Owner -Encoding utf8
        while ($true) {
            $first = Get-ChildItem -LiteralPath $queue -File -ErrorAction SilentlyContinue | Sort-Object Name | Where-Object {
                if (Get-Process -Id ([int]($_.Name -split '_')[1]) -ErrorAction SilentlyContinue) { $true } else { Remove-Item -LiteralPath $_.FullName -Force -ErrorAction SilentlyContinue; $false }
            } | Select-Object -First 1
            if ($first -and $first.FullName -ne $ticket) { Start-Sleep -Seconds 3; continue }
            try {
                New-Item -ItemType Directory -Path $lock -ErrorAction Stop | Out-Null
                @{ owner = $Owner; pid = $HolderPid; since = (Get-Date).ToString('o') } | ConvertTo-Json -Compress |
                    Set-Content -Encoding utf8 (Join-Path $lock 'owner.txt')
                Remove-Item -LiteralPath $ticket -Force -ErrorAction SilentlyContinue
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
                Start-Sleep -Seconds 2
            }
        }
    }
}

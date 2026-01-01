# The cold visit of a STAGED release (Docs/REPRODUCE.md 7): the page folder and the data folder as they will be committed (the page
# pinned to the data branch's commit sha), served by Tools/host_sim.mjs as two origins behind ONE shaped link: the page host sends no
# COOP/COEP (the page reloads once under its worker, as on GitHub Pages), the data host behaves like raw.githubusercontent.com (CORS for
# any origin, text/plain with nosniff, single byte ranges, a preflight refused, a round trip per request), under the same path the real
# URL has: /<sha>/<data folder>/. The staged page is copied and pinned to the local data origin; the staged files are not touched.
# A visitor's cold visit (a fresh Chrome profile, muted, off-screen, run_page.py) is timed to the game's first view (UE_RUN MWH_VIEW_READY).
# Heavy (a browser run): hold the shared lock (Tools\heavy_lock.ps1) and run Tools\wait_game.ps1 first, as for any other run.
# Usage: Tools\staged_cold.ps1 -PageDir <page folder> -DataDir <data folder> -Sha <commit sha of the data branch> [-DataFolder data-1] [-Rounds 2] [-Warm] [-Tag staged] [-Mbit 50] [-RttMs 40]
param(
	[Parameter(Mandatory = $true)][string]$PageDir,
	[Parameter(Mandatory = $true)][string]$DataDir,
	[Parameter(Mandatory = $true)][string]$Sha,
	[string]$DataFolder = 'data-1',
	[string]$PagePath = '/',   # the path the page is served under, e.g. /demos/[SHOW]-metahuman/
	[int]$Rounds = 2,
	[switch]$Warm,
	# the visit keeps its downloaded data (?keep=1, Web/mwh-storage.js); without it a visit is memory only (?keep=0), as a visitor's default; either answers the cover's question
	[switch]$KeepData,
	[string]$Tag = 'staged',
	[string]$Cmds = '',   # mwh.* commands run in each visit (sent in the page's address), e.g. a character picked; empty: the plain first view
	[string]$StopOn = 'UE_RUN MWH_VIEW_READY',
	[int]$Mbit = 50,
	[int]$RttMs = 40,
	[string]$Report = '',
	[string]$Node = 'node',
	[string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE)
)
$ErrorActionPreference = 'Stop'
$PageDir = (Resolve-Path $PageDir).Path; $DataDir = (Resolve-Path $DataDir).Path
$py = Join-Path $Engine 'Engine\Binaries\ThirdParty\Python3\Win64\python.exe'
$wp = Join-Path $PSScriptRoot 'web_publish.py'
$saved = (Resolve-Path (Join-Path $PSScriptRoot '..\Saved')).Path
$hosting = Join-Path $saved "SIZE\staged_$Tag"
if (Test-Path $hosting) { Remove-Item -Recurse -Force $hosting }
New-Item -ItemType Directory -Force $hosting | Out-Null
$page = Join-Path $hosting 'page'
Copy-Item $PageDir $page -Recurse
if ((Get-Content (Join-Path $page 'index.html') -Raw) -notmatch '<meta name="ue-sw-isolation" content="1">') { throw 'the staged page does not carry the isolation fallback (ue-sw-isolation 1)' }
$data = $DataDir
function Get-FreePort { $l = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $l.Start(); $p = $l.LocalEndpoint.Port; $l.Stop(); $p }
$pagePort = Get-FreePort; $dataPort = Get-FreePort
$prefix = "/$Sha/$DataFolder/"
$run = Join-Path $saved "SIZE\cold_$Tag"
if (Test-Path $run) { Remove-Item -Recurse -Force $run }
New-Item -ItemType Directory -Force $run | Out-Null
& $py -I $wp pin --page $page --data-base-url "http://127.0.0.1:$dataPort$prefix" | Out-Null
function Start-Sim($log) {
	$sa = @((Join-Path $PSScriptRoot 'host_sim.mjs'), '--page', $page, '--data', $data, '--data-prefix', $prefix, '--mbit', $Mbit, '--rtt', $RttMs,
		'--page-port', $pagePort, '--page-prefix', $PagePath, '--data-port', $dataPort, '--log', $log)
	$p = Start-Process -FilePath $Node -ArgumentList $sa -WindowStyle Hidden -PassThru -RedirectStandardOutput "$log.stdout.txt" -RedirectStandardError "$log.stderr.txt"
	for ($i = 0; $i -lt 60; $i++) { Start-Sleep -Milliseconds 250; if ((Get-Content "$log.stdout.txt" -ErrorAction SilentlyContinue | Select-Object -First 1)) { return $p } }
	throw 'host_sim did not start'
}
function Invoke-Visit([string]$name, [bool]$keep) {
	$log = Join-Path $run "$name.serve.jsonl"
	$sim = Start-Sim $log
	try {
		& (Join-Path $PSScriptRoot 'wait_game.ps1') | Out-Null
		$a = @{ Stage = $page; BaseUrl = ("http://127.0.0.1:$pagePort" + $PagePath.TrimEnd('/')); Visitor = $true; Query = $(if ($KeepData) { 'keep=1' } else { 'keep=0' }); Cmds = $Cmds; Tag = "${Tag}_visit"; StopOn = $StopOn; TimeoutS = 900 }
		if ($Cmds) { $a.UrlScript = $true }
		if ($keep) { $a.KeepProfile = $true }
		& (Join-Path $PSScriptRoot 'run_web.ps1') @a | Select-Object -Last 1 | Out-Null
	}
	finally { if ($sim -and -not $sim.HasExited) { Stop-Process -Id $sim.Id -Force } }
	$visit = Join-Path $saved "P2\${Tag}_visit"
	Copy-Item $log (Join-Path $visit 'serve.jsonl') -Force
	$con = @(Get-Content (Join-Path $visit 'console.log') -ErrorAction SilentlyContinue)
	$t = @{}
	foreach ($l in $con) {
		if ($l -match '^\[\s*([\d.]+)\].*UE_RUN BOOT page') { $t.page = [double]$Matches[1] }   # (the last load's mark: the page reloads once under its worker)
		if ($l -match '^\[\s*([\d.]+)\].*UE_RUN MWH_VIEW_READY app_seconds=([\d.]+)') { $t.view = [double]$Matches[1]; $t.app = [double]$Matches[2] }
		if ($l -match '^\[\s*([\d.]+)\].*UE_RUN READY$') { $t.ready = [double]$Matches[1] }
		if ($l -match '^\[\s*([\d.]+)\].*UE_RUN MWH_READY ') { $t.face = [double]$Matches[1] }
	}
	# the MiB the link carried up to the first view (Tools/s0_cold_report.py, from the host's log)
	$mib = 0.0   # (MiB)
	$cj = Join-Path $run "$name.cold.json"
	& $py -I (Join-Path $PSScriptRoot 's0_cold_report.py') --run $visit --label $name --json $cj | Out-Null
	if (Test-Path $cj) {
		$m = (Get-Content $cj -Raw | ConvertFrom-Json).marks.'first complete view'
		if ($m -and $m.mib) { $mib = [double]$m.mib }
	}
	$pageToView = $null
	if ($t.view -and $t.page) { $pageToView = [math]::Round($t.view - $t.page, 1) }
	$row = [pscustomobject]@{ Visit = $name; FromNavigation = $t.view; FromPageMark = $pageToView; AppSeconds = $t.app; EngineReady = $t.ready; FaceReady = $t.face; LinkMiB = [math]::Round($mib, 1) }
	Copy-Item (Join-Path $visit 'console.log') (Join-Path $run "$name.console.log") -Force
	Copy-Item (Join-Path $visit 'final.png') (Join-Path $run "$name.final.png") -Force -ErrorAction SilentlyContinue
	($row | Format-List | Out-String) | Write-Host
	$row
}
$rows = @()
for ($i = 1; $i -le $Rounds; $i++) {
	$vd = Join-Path $saved "P2\${Tag}_visit"
	if (Test-Path $vd) { Remove-Item -Recurse -Force $vd }
	$rows += Invoke-Visit "cold$i" $false
}
if ($Warm) { $rows += Invoke-Visit 'warm' $true }
$md = "| Visit | from the navigation, s | from the page's start mark, s | app_seconds | engine ready, s | face model ready, s | link MiB |`n|---|---:|---:|---:|---:|---:|---:|`n"
foreach ($r in $rows) { $md += "| $($r.Visit) | $($r.FromNavigation) | $($r.FromPageMark) | $($r.AppSeconds) | $($r.EngineReady) | $($r.FaceReady) | $($r.LinkMiB) |`n" }
$md | Write-Host
if ($Report) { Set-Content -Path $Report -Value $md -Encoding utf8 }
Set-Content -Path (Join-Path $run 'cold.md') -Value $md -Encoding utf8
"size_cold: reports in $run"

# The cold visit as a visitor gets it from static hosting, measured (size round, Docs/SIZE_ROUND.md): a published folder is split into
# a page and its data, served by Tools/host_sim.mjs as two origins behind ONE shaped link (the page host sends no COOP/COEP, so the page
# reloads once under its worker, as on GitHub Pages; the data host behaves like raw.githubusercontent.com: CORS for any origin,
# text/plain with nosniff, single byte ranges, no Content-Encoding, a preflight refused, a round trip per request), and a visitor's cold
# visit (a fresh Chrome profile, muted, off-screen, run_page.py) is timed to the game's first view (UE_RUN MWH_VIEW_READY).
# Rounds: -Rounds cold visits, each on a fresh profile; -Warm then visits again on the last round's profile (the data worker's cache).
# One report line per visit: seconds from the navigation, from the page's own start mark (UE_RUN BOOT page, the clock of
# Docs/IMPORT_EXPORT.md 4.8), and the game's own app_seconds (the clock of the content round's 61.0 s), with the MiB the link carried.
# Heavy (a browser run): hold the shared lock (Tools\heavy_lock.ps1) and run Tools\wait_game.ps1 first, as for any other run.
# Usage: Tools\size_cold.ps1 -Pub <web_publish.py build folder> [-Rounds 2] [-Warm] [-Tag size] [-Mbit 50] [-RttMs 40] [-Report <md file>]
param(
	[Parameter(Mandatory = $true)][string]$Pub,
	[int]$Rounds = 2,
	[switch]$Warm,
	# the visit keeps its downloaded data (?keep=1, Web/mwh-storage.js): the warm visit then finds it; without it a visit is memory only (?keep=0), as a visitor's default
	[switch]$KeepData,
	[string]$Tag = 'size',
	[int]$Mbit = 50,
	[int]$RttMs = 40,
	[string]$Report = '',
	[string]$Node = 'node',
	[string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE)
)
$ErrorActionPreference = 'Stop'
$Pub = (Resolve-Path $Pub).Path
$py = Join-Path $Engine 'Engine\Binaries\ThirdParty\Python3\Win64\python.exe'
$wp = Join-Path $PSScriptRoot 'web_publish.py'
$saved = (Resolve-Path (Join-Path $PSScriptRoot '..\Saved')).Path
# the two folders of a release (hard links: no second copy), the page with the isolation fallback a host without COOP/COEP needs
$hosting = Join-Path (Split-Path $Pub) ('hosting_' + (Split-Path $Pub -Leaf))
$page = Join-Path $hosting 'page'; $data = Join-Path $hosting 'data'
if (Test-Path $hosting) { Remove-Item -Recurse -Force $hosting }
& $py -I $wp split --from $Pub --page $page --data $data | Select-Object -Last 2
if ($LASTEXITCODE -ne 0) { throw 'split failed' }
$index = Join-Path $page 'index.html'
$text = Get-Content $index -Raw
$new = $text -replace '(<meta\s+name="ue-sw-isolation"\s+content=")[^"]*(")', '${1}1${2}'
if ($new -notmatch '<meta name="ue-sw-isolation" content="1">') { throw 'index.html has no ue-sw-isolation meta' }
Remove-Item $index -Force   # (a hard link: the original must not change)
[IO.File]::WriteAllText($index, $new, (New-Object Text.UTF8Encoding($false)))
# fixed ports: the data worker's cache belongs to the page's origin, which a warm visit must find again
function Get-FreePort { $l = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $l.Start(); $p = $l.LocalEndpoint.Port; $l.Stop(); $p }
$pagePort = Get-FreePort; $dataPort = Get-FreePort
$prefix = '/0123456789abcdef0123456789abcdef01234567/release/'
$run = Join-Path $saved "SIZE\cold_$Tag"
if (Test-Path $run) { Remove-Item -Recurse -Force $run }
New-Item -ItemType Directory -Force $run | Out-Null
& $py -I $wp pin --page $page --data-base-url "http://127.0.0.1:$dataPort$prefix" | Out-Null
function Start-Sim($log) {
	$sa = @((Join-Path $PSScriptRoot 'host_sim.mjs'), '--page', $page, '--data', $data, '--data-prefix', $prefix, '--mbit', $Mbit, '--rtt', $RttMs,
		'--page-port', $pagePort, '--data-port', $dataPort, '--log', $log)
	$p = Start-Process -FilePath $Node -ArgumentList $sa -WindowStyle Hidden -PassThru -RedirectStandardOutput "$log.stdout.txt" -RedirectStandardError "$log.stderr.txt"
	for ($i = 0; $i -lt 60; $i++) { Start-Sleep -Milliseconds 250; if ((Get-Content "$log.stdout.txt" -ErrorAction SilentlyContinue | Select-Object -First 1)) { return $p } }
	throw 'host_sim did not start'
}
function Invoke-Visit([string]$name, [bool]$keep) {
	$log = Join-Path $run "$name.serve.jsonl"
	$sim = Start-Sim $log
	try {
		& (Join-Path $PSScriptRoot 'wait_game.ps1') | Out-Null
		$a = @{ Stage = $page; BaseUrl = "http://127.0.0.1:$pagePort"; Visitor = $true; Query = $(if ($KeepData) { 'keep=1' } else { 'keep=0' }); Cmds = ''; Tag = "${Tag}_visit"; StopOn = 'UE_RUN MWH_VIEW_READY'; TimeoutS = 900 }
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

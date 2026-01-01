# The release publish as one scripted path (review round 1, Docs/REVIEW1_FIXES.md; Web/DELIVERY.md 7), for the one allowed host: the
# page on GitHub Pages (no COOP/COEP: the page's worker adds them after one reload) and the data pinned by commit sha on a data branch
# (raw.githubusercontent.com: another origin, CORS, no preflight). Nothing is pushed or published here; the script writes folders.
#   1. Tools\publish_web.ps1 -InjectIsolation -RecordStartup: the build with its start-up list recorded from a cold visit of it, the
#      page settings of a release (tier, dpr, GPU floor, the unofficial-port line), the isolation fallback on;
#   2. web_publish.py split: <Out>\page (about 20 files, the commit on the site's branch) and <Out>\data (the data files, the commit
#      on the data branch, a folder per build);
#   3. -DataBaseUrl: web_publish.py pin, so the page reads its data from there (https://raw.githubusercontent.com/<user>/<repo>/<commit
#      sha>/<folder>/: the sha exists once the data is committed; the push is a separate step);
#   4. -Rehearse: the same two folders on two local origins behind one shaped link (Tools/host_sim.mjs: a plain static page host, a data host
#      that behaves like raw.githubusercontent.com), and a visitor's cold visit through them, the isolation reload included, with the
#      marks of Tools\s0_cold_report.py. -Fault adds a rate limit or an outage on the data host (e.g. data:429:60:20).
# Usage: Tools\release_publish.ps1 -Stage Saved\OutShipping\Wasm -Out Saved\Release\r1 [-DataBaseUrl <url>] [-Rehearse] [-Net 50] [-Fault ...]
#        [-FromBuild <folder>]  (reuse a build folder made by publish_web.ps1: skip step 1)
param(
	[string]$Stage = (Join-Path $PSScriptRoot '..\Saved\OutShipping\Wasm'),
	[Parameter(Mandatory = $true)][string]$Out,
	[string]$DataBaseUrl = '',
	[string]$FromBuild = '',
	[switch]$Rehearse,
	[int]$Mbit = 50,
	[int]$RttMs = 40,
	[string[]]$Fault = @(),
	[string]$Tag = 'release_rehearsal',
	[string]$Node = 'node',
	[string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE)
)
$ErrorActionPreference = 'Stop'
$Out = [IO.Path]::GetFullPath($Out)
$py = Join-Path $Engine 'Engine\Binaries\ThirdParty\Python3\Win64\python.exe'
$wp = Join-Path $PSScriptRoot 'web_publish.py'
$build = if ($FromBuild) { (Resolve-Path $FromBuild).Path } else { Join-Path $Out 'build' }
if (-not $FromBuild) {
	& (Join-Path $PSScriptRoot 'publish_web.ps1') -Out $build -Stage $Stage -InjectIsolation -RecordStartup
	if ($LASTEXITCODE -ne 0) { throw 'publish_web failed' }
}
$page = Join-Path $Out 'page'; $data = Join-Path $Out 'data'
foreach ($d in @($page, $data)) { if (Test-Path $d) { Remove-Item -Recurse -Force $d } }
& $py -I $wp split --from $build --page $page --data $data
if ($LASTEXITCODE -ne 0) { throw 'split failed' }
if ($DataBaseUrl) { & $py -I $wp pin --page $page --data-base-url $DataBaseUrl; if ($LASTEXITCODE -ne 0) { throw 'pin failed' } }
$idx = Get-Content (Join-Path $page 'index.html') -Raw
if ($idx -notmatch '<meta name="ue-sw-isolation" content="1">') { throw 'the page does not carry the isolation fallback (ue-sw-isolation 1)' }
'release folders: page {0} ({1} files), data {2} ({3} files)' -f $page, @(Get-ChildItem $page -Recurse -File).Count, $data, @(Get-ChildItem $data -Recurse -File).Count
if (-not $Rehearse) { 'not rehearsed here (-Rehearse); the data branch commit gives the sha for -DataBaseUrl'; exit 0 }

# the rehearsal: two origins, one shaped link
$run = Join-Path (Resolve-Path (Join-Path $PSScriptRoot '..\Saved')).Path "P2\$Tag"
if (Test-Path $run) { Remove-Item -Recurse -Force $run }
New-Item -ItemType Directory -Force $run | Out-Null
$prefix = '/0123456789abcdef0123456789abcdef01234567/release/'
$sa = @((Join-Path $PSScriptRoot 'host_sim.mjs'), '--page', $page, '--data', $data, '--data-prefix', $prefix, '--mbit', $Mbit, '--rtt', $RttMs, '--log', (Join-Path $run 'serve.jsonl'))
foreach ($f in $Fault) { $sa += @('--fault', $f) }
$sim = Start-Process -FilePath $Node -ArgumentList $sa -WindowStyle Hidden -PassThru -RedirectStandardOutput (Join-Path $run 'host.stdout.txt') -RedirectStandardError (Join-Path $run 'host.stderr.txt')
try {
	$ports = $null
	for ($i = 0; $i -lt 60 -and -not $ports; $i++) {
		Start-Sleep -Milliseconds 250
		$t = Get-Content (Join-Path $run 'host.stdout.txt') -ErrorAction SilentlyContinue | Select-Object -First 1
		if ($t) { $ports = $t | ConvertFrom-Json }
	}
	if (-not $ports) { throw 'host_sim did not start' }
	& $py -I $wp pin --page $page --data-base-url "http://127.0.0.1:$($ports.data)$prefix"
	& (Join-Path $PSScriptRoot 'wait_game.ps1') | Out-Null
	# (run_web writes its own run folder; the host's log is copied in after)
	& (Join-Path $PSScriptRoot 'run_web.ps1') -Stage $page -BaseUrl "http://127.0.0.1:$($ports.page)" -Visitor -Query '' -Cmds 'mwh.preset Ada' -UrlScript `
		-Tag "${Tag}_visit" -StopOn 'UE_RUN MWH_PRESET_READY' -TimeoutS 900 | Select-Object -Last 4
}
finally {
	if ($sim -and -not $sim.HasExited) { Stop-Process -Id $sim.Id -Force }
}
$visit = Join-Path (Resolve-Path (Join-Path $PSScriptRoot '..\Saved')).Path "P2\${Tag}_visit"
Copy-Item (Join-Path $run 'serve.jsonl') (Join-Path $visit 'serve.jsonl') -Force
& $py -I (Join-Path $PSScriptRoot 's0_cold_report.py') --run $visit --label "release rehearsal, $Mbit Mbit/s, $RttMs ms, two origins" --md (Join-Path $visit 'cold.md') --json (Join-Path $visit 'cold.json')

# Runs the staged web build in Chrome (headed, off-screen, muted) through Epic's run_page.py, with a script of mwh.*
# console commands sent as the harness's exec= steps once the face is ready (UE_RUN MWH_READY); the game runs them one
# after another. Shots come from the page harness (the game prints HARNESS SHOT <name>), the run ends on MWH_TEST_DONE.
# Usage: Tools\run_web.ps1 -Cmds "mwh.shot a,mwh.drag 13 0 -60 1,mwh.done" [-Tag web] [-Query "<page query>"]
#        [-Pull "mwhp2/web_after.bin"  (OPFS: the Saved folder is the root, names lower-case)] [-TimeoutS 900] [-Stage <Wasm stage>]
#        -Visitor: the page as a visitor opens it (no ?harness=1: the cover, the GPU check and the page's own tier pick; no
#        ?tier= unless -Query names one), e.g. -Visitor -Query "" -Cmds "" -StopOn "UE_RUN MWH_PRESET_READY"
#        -UrlScript: the commands go into the page's address (?mwhrun=..., MwhPage.h) instead of exec= steps: a Shipping build has no
#        console and no window.ueExec
param(
	[string]$Cmds = '',
	[switch]$UrlScript,
	[string]$Tag = 'web',
	# (no ?tier=: the page picks the renderer as for a visitor; the desktop tier where the adapter has what it needs, S0)
	[string]$Query = '',
	[switch]$Visitor,
	[string]$StopOn = 'MWH_TEST_DONE',
	[string[]]$Pull = @(),
	[int]$TimeoutS = 900,
	[string]$UeArgs = '',
	[string]$RawInput = '',   # more harness steps 'T:action;...' (T after the anchor), e.g. '2:click=851,1022'
	[string]$Anchor = 'MWH_READY',   # READY: the engine's first frame (the face model is still loading then)
	[string]$PageArgs = '',   # more run_page.py arguments, e.g. '--hardware-concurrency 4'
	[string]$Stage = (Join-Path $PSScriptRoot '..\Saved\Out\Wasm'),
	[string]$Net = '',   # serve.py's --net: 50mbit (50 Mbit/s, 40 ms), 10mbit, <Mbit>/<ms>; none or empty: the local server's own speed
	[string]$BaseUrl = '',   # an origin that is already serving the page (Tools/host_sim.mjs: page and data on two origins): no local server is started, e.g. http://127.0.0.1:8123
	[string]$Viewport = '1920x1080',   # the page's size (the canvas follows it)
	[switch]$KeepProfile,   # a second visit on the Chrome profile (and so the data worker's cache) the run of this -Tag left: only the run's other files are replaced
	[string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE),
	[string]$Python = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_WEB_PYTHON),
	[string]$Chrome = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') PROBE_CHROME)
)
$ErrorActionPreference = 'Stop'
$Stage = (Resolve-Path $Stage).Path
$web = Join-Path $Engine 'Engine\Platforms\Wasm\Build\Tools\web'
$out = Join-Path (Resolve-Path (Join-Path $PSScriptRoot '..\Saved')).Path "P2\$Tag"
if (Test-Path $out) {
	if ($KeepProfile) { Get-ChildItem $out -Force | Where-Object { $_.Name -ne 'profile' } | Remove-Item -Recurse -Force }
	else { Remove-Item -Recurse -Force $out }
}
New-Item -ItemType Directory -Force $out | Out-Null
$env:PROBE_CHROME = $Chrome
$tmp = & (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_TMP
New-Item -ItemType Directory -Force $tmp | Out-Null
$env:TMP = $tmp
$env:TEMP = $tmp

# a free port (never a fixed one: other servers run on this machine)
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
$pyEngine = Join-Path $Engine 'Engine\Binaries\ThirdParty\Python3\Win64\python.exe'
$serveArgs = @('-I', "`"$(Join-Path $web 'serve.py')`"", '--root', "`"$Stage`"", '--port', $port)
# every response the page got, for the byte counts (Tools/web_publish.py report --log <out>/serve.jsonl --root <stage>)
$serveArgs += @('--log-json', "`"$(Join-Path $out 'serve.jsonl')`"")
# a visitor's link (serve.py shapes what it sends: DevTools throttling does not reach the page's service worker's fetches)
if ($Net) { $serveArgs += @('--net', $Net) }
$server = $null
if (-not $BaseUrl) {
	$server = Start-Process -FilePath $pyEngine -ArgumentList $serveArgs `
		-WindowStyle Hidden -PassThru -RedirectStandardOutput (Join-Path $out 'serve.stdout.txt') -RedirectStandardError (Join-Path $out 'serve.stderr.txt')
}
try {
	$deadline = (Get-Date).AddSeconds(30)
	while (-not $BaseUrl -and (Get-Date) -lt $deadline) {
		try { $c = [Net.Sockets.TcpClient]::new('127.0.0.1', $port); $c.Close(); break } catch { Start-Sleep -Milliseconds 300 }
	}
	# the script's commands, a fraction of a second apart after the face is ready (the game queues and runs them in order)
	$steps = @(); $t = 0.5
	$q = $Query
	if ($UrlScript) {
		# (the game queues them at start and runs them once the face is ready)
		$list = @($Cmds -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ }) -join ','
		if ($list) { $q = (@($q, "mwhrun=$([Uri]::EscapeDataString($list))") | Where-Object { $_ }) -join '&' }
	}
	else {
		foreach ($c in ($Cmds -split ',')) { if ($c.Trim()) { $steps += ('{0}:exec={1}' -f $t.ToString([Globalization.CultureInfo]::InvariantCulture), $c.Trim()); $t += 0.3 } }
	}
	$origin = if ($BaseUrl) { $BaseUrl.TrimEnd('/') } else { "http://127.0.0.1:$port" }
	$url = "$origin/index.html" + $(if ($q) { "?$q" } else { '' })
	$a = @("`"$(Join-Path $web 'run_page.py')`"", '--url', $url, '--out', "`"$out`"", '--headed',
		'--timeout', $TimeoutS, '--input-anchor', "`"$Anchor`"", '--input', "`"$((@($steps) + @($RawInput | Where-Object { $_ })) -join ';')`"", '--stop-on', "`"$StopOn`"",
		'--stop-delay', '3', '--mem-every', '5', '--chrome-arg=--mute-audio', '--viewport', $Viewport)
	if ($Visitor) { $a += '--no-harness' }
	if ($KeepProfile) { $a += '--keep-profile' }
	if ($UeArgs -ne '') { $a += "--args=`"$UeArgs`"" }
	if ($PageArgs -ne '') { $a += $PageArgs.Split(' ', [StringSplitOptions]::RemoveEmptyEntries) }
	foreach ($p in $Pull) { $a += @('--pull', "`"$p=$(Join-Path $out ([IO.Path]::GetFileName($p)))`"") }
	$rp = Start-Process -FilePath $Python -ArgumentList $a -WindowStyle Hidden -PassThru -RedirectStandardOutput (Join-Path $out 'run_page.stdout.txt') `
		-RedirectStandardError (Join-Path $out 'run_page.stderr.txt')
	$rp.WaitForExit()
	"run_page exit $($rp.ExitCode)"
}
finally {
	if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force }
}
$console = Join-Path $out 'console.log'
if (Test-Path $console) {
	Get-Content $console | Select-String -Pattern 'UE_RUN MWH|MWH init|MWH face|HARNESS (SHOT|ABORT)|WebGPU tier|Error:|error' | Select-Object -Last 80 |
		ForEach-Object { $_.Line.Substring(0, [Math]::Min(400, $_.Line.Length)) }
}
Get-Content (Join-Path $out 'run_page.stderr.txt') -ErrorAction SilentlyContinue | Select-Object -Last 10
# A pipeline Chrome refuses for a per-stage limit gives a black or missing surface and no failed run: the face skin's pixel shader
# is exactly at WebGPU's 48 sampled textures (Docs/LOOK_ITEMS.md, Open 5), so any texture added to that material shows up here
if (Test-Path $console) {
	$limit = @(Select-String -Path $console -Pattern 'exceeds the maximum per-stage limit|number of sampled textures \(\d+\)' | Select-Object -First 3)
	if ($limit.Count) {
		'RUN CHECK FAILED: the GPU refused a pipeline over a per-stage limit (the face skin shader allows 48 sampled textures):'
		$limit | ForEach-Object { '  ' + $_.Line.Substring(0, [Math]::Min(300, $_.Line.Length)) }
		$global:LASTEXITCODE = 3
	}
}
"run_web done -> $out"

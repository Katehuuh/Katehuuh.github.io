# Runs a page in Chrome (headed, off-screen, muted) through Epic's run_page.py with Chrome's FAKE camera: the browser's capture device
# is a video file (a .y4m or .mjpeg), never the machine's real camera (--use-fake-device-for-media-stream, and the permission prompt is
# answered by --use-fake-ui-for-media-stream). The page is served from a folder by Epic's serve.py (cross-origin isolated).
# Heavy: call it through Tools\ux\heavy_run.ps1 (the shared lock, and no run beside a game being played).
# Usage: Tools\webcam\run_cam_page.ps1 -Root <folder with the page> -Page "index.html?x=1" -Tag <name> [-Video <file.y4m>] [-StopOn "WEBCAM DONE"]
#        [-Out <folder>] [-TimeoutS 600] [-Viewport 1280x720] [-Net 50mbit] [-ChromeArgs "--a --b"] [-NoCamera] [-KeepProfile] [-Port <n>]
# The run's console and the shots go to <Out>\<Tag> (default Saved\WEBCAM\runs): console.log, serve.jsonl, run_page.stderr.txt.
param(
	[Parameter(Mandatory = $true)][string]$Root,
	[string]$Page = 'index.html',
	[string]$Tag = 'cam',
	[string]$Video = '',
	[string]$StopOn = 'WEBCAM DONE',
	[string]$Out = (Join-Path $PSScriptRoot '..\..\Saved\WEBCAM\runs'),
	[int]$TimeoutS = 600,
	[string]$Viewport = '1280x720',
	[string]$Net = '',
	# timed steps of run_page.py (--input): 'T:shot=name;T:...', T in seconds after the first console line that contains -Anchor (from the load when none)
	[string]$InputSteps = '',
	[string]$Anchor = '',
	# a script run in the page before its own (run_page.py --init-script)
	[string]$InitScript = '',
	[string]$ChromeArgs = '',
	[int]$Port = 0,   # a fixed port: a second visit with -KeepProfile is the same origin, so it finds the first visit's caches
	[switch]$NoCamera,
	[switch]$KeepProfile,
	[string]$Engine = $(& (Join-Path $PSScriptRoot '..\mwh_path.ps1') MWH_ENGINE),
	[string]$Python = $(& (Join-Path $PSScriptRoot '..\mwh_path.ps1') MWH_WEB_PYTHON),
	[string]$Chrome = $(& (Join-Path $PSScriptRoot '..\mwh_path.ps1') PROBE_CHROME)
)
$ErrorActionPreference = 'Stop'
$Root = (Resolve-Path $Root).Path
$web = Join-Path $Engine 'Engine\Platforms\Wasm\Build\Tools\web'
New-Item -ItemType Directory -Force $Out | Out-Null
$out = Join-Path (Resolve-Path $Out).Path $Tag
if (Test-Path $out) {
	if ($KeepProfile) { Get-ChildItem $out -Force | Where-Object { $_.Name -ne 'profile' } | Remove-Item -Recurse -Force }
	else { Remove-Item -Recurse -Force $out }
}
New-Item -ItemType Directory -Force $out | Out-Null
$env:PROBE_CHROME = $Chrome
$tmp = & (Join-Path $PSScriptRoot '..\mwh_path.ps1') MWH_TMP
New-Item -ItemType Directory -Force $tmp | Out-Null
$env:TMP = $tmp; $env:TEMP = $tmp

$port = $Port
if (-not $port) { $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop() }
$pyEngine = Join-Path $Engine 'Engine\Binaries\ThirdParty\Python3\Win64\python.exe'
$serveArgs = @('-I', "`"$(Join-Path $web 'serve.py')`"", '--root', "`"$Root`"", '--port', $port, '--log-json', "`"$(Join-Path $out 'serve.jsonl')`"")
if ($Net) { $serveArgs += @('--net', $Net) }
$server = Start-Process -FilePath $pyEngine -ArgumentList $serveArgs -WindowStyle Hidden -PassThru `
	-RedirectStandardOutput (Join-Path $out 'serve.stdout.txt') -RedirectStandardError (Join-Path $out 'serve.stderr.txt')
try {
	$deadline = (Get-Date).AddSeconds(30)
	while ((Get-Date) -lt $deadline) {
		try { $c = [Net.Sockets.TcpClient]::new('127.0.0.1', $port); $c.Close(); break } catch { Start-Sleep -Milliseconds 300 }
	}
	$url = "http://127.0.0.1:$port/$Page"
	$a = @("`"$(Join-Path $web 'run_page.py')`"", '--url', "`"$url`"", '--out', "`"$out`"", '--headed', '--no-harness',
		'--timeout', $TimeoutS, '--stop-on', "`"$StopOn`"", '--stop-delay', '2', '--chrome-arg=--mute-audio', '--viewport', $Viewport)
	if (-not $NoCamera) {
		if (-not $Video) { throw 'a fake camera needs -Video <file.y4m|file.mjpeg> (or -NoCamera)' }
		$Video = (Resolve-Path $Video).Path
		$a += @('--chrome-arg=--use-fake-device-for-media-stream', '--chrome-arg=--use-fake-ui-for-media-stream', "--chrome-arg=`"--use-file-for-fake-video-capture=$Video`"")
	}
	if ($InputSteps) {
		$a += @('--input', "`"$InputSteps`"")
		if ($Anchor) { $a += @('--input-anchor', "`"$Anchor`"") }
	}
	if ($InitScript) { $a += @('--init-script', ('"' + (Resolve-Path $InitScript).Path + '"')) }
	if ($KeepProfile) { $a += '--keep-profile' }
	foreach ($x in ($ChromeArgs -split ' ' | Where-Object { $_ })) { $a += "--chrome-arg=$x" }
	$rp = Start-Process -FilePath $Python -ArgumentList $a -WindowStyle Hidden -PassThru -RedirectStandardOutput (Join-Path $out 'run_page.stdout.txt') `
		-RedirectStandardError (Join-Path $out 'run_page.stderr.txt')
	$rp.WaitForExit()
	"run_page exit $($rp.ExitCode)"
}
finally {
	if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force }
}
"run_cam_page done -> $out"

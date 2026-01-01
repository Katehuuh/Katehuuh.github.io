# The webcam's Full body on a published build (Shipping), Chrome's FAKE camera (a video file; never the machine's camera), Docs/MOCAP_ROUND.md:
# a preset framed whole, the game's frame rate with the webcam off, then on (the body tracked with the face; the body tracker's samples traced: UE_RUN
# MWH_MOCAP; the limbs' directions each frame: UE_RUN MWH_BONES), pictures every -Every seconds, then off again. The module's per-frame
# trace (WEBCAM B / H / F lines) and the browser main thread's health (PERFMAIN, Tools/webcam/perf_init.js) are kept.
# Heavy: call it through Tools\ux\heavy_run.ps1 (the shared lock).
# Usage: Tools\webcam\run_mocap.ps1 -Pub <published folder> -Video <file.y4m> -Tag <name> [-Preset Kelvin] [-Viewport 1920x1080] [-LiveS 30]
#        [-Shots 8] [-Every 3] [-NoMirror] [-Framing body] [-Extra 'mwh.exec mwh.Mocap.FootLock 0'] [-Out <folder>]
#        then: python -I Tools/webcam/perf_summary.py <Out>\<Tag>\console.log; python -I Tools/webcam/mocap_summary.py <Out>\<Tag>\console.log
param(
	[Parameter(Mandatory = $true)][string]$Pub,
	[Parameter(Mandatory = $true)][string]$Video,
	[string]$Tag = 'mocap',
	[string]$Preset = 'Kelvin',
	[string]$Viewport = '1920x1080',
	[int]$LiveS = 30,
	[int]$OffS = 15,
	[int]$Shots = 0,
	[double]$Every = 3,
	[string]$Framing = 'body',
	[switch]$NoMirror,
	[string]$Extra = '',
	[string]$Query = '',
	[string]$Out = (Join-Path $PSScriptRoot '..\..\Saved\WEBCAM\mocap_runs')
)
$ErrorActionPreference = 'Stop'
$inv = [Globalization.CultureInfo]::InvariantCulture
$steps = @("mwh.preset $Preset", 'mwh.wait 3', 'mwh.body', 'mwh.preview', 'mwh.wait 40', "mwh.framing $Framing", 'mwh.exec mwh.Trace.Mocap 1', 'mwh.exec mwh.Trace.Bones 1')
if ($Extra) { $steps += ($Extra -split ',') }
$steps += @("mwh.fps $OffS before")
if ($NoMirror) { $steps += 'mwh.webcam mirror 0' }
$steps += @('mwh.webcam on', 'mwh.wait 20', 'mwh.webcam status', "mwh.framing $Framing", "mwh.fps $LiveS live", 'mwh.webcam status')
for ($i = 1; $i -le $Shots; $i++) { $steps += @(('mwh.shot s{0:00}' -f $i), ('mwh.wait {0}' -f $Every.ToString($inv))) }
# (the 3 s after the stop are measured on their own: the body's way back to its clip)
$steps += @('mwh.webcam status', 'mwh.webcam off', 'mwh.fps 3 stop', "mwh.fps $OffS after", 'mwh.webcam status', 'mwh.done')
$page = 'index.html?keep=0&mwhcam_trace=1' + $Query + '&mwhrun=' + [Uri]::EscapeDataString($steps -join ',')
& (Join-Path $PSScriptRoot 'run_cam_page.ps1') -Root $Pub -Page $page -Tag $Tag -Video $Video -StopOn 'MWH_TEST_DONE' -TimeoutS 900 `
	-Viewport $Viewport -Out $Out -InitScript (Join-Path $PSScriptRoot 'perf_init.js')

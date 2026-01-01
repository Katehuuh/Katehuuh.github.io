# The webcam's cost on a published build (Shipping), Chrome's FAKE camera (a video file; never the machine's camera): the game's frame
# rate and frame-time spikes before, with the webcam on and after (UE_RUN MWH_PERF lines), the solver's per-frame trace (WEBCAM F lines:
# camera read, detector, head, solver, frame to memory) and the browser main thread's health (PERFMAIN lines, Tools/webcam/perf_init.js).
# Heavy: call it through Tools\ux\heavy_run.ps1 (the shared lock).
# Usage: Tools\webcam\run_perf.ps1 -Pub <published folder> -Video <file.y4m> -Tag <name> [-Viewport 3872x1976] [-LiveS 30] [-Query "&x=1"] [-Out <folder>]
#        then: python -I Tools/webcam/perf_summary.py <Out>\<Tag>\console.log
param(
	[Parameter(Mandatory = $true)][string]$Pub,
	[Parameter(Mandatory = $true)][string]$Video,
	[string]$Tag = 'perf',
	[string]$Preset = 'Kelvin',
	[string]$Viewport = '3872x1976',
	[int]$LiveS = 30,
	[int]$OffS = 20,
	[string]$Query = '',
	[string]$Extra = '',   # more steps after the live window, comma separated (e.g. 'mwh.webcam mirror 0,mwh.wait 3')
	[string]$Out = (Join-Path $PSScriptRoot '..\..\Saved\WEBCAM\runs')
)
$ErrorActionPreference = 'Stop'
$steps = @("mwh.preset $Preset", 'mwh.wait 3', 'mwh.framing face', 'mwh.preview', 'mwh.wait 45', "mwh.fps $OffS before",
	'mwh.webcam on', 'mwh.wait 15', 'mwh.webcam status', "mwh.fps $LiveS live", 'mwh.webcam status')
if ($Extra) { $steps += ($Extra -split ',') }
$steps += @('mwh.webcam off', 'mwh.wait 3', "mwh.fps $OffS after", 'mwh.webcam status', 'mwh.done')
$page = 'index.html?keep=0&mwhcam_trace=1' + $Query + '&mwhrun=' + [Uri]::EscapeDataString($steps -join ',')
& (Join-Path $PSScriptRoot 'run_cam_page.ps1') -Root $Pub -Page $page -Tag $Tag -Video $Video -StopOn 'MWH_TEST_DONE' -TimeoutS 900 `
	-Viewport $Viewport -Out $Out -InitScript (Join-Path $PSScriptRoot 'perf_init.js')

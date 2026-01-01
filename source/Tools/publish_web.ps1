# Publishes a staged web build for the on-demand data worker (Web/sw_ondemand.js, Web/DELIVERY.md):
#  1. lists the containers whose packages the game prefetches by folder (the body kit's, the wardrobe's and their optional
#     containers) with the engine's IoStore commandlet (Tools/p5_containers.ps1; an Unreal process: wait_heavy.ps1 first),
#  2. turns the listings into the worker's groups, one per package (Tools/item_ranges.py),
#  3. writes the published folder (Tools/web_publish.py build --groups), with the page settings MetaWebHuman needs (S0,
#     Docs/S0_RELEASE.md; review round 1, Docs/REVIEW1_FIXES.md): the desktop renderer tier only on an adapter with float32-blendable
#     (the hair strands blend into 32-bit float targets; without it the page picks the forward tier and the game says so), the
#     desktop tier's start preset Cinematic (the Creator's captures' scalability), the render target at the screen's own density
#     (ue-max-dpr 2; the engine's dynamic resolution keeps a slower GPU's frame rate), the face skin shader's 48 sampled textures
#     as a floor a GPU must have (ue-min-gpu-limits: a short adapter gets a message instead of a black frame), the cover kept up
#     until the game's first view (ue-ready game: the game's UE_RUN GAME_READY line lifts it, at most 120 s after the engine's
#     ready marker; UX round: the bar runs to the first view, Web/mwh-cover.js), and a line on the cover and the end and error
#     cards saying this is an unofficial port,
#  4. a start-up list is required (the blocks a cold visit reads before its first view, in read order): -Startup <console.log> of a
#     cold visit of THIS build, or -RecordStartup, which runs that visit on the published folder (Tools/record_startup.ps1) and
#     checks a second one against the list. A record of another build is refused (web_publish.py startup_set).
# Usage: Tools\publish_web.ps1 -Out <folder> [-Stage <staged Wasm folder>] [-DevHooks] [-Containers <regex>]
#            (-Startup <console.log> | -RecordStartup | -NoStartup) [-InjectIsolation]
#   -DevHooks         the worker's test hook on (?mwhdev_block=...: refused downloads); never for visitors
#   -Startup          run_page console logs of a cold visit up to the first view (the worker's SW OD STARTUP line): the start-up set
#                     the worker fetches first (Web/DELIVERY.md 3); Tools\web_publish.py startup sets it again on a published folder
#   -RecordStartup    record it from a cold visit of the folder just written (a muted Chrome on the local throttled server), then
#                     check it against a second visit
#   -ReuseListings    a code-only change to a stage whose containers did not change: the container listings and the groups made for
#                     the last publish of this stage are used again (they take most of the time); never after a cook or a restage
#   -NoStartup        publish without a list (a build for tests that do not measure the start)
#   -BlockSizeFor     REGEX=SIZE, repeatable: a smaller block size for a container whose reads are small and scattered (web_publish.py --block-size-for);
#                     the default keeps the presets container (pakchunk1) in 64 KiB blocks: its start-up reads fall from 17.3 to 4.6 MiB (review round 1, V4),
#                     and the module in 4 MiB blocks (it is read whole, in order: a longer window for zstd, 31.3 MiB against 32.7 in 1 MiB blocks; size round)
#   -InjectIsolation  a host that cannot send COOP/COEP (GitHub Pages): the page registers the worker that adds them and reloads once
#                     (the release path: Tools/release_publish.ps1)
param(
	[Parameter(Mandatory = $true)][string]$Out,
	[string]$Stage = (Join-Path $PSScriptRoot '..\Saved\Out\Wasm'),
	[switch]$DevHooks,
	[string[]]$Startup = @(),
	[switch]$RecordStartup,
	[switch]$NoStartup,
	[switch]$ReuseListings,
	[switch]$InjectIsolation,
	[string[]]$BlockSizeFor = @('pakchunk1-Wasm.ucas=64KiB', '\.wasm$=4MiB'),
	[string[]]$PageMeta = @('ue-desktop-tiers=0.42=Cinematic', 'ue-min-gpu-limits=maxSampledTexturesPerShaderStage=48', 'ue-max-dpr=2', 'ue-ready=game', 'ue-ready-wait=120', 'ue-persist=never'),
	# (what the webcam's start downloads, for the panel's text: Web/mwh-webcam.mjs loadAssets and startBody, in a browser with JSPI)
	[string[]]$LinkSize = @('ue-mwh-webcam-face=/MwhWebcam/((HeadPoseTracker|GenericRigSolver|FaceDetector|TongueNet)\.onnx|TongueNet\.q8|ort[^/]*\.jspi\.(min\.)?(mjs|wasm)|mwh-webcam\.mjs|webcam_(tables|assets)\.json)$',
		'ue-mwh-webcam-body=/MwhWebcam/mp/(vision_bundle\.mjs|vision_wasm_module_internal\.(js|wasm)|[a-z_]+\.task)$'),
	[string[]]$TierFeature = @('SM5=float32-blendable'),
	[string]$CoverNote = 'An unofficial browser port of the MetaHuman Creator, not affiliated with Epic Games.',
	# (the credits and licences beside the page: in the project the text the data branch gets, in the public set that branch's own, above source)
	[string]$Notices = $(@('stage\texts\THIRD_PARTY_NOTICES.md', '..\..\THIRD_PARTY_NOTICES.md') | ForEach-Object { Join-Path $PSScriptRoot $_ } | Where-Object { Test-Path $_ } | Select-Object -First 1),
	[string]$CoverScript = (Join-Path $PSScriptRoot '..\Web\mwh-cover.js'),
	# (the storage choice: nothing is stored before the visitor chooses, Web/mwh-storage.js)
	[string]$StorageScript = (Join-Path $PSScriptRoot '..\Web\mwh-storage.js'),
	# (the WebGPU RHI's one-shot buffers destroyed once submitted, not left to the garbage collector: Web/mwh-gpu.js)
	[string]$GpuScript = (Join-Path $PSScriptRoot '..\Web\mwh-gpu.js'),
	# (the on-demand containers: 3x and 2x, the face texture sets 10-17 and their 4k ones 40-43, the legacy data 50-51 of the content round; what is not listed here is still
	#  loaded, but piece by piece as the engine reads it: no download ahead, none that can be let go)
	[string]$Containers = '^pakchunk(3|1[0-7]|2\d|4[0-3]|5[01])(optional)?-',
	[string]$Listings = (Join-Path $PSScriptRoot '..\Saved\Publish\containers'),
	# container listings made side by side (Tools/p5_containers.ps1 -Parallel)
	[int]$ListParallel = 1,
	[string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE)
)
$ErrorActionPreference = 'Stop'
if (-not $Startup -and -not $RecordStartup -and -not $NoStartup) {
	throw 'a build for visitors needs its start-up list: -Startup <console.log of a cold visit of this build>, or -RecordStartup (a build for tests that do not measure the start: -NoStartup)'
}
$Stage = (Resolve-Path $Stage).Path
& (Join-Path $PSScriptRoot 'wait_heavy.ps1') | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'another heavy Unreal job is still running' }
if (-not $ReuseListings) {
	& (Join-Path $PSScriptRoot 'p5_containers.ps1') -Stage $Stage -Out $Listings -Containers $Containers -Parallel $ListParallel -Engine $Engine | Select-Object -Last 3
}
$py = Join-Path $Engine 'Engine\Binaries\ThirdParty\Python3\Win64\python.exe'
$csvs = @(Get-ChildItem $Listings -Filter '*.csv' | Where-Object { $_.BaseName -match $Containers } | ForEach-Object { $_.FullName })
if ($csvs.Count -eq 0) { throw "no container listings in $Listings" }
$groups = Join-Path $Listings 'groups.json'
if (-not $ReuseListings) {
	& $py -I (Join-Path $PSScriptRoot 'item_ranges.py') --stage $Stage --out $groups @csvs
	if ($LASTEXITCODE -ne 0) { throw 'item_ranges.py failed' }
}
$a = @('-I', (Join-Path $PSScriptRoot 'web_publish.py'), 'build', '--stage', $Stage, '--out', $Out, '--groups', $groups, '--force')
if ($DevHooks) { $a += '--dev-hooks' }
if ($InjectIsolation) { $a += '--inject-isolation' }
foreach ($b in $BlockSizeFor) { $a += @('--block-size-for', $b) }
foreach ($m in $PageMeta) { $a += @('--page-meta', $m) }
foreach ($l in $LinkSize) { $a += @('--link-size', $l) }
foreach ($f in $TierFeature) { $a += @('--tier-feature', $f) }
if ($Notices) { $a += @('--notices', (Resolve-Path $Notices).Path) }
if ($CoverNote) { $a += @('--cover-note', $CoverNote) }
if ($CoverScript -and (Test-Path $CoverScript)) { $a += @('--cover-script', (Resolve-Path $CoverScript).Path) }
if ($StorageScript -and (Test-Path $StorageScript)) { $a += @('--storage-script', (Resolve-Path $StorageScript).Path) }
if ($GpuScript -and (Test-Path $GpuScript)) { $a += @('--gpu-script', (Resolve-Path $GpuScript).Path) }
foreach ($s in $Startup) { $a += @('--startup', (Resolve-Path $s).Path) }
& $py @a
if ($LASTEXITCODE -ne 0) { "publish_web exit $LASTEXITCODE"; exit $LASTEXITCODE }
if ($RecordStartup) {
	& (Join-Path $PSScriptRoot 'record_startup.ps1') -Published $Out
	if ($LASTEXITCODE -ne 0) { "publish_web: the start-up record failed (exit $LASTEXITCODE)"; exit $LASTEXITCODE }
}
"publish_web exit 0 -> $Out"
exit 0

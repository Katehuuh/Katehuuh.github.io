# The webcam's tongue on the page against Python: a copy of a MwhWebcam folder with webcam_test.html as its page, Chrome with the people clip as its fake camera, then page_check.py.
# Heavy for about a minute (Chrome, the GPU): one at a time (Tools\heavy_lock.ps1). The clip must be there: python -I mk_people_y4m.py <folder with TongueNet.*>
# Usage: Tools\webcam\tongue\page_check.ps1 -Content <Content\MwhWebcam> -Out <an empty or new folder> [-Plain] [-NoJspi] [-Port 8823]        exit code 0 = PASS
#   -Plain: the camera not mirrored; -NoJspi: as in a browser without JSPI (onnxruntime's asyncify build)
param([Parameter(Mandatory = $true)][string]$Content, [Parameter(Mandatory = $true)][string]$Out, [switch]$Plain, [switch]$NoJspi, [int]$Port = 8823)
$ErrorActionPreference = 'Stop'
$webcam = Split-Path $PSScriptRoot
$data = & (Join-Path (Split-Path $webcam) 'mwh_path.ps1') MWH_TONGUE_DATA
$clip = Join-Path $data 'c8\tongue\tmp\people.y4m'
$root = Join-Path $Out 'root'; $tag = @('mirrored', 'plain')[[int][bool]$Plain] + @('', '_nojspi')[[int][bool]$NoJspi]
New-Item -ItemType Directory -Force $root | Out-Null
Copy-Item (Join-Path $Content '*') $root -Recurse -Force
Copy-Item (Join-Path $webcam 'webcam_test.html') (Join-Path $root 'index.html') -Force
# (read once: from a cold disk the clip plays at 6 frames a second)
foreach ($f in @($clip) + (Get-ChildItem $root -Recurse -File | ForEach-Object FullName)) { $b = New-Object byte[] 8388608; $s = [IO.File]::OpenRead($f); while ($s.Read($b, 0, $b.Length) -gt 0) {}; $s.Close() }
$init = ''
if ($NoJspi) { $init = Join-Path $Out 'nojspi.js'; Set-Content -Encoding ascii $init 'delete WebAssembly.Suspending;' }
$page = 'index.html?body=0&scenario=crops&kind=tongue&every=400&count=90' + $(if ($Plain) { '&mirror=0' })
& (Join-Path $webcam 'run_cam_page.ps1') -Root $root -Page $page -Tag $tag -Video $clip -Out $Out -TimeoutS 120 -Port $Port -StopOn 'WEBCAMTEST DONE' -InitScript $init
$a = @('-I', (Join-Path $PSScriptRoot 'page_check.py'), (Join-Path $Out "$tag\console.log"), $root); if ($Plain) { $a += '--plain' }
& python @a
exit $LASTEXITCODE

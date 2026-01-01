# P5: lists the staged wardrobe containers (pakchunk20..24: shared pieces, hair, brows/lashes/peach fuzz, beards and mustaches,
# outfits) with the engine's IoStore commandlet, then reports each groom's and outfit size's packed bytes and checks that each is
# one contiguous range (Tools/p5_containers.py). Usage: Tools\p5_containers.ps1 [-Stage <Wasm stage>]
param(
	[string]$Stage = (Join-Path $PSScriptRoot '..\Saved\Out\Wasm'),
	[string]$Out = (Join-Path $PSScriptRoot '..\Saved\P5\containers'),
	# which containers to list (their .utoc names); Tools/publish_web.ps1 also lists the body kit's and the optional ones
	[string]$Containers = '^pakchunk2\d-',
	# listings made side by side (one editor process each, about 70 s a container; each holds 2 to 4 GB)
	[int]$Parallel = 1,
	[string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE)
)
$ErrorActionPreference = 'Stop'
foreach ($n in 'UE-LocalDataCachePath', 'UE-ZenDataPath') {
	$v = [Environment]::GetEnvironmentVariable($n, 'User')
	if ($v) { [Environment]::SetEnvironmentVariable($n, $v, 'Process') }
}
New-Item -ItemType Directory -Force $Out | Out-Null
$project = (Resolve-Path (Join-Path $PSScriptRoot '..\MetaWebHuman.uproject')).Path
$csvs = @()
$running = @()
function Wait-Slot([int]$limit) {
	while (@($script:running | Where-Object { -not $_.Proc.HasExited }).Count -ge $limit) { Start-Sleep -Milliseconds 500 }
}
foreach ($utoc in Get-ChildItem $Stage -Recurse -Filter '*.utoc' | Where-Object { $_.Name -match $Containers }) {
	$csv = Join-Path $Out ($utoc.BaseName + '.csv')
	Remove-Item $csv -Force -ErrorAction SilentlyContinue
	Wait-Slot $Parallel
	$p = Start-Process -FilePath (Join-Path $Engine 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe') -ArgumentList @("`"$project`"",
		'-run=IoStore', "-list=`"$($utoc.FullName)`"", "-csv=`"$csv`"", '-nullrhi', '-unattended', '-nosplash', '-nosound') -WindowStyle Hidden -PassThru
	$running += [pscustomobject]@{ Proc = $p; Csv = $csv; Name = $utoc.Name }
}
Wait-Slot 1
foreach ($r in $running) {
	$r.Proc.WaitForExit()
	if (Test-Path $r.Csv) { $csvs += $r.Csv } else { "no listing for $($r.Name) (exit $($r.Proc.ExitCode))" }
}
$py = Join-Path $Engine 'Engine\Binaries\ThirdParty\Python3\Win64\python.exe'
& $py -I (Join-Path $PSScriptRoot 'p5_containers.py') @csvs --json (Join-Path $Out 'containers.json')
"p5_containers exit $LASTEXITCODE"

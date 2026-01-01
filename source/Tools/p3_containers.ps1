# P3: lists the staged face texture containers (pakchunk10..) with the engine's IoStore commandlet and checks that each
# face texture index is one contiguous range (Tools/p3_containers.py). Usage: Tools\p3_containers.ps1 [-Stage <Wasm stage>]
param(
	[string]$Stage = (Join-Path $PSScriptRoot '..\Saved\Out\Wasm'),
	[string]$Out = (Join-Path $PSScriptRoot '..\Saved\P3\containers'),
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
foreach ($utoc in Get-ChildItem $Stage -Recurse -Filter 'pakchunk1?-*.utoc' | Where-Object { $_.Name -match '^pakchunk1\d-' }) {
	$csv = Join-Path $Out ($utoc.BaseName + '.csv')
	$p = Start-Process -FilePath (Join-Path $Engine 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe') -ArgumentList @("`"$project`"",
		'-run=IoStore', "-list=`"$($utoc.FullName)`"", "-csv=`"$csv`"", '-nullrhi', '-unattended', '-nosplash', '-nosound') -WindowStyle Hidden -PassThru -Wait
	if (Test-Path $csv) { $csvs += $csv } else { "no listing for $($utoc.Name) (exit $($p.ExitCode))" }
}
$py = Join-Path $Engine 'Engine\Binaries\ThirdParty\Python3\Win64\python.exe'
& $py -I (Join-Path $PSScriptRoot 'p3_containers.py') @csvs --json (Join-Path $Out 'containers.json')
"p3_containers exit $LASTEXITCODE"

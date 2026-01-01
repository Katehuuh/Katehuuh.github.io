# Records a published folder's start-up set from a cold visit of THAT build and checks it with a second one.
#  1. a visitor's page (the cover, the GPU check, the tier pick; a fresh Chrome profile) on the local throttled server, up to the
#     game's first view (UE_RUN MWH_VIEW_READY): the worker logs every block the visit read, in the order of first read;
#  2. web_publish.py startup writes that record into the folder's ondemand.json (a record that belongs to another build's files is
#     refused: the look round's list covered 220 of 355 blocks and its first view took 68 s instead of 52);
#  3. a second cold visit with the list on; web_publish.py startup --verify fails when the list misses more than 10 % of the blocks
#     that visit read before its first view.
# The recording visit's link speed does not matter for what it records (the order of first reads), but the check's visit is the
# measurement: -Net 50mbit is the reference link. Heavy: one browser run at a time (Tools\wait_game.ps1, the shared lock).
# Usage: Tools\record_startup.ps1 -Published <folder> [-Net 50mbit] [-Tag record_startup]
param(
	[Parameter(Mandatory = $true)][string]$Published,
	[string]$Net = '50mbit',
	[string]$Tag = 'record_startup',
	[string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE)
)
$ErrorActionPreference = 'Stop'
$Published = (Resolve-Path $Published).Path
$py = Join-Path $Engine 'Engine\Binaries\ThirdParty\Python3\Win64\python.exe'
$wp = Join-Path $PSScriptRoot 'web_publish.py'
$saved = (Resolve-Path (Join-Path $PSScriptRoot '..\Saved')).Path
foreach ($pass in @('1', '2')) {
	& (Join-Path $PSScriptRoot 'wait_game.ps1') | Out-Null
	& (Join-Path $PSScriptRoot 'run_web.ps1') -Stage $Published -Visitor -Query 'keep=0' -Cmds '' -Tag "${Tag}_$pass" -Net $Net `
		-StopOn 'UE_RUN MWH_VIEW_READY' -TimeoutS 600 | Select-Object -Last 3
	$log = Join-Path $saved "P2\${Tag}_$pass\console.log"
	if (-not (Test-Path $log)) { throw "no console log of pass $pass ($log)" }
	if ($pass -eq '1') {
		& $py -I $wp startup --published $Published --console $log
	}
	else {
		& $py -I $wp startup --published $Published --verify $log
	}
	if ($LASTEXITCODE -ne 0) { "record_startup: pass $pass failed"; exit $LASTEXITCODE }
}
"record_startup: $Published has its start-up set (checked against ${Tag}_2)"
exit 0

# Records a published folder's start-up set from a cold visit of THAT build and checks it with a second one.
#  1. a visitor's page (the cover, the GPU check, the tier pick; a fresh Chrome profile) on the local throttled server, up to the
#     game's first view (UE_RUN MWH_VIEW_READY): the worker logs every block the visit read, in the order of first read, and how many
#     of them came before the first picture (the start's character: UE_RUN MWH_EARLY_READY);
#  2. web_publish.py startup writes that record into the folder's ondemand.json (a record that belongs to another build's files is
#     refused: one such list covered 220 of 355 blocks and its first view took 68 s instead of 52), and start_pack.py makes the
#     start packs from the exact bytes of the same record and writes the shader archives again, hot shaders first (-NoPacks: not);
#  3. a second cold visit with the list on; web_publish.py startup --verify fails when the list misses more than 10 % of the blocks
#     that visit read before its first view.
# The recording visit's link speed does not matter for what it records (the order of first reads), but the check's visit is the
# measurement: -Net 50mbit is the reference link. Heavy: one browser run at a time (Tools\wait_game.ps1, the shared lock).
# Usage: Tools\record_startup.ps1 -Published <folder> [-Net 50mbit] [-Tag record_startup] [-NoPacks]
param(
	[Parameter(Mandatory = $true)][string]$Published,
	[string]$Net = '50mbit',
	[string]$Tag = 'record_startup',
	[switch]$NoPacks,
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
		# (the start's character comes before her models only with a file that belongs to this build: Web/DELIVERY.md 5b)
		if (-not (Select-String -Path $log -Pattern 'UE_RUN MWH_EARLY_READY' -Quiet)) {
			$why = Select-String -Path $log -Pattern 'UE_RUN MWH_EARLY .*' | Select-Object -Last 1 | ForEach-Object { $_.Matches[0].Value }
			Write-Warning "record_startup: the start's character did not come before the models ($why): is Content\MwhRig\early_ada.bin of this build in the stage (Docs/REPRODUCE.md, 12b)?"
		}
		& $py -I $wp startup --published $Published --console $log
		if ($LASTEXITCODE -eq 0 -and -not $NoPacks) {
			$dll = & (Join-Path $PSScriptRoot 'oodle_shim\build.ps1') -Engine $Engine | Select-Object -Last 1
			# (a build that reads a shader when it is made gets its shader archives written again, the start's shaders first)
			$own = @()
			if (Select-String -Path (Join-Path $PSScriptRoot '..\Config\Wasm\WasmEngine.ini') -Pattern '^r\.ShaderCodeLibrary\.PreloadShaderMaps=0' -Quiet) { $own += '--shaders-on-demand' }
			& $py -I (Join-Path $PSScriptRoot 'start_pack.py') --published $Published --console $log --oodle $dll @own
		}
	}
	else {
		& $py -I $wp startup --published $Published --verify $log
	}
	if ($LASTEXITCODE -ne 0) { "record_startup: pass $pass failed"; exit $LASTEXITCODE }
}
"record_startup: $Published has its start-up set (checked against ${Tag}_2)"
exit 0

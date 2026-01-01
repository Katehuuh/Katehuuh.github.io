# Gate P2 tests. Suites:
#   equal : the same scripted sculpt (four handle drags through the mouse drag code) natively (UnrealEditor -game, D3D12)
#           and on the web (desktop tier); the two committed vertex sets are compared (tolerance 1e-4 cm)
#   big   : a larger, clearly visible sculpt with front and 3/4 views, before / while dragging (handle held) / after
#   click : web only: a real mouse click on the Randomize button (the browser's pointer path)
# Shots: Saved\MwhP2\shots (native), Saved\P2\<tag>_web (web). Timings and memory: the UE_RUN MWH_EDIT / MWH_STATS lines.
# Usage: Tools\p2_test.ps1 [-Suite equal|big|click] [-Native] [-Web] [-Tag p2]   (both platforms when neither is given)
param([ValidateSet('equal', 'big', 'click')][string]$Suite = 'equal', [switch]$Native, [switch]$Web, [string]$Tag = '')
$ErrorActionPreference = 'Stop'
if (-not $Native -and -not $Web) { $Native = $true; $Web = $true }
if ($Tag -eq '') { $Tag = "p2$Suite" }
$tools = $PSScriptRoot
$saved = (Resolve-Path (Join-Path $tools '..\Saved')).Path

# Handles of the archetype face: 1 temple, 4 brow centre, 9 cheekbone, 13 nose, 17 chin, 20 jaw corner (drags are symmetric)
function Sequence([string]$P) {
	switch ($Suite) {
		'equal' {
			@("mwh.hud 0", "mwh.shot ${P}_before", "mwh.hud 1", "mwh.shot ${P}_before_hud", "mwh.checksum init",
			  "mwh.drag 13 0 -60 1", "mwh.drag 9 60 0 1", "mwh.drag 17 0 80 1", "mwh.drag 1 -40 -30 1",
			  "mwh.checksum after", "mwh.dump ${P}_after", "mwh.hud 0", "mwh.shot ${P}_after", "mwh.hud 1",
			  "mwh.shot ${P}_after_hud", "mwh.stats final", "mwh.done") -join ','
		}
		'big' {
			@("mwh.hud 0", "mwh.shot ${P}_big_before", "mwh.orbit 45 5 115", "mwh.shot ${P}_big_before_34", "mwh.orbit 90 0 115",
			  "mwh.hud 1", "mwh.drag 13 0 -250 1.5 ${P}_big_middrag", "mwh.drag 17 0 250 1.5", "mwh.drag 9 200 0 1.5",
			  "mwh.drag 20 200 0 1.5", "mwh.hud 0", "mwh.shot ${P}_big_after", "mwh.orbit 45 5 115", "mwh.shot ${P}_big_after_34",
			  "mwh.orbit 90 0 115", "mwh.hud 1", "mwh.shot ${P}_big_after_hud", "mwh.checksum big", "mwh.dump ${P}_big",
			  "mwh.stats big", "mwh.done") -join ','
		}
		'click' { "mwh.handles" }
	}
}

if ($Native -and $Suite -ne 'click') {
	& (Join-Path $tools 'run_native.ps1') -Tag "${Tag}_native" -Cmds ((Sequence 'native') + ',mwh.quit') -TimeoutS 600 |
		Select-String -Pattern 'READY|MWH_EDIT|CHECKSUM|MWH_STATS|MWH_DUMP|Error|Ensure|run_native'
}
if ($Web) {
	if ($Suite -eq 'click') {
		# Randomize sits at the bottom centre (left of two buttons): press it with the mouse, then read the state back
		& (Join-Path $tools 'run_web.ps1') -Tag "${Tag}_web" -Cmds (Sequence 'web') -TimeoutS 900 -RawInput (
			'1.5:move=851,1022;2:shot=web_click_hover;2.5:click=851,1022;9:exec=mwh.checksum clicked;9.3:exec=mwh.hud 0;' +
			'9.6:exec=mwh.shot web_click_after;10:exec=mwh.stats click;10.3:exec=mwh.done')
	}
	else {
		$dump = if ($Suite -eq 'big') { 'mwhp2/web_big.bin' } else { 'mwhp2/web_after.bin' }
		& (Join-Path $tools 'run_web.ps1') -Tag "${Tag}_web" -Cmds (Sequence 'web') -Pull @($dump) -TimeoutS 900
	}
}
$name = if ($Suite -eq 'big') { 'big' } else { 'after' }
$a = Join-Path $saved "MwhP2\native_$name.bin"
$b = Join-Path $saved "P2\${Tag}_web\web_$name.bin"
if ($Suite -ne 'click' -and (Test-Path $a) -and (Test-Path $b)) {
	$py = Join-Path $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE) 'Engine\Binaries\ThirdParty\Python3\Win64\python.exe'
	& $py -I (Join-Path $tools 'compare_dumps.py') $a $b --tol 1e-4 --json (Join-Path $saved "P2\${Tag}_compare.json")
	"compare exit $LASTEXITCODE"
}

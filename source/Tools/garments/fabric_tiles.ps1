# The Wardrobe's tiles again after the fabric changed (after fabric_assets.ps1, before the Chunks step): a tile is a picture of the garment, so an old one shows another colour than what is put on.
#   Tools\garments\fabric_tiles.ps1 -Jobs <garment_jobs.json> -Out <work folder> -Python <python with Pillow> [-Textures <the own garments' tex folder>] [-Steps garments,outfits,portraits,own] [-ImportOnly]
# garments: the 16 legacy garments; outfits: the legacy presets' outfits (60); portraits: the legacy presets' own
# tiles (head and collar, 67); own: our own garments' (not by default: only imported, from <Out>\own\tile_<garment>.png, and -Textures is needed; a full OwnGarments run with -Tiles does the same). Each step draws in the game, cuts the tiles into <Out>\<step> and imports them. -ImportOnly: the tiles are there already (made in another copy with the
# same fabric), nothing is drawn. Heavy: under the machine's lock. About 5 minutes a step when it draws, half a minute when it only imports.
param(
	[Parameter(Mandatory = $true)][string]$Jobs,
	[Parameter(Mandatory = $true)][string]$Out,
	[string]$Python = 'python',
	[string]$Textures = '',
	[string]$Steps = 'garments,outfits,portraits',
	[switch]$ImportOnly
)
$ErrorActionPreference = 'Continue'
$tools = Split-Path $PSScriptRoot
$project = Split-Path $tools
$shots = Join-Path $project 'Saved\MwhP2\shots'
$sheets = Join-Path $tools 'legacy_garment_sheets.py'
$legacy = 'Boots', 'Cargopants', 'CasualSneakers', 'Crewneckt', 'Flats', 'Flipflops', 'Hoodie', 'Jeans', 'Loafers', 'Oxfords', 'RunningShoes', 'Shirt', 'Shorts', 'Slacks', 'Sweater', 'Yogapants'
$bad = 0
function Get-Slashed($p) { $p.Replace('\', '/').TrimEnd('/') }
# (a script file, one command a line: the commands of a step are longer than a command line may be)
function Invoke-Shots($name, $lines, $more) {
	$plan = Join-Path $Out "$name.txt"
	[IO.File]::WriteAllLines($plan, [string[]]$lines)
	& "$tools\run_native.ps1" -Cmds "mwh.scriptfile $plan" -Tag "tiles_$name" -TimeoutS 2400 -ExtraArgs $more | Select-String 'TIMEOUT|Fatal|run_native done' | ForEach-Object { "$_" }
}
function Test-Step($what) { if ($LASTEXITCODE -ne 0) { "fabric_tiles: $what exit $LASTEXITCODE"; $script:bad++ } }
New-Item -ItemType Directory -Force $Out | Out-Null
foreach ($step in $Steps -split ',') {
	$dir = Join-Path $Out $step
	$t0 = Get-Date
	switch ($step) {
		'garments' {
			if (-not $ImportOnly) {
				Invoke-Shots $step ((& $Python -I $sheets tiles @legacy) -split ',') ''
				& $Python -I $sheets croptiles $shots $dir @legacy; Test-Step 'croptiles'
			}
			& "$tools\wardrobe_data.ps1" -Mode LegacyGarmentTiles -Args "-Tiles=$(Get-Slashed $dir)" | Select-Object -Last 1; Test-Step 'LegacyGarmentTiles'
		}
		'outfits' {
			$cutter = Join-Path $PSScriptRoot 'preset_outfit_tiles.py'
			if (-not $ImportOnly) {
				$list = Join-Path $Out 'outfits_commands.txt'
				& $Python -I $cutter commands $Jobs $list; Test-Step 'commands'
				Invoke-Shots $step (Get-Content $list) '-UseFixedTimeStep -FPS=60'
				& $Python -I $cutter crop $shots $Jobs $dir; Test-Step 'crop'
			}
			& "$tools\wardrobe_data.ps1" -Mode PresetOutfits -Args "-Jobs=$(Get-Slashed $Jobs) -Tiles=$(Get-Slashed $dir)" | Select-Object -Last 1; Test-Step 'PresetOutfits'
		}
		'own' {
			if (-not $Textures) { 'fabric_tiles: own needs -Textures'; $bad++; continue }
			$designs = Join-Path $PSScriptRoot 'own_garments.json'
			& "$tools\wardrobe_data.ps1" -Mode OwnGarments -Args "-LookOnly=1 -Garments=$(Get-Slashed $designs) -Textures=$(Get-Slashed $Textures) -Tiles=$(Get-Slashed $dir)" | Select-Object -Last 1; Test-Step 'OwnGarments'
		}
		'portraits' {
			$cutter = Join-Path $tools 'legacy_tiles.py'
			if (-not $ImportOnly) {
				$names = Join-Path $Out 'portraits_names.txt'
				& $Python -I $cutter names (Join-Path $project 'Content') $names; Test-Step 'names'
				Invoke-Shots $step ((& $Python -I $cutter commands $names) -split ',') ''
				& $Python -I $cutter crop $shots $dir $names; Test-Step 'crop'
			}
			& "$tools\creator_data.ps1" -Mode LegacyTiles -Args "-Tiles=$(Get-Slashed $dir)" | Select-Object -Last 1; Test-Step 'LegacyTiles'
		}
		default { "fabric_tiles: no step $step"; $bad++ }
	}
	"fabric_tiles: $step, $([int]((Get-Date) - $t0).TotalSeconds) s"
}
"fabric_tiles: done, $bad errors"
exit $bad

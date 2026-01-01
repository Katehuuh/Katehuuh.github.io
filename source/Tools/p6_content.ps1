# P6 content, made headless in editor commandlets (no window, muted), in order:
#  1. the Creator's preview clips (MwhAnimData -Mode=Copy: face clips, body clips, the clip library, the body archetype DNA)
#  2. the lighting environments: make_environments.py scan (the rect lights' source textures), MwhAnimData -Mode=TextureStats
#     (their mean linear colour), make_environments.py build (the streamed levels and the empty persistent level)
#  3. the chunk labels (MwhAnimData -Mode=Chunks: clips chunk 7, environments chunk 8)
# Each step waits for no game running and enough free memory first. Reports: Saved\P6.
# Usage: Tools\p6_content.ps1 [-SkipAnim] [-SkipEnv] [-SkipChunks]
param([switch]$SkipAnim, [switch]$SkipEnv, [switch]$SkipChunks)
$ErrorActionPreference = 'Stop'
$saved = (Resolve-Path (Join-Path $PSScriptRoot '..\Saved')).Path
$p6 = Join-Path $saved 'P6'
New-Item -ItemType Directory -Force $p6 | Out-Null

function Gate {
	& (Join-Path $PSScriptRoot 'wait_game.ps1') | Out-Null
	& (Join-Path $PSScriptRoot 'wait_mem.ps1') -MinGB 12 -TimeoutS 28800 | Out-Null
	if ($LASTEXITCODE -ne 0) { throw 'not enough free memory: stopped' }
}

if (-not $SkipAnim) {
	& (Join-Path $PSScriptRoot 'anim_data.ps1') -Mode Copy
	# 2: clips reference assets outside the game's folder (reported); 1: errors
	if ($LASTEXITCODE -eq 1 -or $LASTEXITCODE -gt 2) { throw "anim Copy exit $LASTEXITCODE" }
}
if (-not $SkipEnv) {
	$scan = Join-Path $p6 'env_scan.json'
	$stats = Join-Path $p6 'anim_texturestats.json'
	$build = Join-Path $p6 'env_build.json'
	Gate
	& (Join-Path $PSScriptRoot 'run_editor_cmd.ps1') -Script (Join-Path $PSScriptRoot 'editor\make_environments.py') -ScriptArgs "scan|$scan" -Name env_scan
	if (-not (Test-Path $scan)) { throw 'environment scan wrote no report' }
	$textures = @((Get-Content $scan -Raw | ConvertFrom-Json).scan.PSObject.Properties | ForEach-Object { $_.Value } |
		ForEach-Object { $_.texture } | Where-Object { $_ } | Sort-Object -Unique)
	"rect light textures: $($textures -join ', ')"
	if ($textures.Count -gt 0) {
		& (Join-Path $PSScriptRoot 'anim_data.ps1') -Mode TextureStats -Args "-Textures=$($textures -join ';') -Report=$stats"
		if ($LASTEXITCODE -ne 0) { throw "TextureStats exit $LASTEXITCODE" }
	}
	Gate
	& (Join-Path $PSScriptRoot 'run_editor_cmd.ps1') -Script (Join-Path $PSScriptRoot 'editor\make_environments.py') -ScriptArgs "build|$stats|$build" -Name env_build
	if (-not (Test-Path $build)) { throw 'environment build wrote no report' }
}
if (-not $SkipChunks) {
	& (Join-Path $PSScriptRoot 'anim_data.ps1') -Mode Chunks
	if ($LASTEXITCODE -ne 0) { throw "Chunks exit $LASTEXITCODE" }
}
'p6_content done'

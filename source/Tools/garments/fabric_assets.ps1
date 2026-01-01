# The fabric of every garment made again in this copy's Content (the assets are not in git): the weave our own garments share, the legacy garments' materials and
# textures (-Mode=LegacyLook), then our own garments' materials and textures (-Mode=OwnGarments -LookOnly=1: their meshes stay as they are). 2 to 4 minutes; heavy: under the machine's lock.
#   Tools\garments\fabric_assets.ps1 -Textures <folder of our garments' .png maps> -Jobs <garment_jobs.json> -BodyDumps <folder of the bt_<type>_body_*.bin files> -Python <python with numpy, numba, Pillow>
# -Textures is the "tex" folder the garments' texture scripts write (Docs/REPRODUCE.md): a garment whose maps are not there stops it with an error. After a full OwnGarments run only -SkipOwn is left to do.
param(
	[Parameter(Mandatory = $true)][string]$Textures,
	[Parameter(Mandatory = $true)][string]$Jobs,
	[string]$BodyDumps = '',
	[string]$Python = 'python',
	[string]$Only = '',        # these of our garments alone (names, commas)
	[switch]$SkipOwn           # the legacy garments alone
)
$ErrorActionPreference = 'Continue'
$tools = Split-Path $PSScriptRoot
$slash = { param($p) $p.Replace('\', '/').TrimEnd('/') }
& "$tools\wardrobe_data.ps1" -Mode LegacyLook -Args "-Jobs=$(& $slash $Jobs) -Sizes=1"
if ($LASTEXITCODE -ne 0) { "fabric_assets: LegacyLook exit $LASTEXITCODE"; exit 2 }
if (-not $SkipOwn) {
	& $Python (Join-Path $PSScriptRoot 'own_garments_textures.py') --weave $Textures
	if ($LASTEXITCODE -ne 0) { "fabric_assets: own_garments_textures.py exit $LASTEXITCODE"; exit 1 }
	$own = "-LookOnly=1 -Garments=$(& $slash "$PSScriptRoot\own_garments.json") -Textures=$(& $slash $Textures)"
	if ($BodyDumps) { $own += " -BodyDumps=$(& $slash $BodyDumps)" }
	if ($Only) { $own += " -Only=$Only" }
	& "$tools\wardrobe_data.ps1" -Mode OwnGarments -Args $own
	if ($LASTEXITCODE -ne 0) { "fabric_assets: OwnGarments exit $LASTEXITCODE"; exit 3 }
}
'fabric_assets: done'
exit 0

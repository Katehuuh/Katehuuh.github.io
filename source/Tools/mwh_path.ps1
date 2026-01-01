# A machine path for the tools: the environment variable of that name, else the same key in Tools/local_paths.json (beside this
# file, not in git: {"MWH_ENGINE": "<engine root>", ...}), else an error naming what to set. Nothing machine-specific is in git.
#   MWH_ENGINE           the engine's root folder (UE 5.9: Engine/ below it)
#   MWH_EMSDK            emsdk 6.0.10 (the web build)
#   MWH_WEB_PYTHON       a Python with the engine's web harness requirements (Engine/Platforms/Wasm/Build/Tools/web)
#   MWH_LOOK_PYTHON      a Python with numpy and Pillow (sheets, metrics)
#   MWH_RIG_PYTHON       a Python with numpy (the rig model checks)
#   MWH_PARITY_CAPTURES  the real Creator's capture folder (S*/<Character>_2k/...: Docs/PARITY_SKIN.md)
#   MWH_PARITY_CAPTURES_SIM  (optional) the Creator's captures with its hair simulation running (same layout; default
#                        editor_sim beside MWH_PARITY_CAPTURES: Docs/H1_HAIR_INTEGRATION.md)
#   MWH_TMP              a temporary folder for the browser runs (Chrome profiles)
#   PROBE_CHROME         chrome.exe
#   MWH_CLOUD_RIGS       the Creator's cloud rigs of the presets (<Preset>/face_applied.dna), for checks of the rig
#   MWH_LEGACY_SOURCE    the legacy presets' Bridge downloads (<Name>/<Name>.dna, MigrationInfo.json), for checks of the import
#   MWH_EXCLUDE_CHARACTERS (Tools/legacy_garment_jobs.py) not a path: a regex naming characters of your own in the legacy catalogue, kept out of every list
#   MWH_TONGUE_DATA      (Tools/webcam/tongue, the tongue network's training) the folder with c8/tongue (photos, labels, networks), c7tongue and c6webcam
#   MWH_TONGUE_CACHE     (optional, the same) a folder on a fast disk for 6 GB of its pictures
#   MWH_COMFYUI          (optional, the same: gen.py) a ComfyUI with Z-Image-Turbo and its text encoder
#   MWH_STAGING, MWH_DRYRUN  (staging a release) its work folder, and a scratch folder for a dry run of it
# Usage (in a param default): [string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE)
# Python: Tools/mwh_path.py (the same lookup)
param([Parameter(Mandatory = $true)][string]$Name, [switch]$Optional)
$v = [Environment]::GetEnvironmentVariable($Name)
if (-not $v) {
	$local = Join-Path $PSScriptRoot 'local_paths.json'
	if (Test-Path $local) {
		$j = Get-Content $local -Raw | ConvertFrom-Json
		if ($j.PSObject.Properties.Name -contains $Name) { $v = [string]$j.$Name }
	}
}
if (-not $v -and -not $Optional) { throw "set $Name (an environment variable, or a key in Tools/local_paths.json): see Tools/mwh_path.ps1" }
$v

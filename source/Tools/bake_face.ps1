# Prepares the live face content headless (MwhEditor's MwhBakeFace commandlet): copies the archetype face mesh and its
# skeleton into /Game/MetaWebHuman/Face, sets its materials (Tools/editor/face_materials.json), bakes the DNA vertex ->
# render vertex map (DA_MwhFaceMap) and checks that nothing references plugin content. Rerun it whenever the mesh, its
# materials or the engine's MetaHuman content change; the report lands in Saved/P2/bake_face.json.
# Usage: Tools\bake_face.ps1 [-Engine <UE root>] [-Args "<more commandlet arguments, e.g. -Materials=<file>>"]
param(
	[string]$Engine = $(& (Join-Path $PSScriptRoot 'mwh_path.ps1') MWH_ENGINE),
	[string]$Args = ''
)
$ErrorActionPreference = 'Stop'
foreach ($n in 'UE-LocalDataCachePath', 'UE-ZenDataPath') {
	$v = [Environment]::GetEnvironmentVariable($n, 'User')
	if ($v) { [Environment]::SetEnvironmentVariable($n, $v, 'Process') }
}
$project = (Resolve-Path (Join-Path $PSScriptRoot '..\MetaWebHuman.uproject')).Path
$saved = Join-Path (Split-Path $project) 'Saved'
New-Item -ItemType Directory -Force (Join-Path $saved 'P2') | Out-Null
$stamp = Get-Date -Format 'yyyyMMdd_HHmmss'
$out = Join-Path $saved "Logs\bake_face_$stamp.stdout.txt"
$argList = @("`"$project`"", '-run=MwhBakeFace', '-nullrhi', '-unattended', '-nosplash', '-nosound', '-NoMetaHumanAccountPortalLoginFallback',
	"-log=MetaWebHuman_bake_face_$stamp.log", '-stdout', '-FullStdOutLogOutput')
if ($Args -ne '') { $argList += $Args.Split(' ', [StringSplitOptions]::RemoveEmptyEntries) }
$p = Start-Process -FilePath (Join-Path $Engine 'Engine\Binaries\Win64\UnrealEditor-Cmd.exe') -ArgumentList $argList -WindowStyle Hidden `
	-PassThru -RedirectStandardOutput $out -RedirectStandardError "$out.err"
$p.WaitForExit()
Get-Content $out | Select-String -Pattern 'MWH bake|Error: |error:' | Select-Object -Last 40 | ForEach-Object { $_.Line.Substring(0, [Math]::Min(400, $_.Line.Length)) }
"bake_face exit $($p.ExitCode) (stdout: $out, report: $(Join-Path $saved 'P2\bake_face.json'))"
exit $p.ExitCode

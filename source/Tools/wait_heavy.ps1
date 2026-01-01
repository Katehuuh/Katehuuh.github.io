# Waits until this project's job would be the only heavy Unreal job on the machine: no Unreal editor, game, commandlet,
# cook, pak, build tool or linker of another project (or of no project) is running. A process counts as this project's when
# its command line names this project's folder. Never touches the other processes. There is no free-memory threshold: the
# machine's other apps are compressed by Windows, so a large job starts fine with little memory free; one heavy job at a
# time is the rule. Usage: Tools\wait_heavy.ps1 [-TimeoutS 28800] [-PollS 30]; exit 1 on timeout.
# MWH_HEAVY_IGNORE_PIDS (comma separated): other projects' Unreal processes the machine's coordinator allows alongside (an
# interactive editor session of a person's, a -nullrhi download commandlet); they are not waited for, every other one is.
# MWH_HEAVY_IGNORE_PROJECTS (comma separated .uproject names, e.g. "MwhBake,MwhMyMetaHumans"): the same by project, for such
# a session whose processes come and go (a commandlet its runner restarts gets a new process id).
param([int]$TimeoutS = 28800, [int]$PollS = 5, [string]$Project = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path)
$ignore = @(("$env:MWH_HEAVY_IGNORE_PIDS" -split ',') | Where-Object { $_.Trim() } | ForEach-Object { [int]$_ })
$ignoreProjects = @(("$env:MWH_HEAVY_IGNORE_PROJECTS" -split ',') | ForEach-Object { $_.Trim() } | Where-Object { $_ } |
	ForEach-Object { "\\$([regex]::Escape($_))\.uproject" })
function Ignored($Process) {
	if ($ignore -contains [int]$Process.ProcessId) { return $true }
	foreach ($p in $ignoreProjects) { if ($Process.CommandLine -match $p) { return $true } }
	return $false
}
$deadline = (Get-Date).AddSeconds($TimeoutS)
$heavy = '^(UnrealEditor|UnrealEditor-Cmd|UnrealGame|UnrealPak|UnrealBuildTool|ShaderCompileWorker|link|lld-link|wasm-ld|cl|clang|clang\+\+|clang-cl)(\.exe)?$'
function Others {
	Get-CimInstance Win32_Process | Where-Object {
		($_.Name -replace '\.exe$', '') -match $heavy -or ($_.Name -eq 'dotnet.exe' -and $_.CommandLine -match 'UnrealBuildTool|AutomationTool')
	} | Where-Object {
		# (this project's own jobs; the shader workers of an editor follow their editor)
		-not ($_.CommandLine -and $_.CommandLine.IndexOf($Project, [StringComparison]::OrdinalIgnoreCase) -ge 0) -and $_.Name -ne 'ShaderCompileWorker.exe' -and
		-not (Ignored $_)
	}
}
while ($true) {
	$o = @(Others)
	if ($o.Count -eq 0) { 'no other heavy Unreal job'; exit 0 }
	if ((Get-Date) -gt $deadline) { "TIMEOUT: still running: $(($o | ForEach-Object { "$($_.Name)($($_.ProcessId))" }) -join ', ')"; exit 1 }
	Start-Sleep -Seconds $PollS
}

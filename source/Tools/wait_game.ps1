# Waits while a Steam or Epic library game runs (an exe under steamapps\common or under Epic Games, not counting the Epic
# launcher and Epic Online Services), so GPU work (browser renders, native runs, editor launches, cooks) never competes with
# a game being played. Never touches the game. Usage: Tools\wait_game.ps1 [-TimeoutS 21600]; exit 1 on timeout.
param([int]$TimeoutS = 21600)
$deadline = (Get-Date).AddSeconds($TimeoutS)
function Games {
	Get-Process | Where-Object {
		$_.Path -and ($_.Path -match '\\steamapps\\common\\' -or $_.Path -match '\\Epic Games\\') -and
		$_.Path -notmatch '\\Epic Online Services\\' -and $_.Path -notmatch '\\Epic Games\\Launcher\\'
	}
}
while ($true) {
	$g = @(Games)
	if ($g.Count -eq 0) { 'no game running'; exit 0 }
	if ((Get-Date) -gt $deadline) { "TIMEOUT: still running: $(($g | Select-Object -ExpandProperty Name -Unique) -join ', ')"; exit 1 }
	Start-Sleep -Seconds 30
}

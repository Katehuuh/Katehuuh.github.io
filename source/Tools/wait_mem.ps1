# Waits until the machine has at least -MinGB of free physical memory (other long jobs share it), then returns.
# Usage: Tools\wait_mem.ps1 [-MinGB 12] [-TimeoutS 3600]
param([double]$MinGB = 12, [int]$TimeoutS = 3600)
$deadline = (Get-Date).AddSeconds($TimeoutS)
while ($true) {
	$free = (Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1MB
	if ($free -ge $MinGB) { "free {0:N1} GB" -f $free; exit 0 }
	if ((Get-Date) -gt $deadline) { "TIMEOUT: free {0:N1} GB < {1} GB" -f $free, $MinGB; exit 1 }
	Start-Sleep -Seconds 15
}

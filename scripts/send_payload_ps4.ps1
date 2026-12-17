# PowerShell 1-Click PS4 11.02 BinLoader Sender (Port 9090)
param(
    [string]$Ps4Ip = "192.168.1.50",
    [int]$BinPort = 9090,
    [string]$PayloadPath = ".\kbm_auto_diag.bin"
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path $PayloadPath)) {
    Write-Error "kbm_auto_diag.bin not found! Build it via GitHub Actions first."
    exit 1
}

Write-Host "Sending $PayloadPath to PS4 11.02 ($($Ps4Ip):$BinPort)..." -ForegroundColor Cyan
$bytes = [System.IO.File]::ReadAllBytes((Resolve-Path $PayloadPath))
$client = New-Object System.Net.Sockets.TcpClient
$client.Connect($Ps4Ip, $BinPort)
$stream = $client.GetStream()
$stream.Write($bytes, 0, $bytes.Length)
$stream.Flush()
$stream.Close()
$client.Close()

Write-Host "Done! kbm_auto_diag.bin will wait 180s (3 min) then run all 11 sweeps." -ForegroundColor Green
Write-Host "Output report path on PS4: /data/kbm_diag/diag_report.ini" -ForegroundColor Yellow

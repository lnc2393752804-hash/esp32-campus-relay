<#
.SYNOPSIS
Capture ESP32 serial log (UTF-8) with optional RTS hard reset and filter.

.EXAMPLE
powershell -ExecutionPolicy Bypass -File scripts/capture_serial.ps1 -Port COM10 -Reset -Seconds 45 -OutFile serial_boot.log -Filter 'campus_relay|web_status|netmon'
#>
param(
    [string]$Port = "COM10",
    [int]$Baud = 115200,
    [int]$Seconds = 60,
    [string]$OutFile = "serial_capture.log",
    [switch]$Reset,
    [string]$Filter = ""
)

$ErrorActionPreference = "Stop"
$sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, None, 8, One
$sp.Encoding = [System.Text.Encoding]::UTF8
$sp.ReadTimeout = 300
$lines = New-Object System.Collections.Generic.List[string]

try {
    $sp.Open()
    # USB-serial bridges may still flush stale bytes after open; wait briefly
    # and discard twice so the first captured line is complete.
    Start-Sleep -Milliseconds 150
    $sp.DiscardInBuffer()
    if ($Reset) {
        # Toggle RTS to pulse the reset button without closing the port,
        # so boot logs from t=0 are captured.
        $sp.DtrEnable = $false
        $sp.RtsEnable = $true
        Start-Sleep -Milliseconds 150
        $sp.RtsEnable = $false
        $sp.DiscardInBuffer()
    }
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    while ($sw.Elapsed.TotalSeconds -lt $Seconds) {
        try {
            $lines.Add($sp.ReadLine().TrimEnd())
        } catch [System.TimeoutException] {
        }
    }
} finally {
    if ($sp.IsOpen) { $sp.Close() }
}

$lines | Set-Content -Path $OutFile -Encoding UTF8
Write-Output ("captured {0} lines -> {1}" -f $lines.Count, $OutFile)
if ($Filter -ne "") {
    $lines | Where-Object { $_ -match $Filter } | Select-Object -First 80
}

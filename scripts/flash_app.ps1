<#
.SYNOPSIS
Flash only the app partition (0x10000) of the ESP32-S3, preserving NVS.

.DESCRIPTION
NVS keeps the STA MAC rotation sequence (relay/mac_seq) and any stored settings.
Build first:  cd firmware; pio run -e esp32s3_idf
Then run:     powershell -ExecutionPolicy Bypass -File scripts/flash_app.ps1 -Port COM10
#>
param(
    [string]$Port = "COM10",
    [string]$Firmware = "firmware/.pio/build/esp32s3_idf/firmware.bin",
    [int]$Baud = 460800,
    [string]$Offset = "0x10000"
)

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not [System.IO.Path]::IsPathRooted($Firmware)) {
    $Firmware = Join-Path $repoRoot $Firmware
}
if (-not (Test-Path $Firmware)) {
    throw "Firmware not found: $Firmware. Build first: cd firmware; pio run -e esp32s3_idf"
}

$pioHome = if ($env:PLATFORMIO_CORE_DIR) { $env:PLATFORMIO_CORE_DIR } else { Join-Path $env:USERPROFILE ".platformio" }
$esptool = Join-Path $pioHome "packages\tool-esptoolpy\esptool.py"
if (-not (Test-Path $esptool)) {
    throw "esptool.py not found under $pioHome. Run 'pio run' once to install PlatformIO packages."
}
$python = Join-Path $pioHome "penv\Scripts\python.exe"
if (-not (Test-Path $python)) { $python = "python" }

& $python $esptool --chip esp32s3 -p $Port -b $Baud write_flash $Offset $Firmware
if ($LASTEXITCODE -ne 0) { throw "esptool failed with exit code $LASTEXITCODE" }

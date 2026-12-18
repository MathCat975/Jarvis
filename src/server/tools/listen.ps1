# Receives recordings from the ESP32 (record_to_pc sketch), saves them as WAV
# files in a "recordings" folder next to this script, and plays them on the PC.
#
# Usage:   .\listen.ps1            (press BOOT on the ESP32, or Enter here, to record)
#          .\listen.ps1 -Port COM6 (if the ESP32 is on another port)
# Stop with Ctrl+C. Close the Arduino IDE first: only one program can use the port.

param(
    [string]$Port = 'COM5',
    [switch]$Once,      # stop after one recording
    [switch]$Trigger    # ask the ESP32 to record immediately
)

$ErrorActionPreference = 'Stop'
$outDir = Join-Path $PSScriptRoot 'recordings'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

function Write-Wav([string]$path, [byte[]]$pcm, [int]$rate) {
    $fs = [System.IO.File]::Create($path)
    $w = New-Object System.IO.BinaryWriter($fs)
    $w.Write([Text.Encoding]::ASCII.GetBytes('RIFF')); $w.Write([int](36 + $pcm.Length))
    $w.Write([Text.Encoding]::ASCII.GetBytes('WAVE'))
    $w.Write([Text.Encoding]::ASCII.GetBytes('fmt ')); $w.Write([int]16)
    $w.Write([int16]1); $w.Write([int16]1)               # PCM, mono
    $w.Write([int]$rate); $w.Write([int]($rate * 2))     # sample rate, bytes/s
    $w.Write([int16]2); $w.Write([int16]16)              # block align, 16-bit
    $w.Write([Text.Encoding]::ASCII.GetBytes('data')); $w.Write([int]$pcm.Length)
    $w.Write($pcm)
    $w.Close()
}

$sp = New-Object System.IO.Ports.SerialPort $Port, 921600, 'None', 8, 'One'
$sp.DtrEnable = $false; $sp.RtsEnable = $false      # don't reset the ESP32
$sp.NewLine = "`n"
$sp.ReadTimeout = 200
$sp.ReadBufferSize = 262144
try { $sp.Open() } catch {
    Write-Host "Can't open $Port. Close the Arduino IDE (and its Serial Monitor) and try again." -ForegroundColor Red
    exit 1
}

Write-Host "Listening on $Port. Press BOOT on the ESP32 (or Enter here) to record. Ctrl+C to quit." -ForegroundColor Cyan
if ($Trigger) { $sp.Write('r') }

$count = 0
try {
    while ($true) {
        if (-not $Once -and [Console]::KeyAvailable) {
            $k = [Console]::ReadKey($true)
            if ($k.Key -eq 'Enter') { $sp.Write('r') }
        }
        try { $line = $sp.ReadLine().Trim() } catch [TimeoutException] { continue }
        if (-not $line) { continue }

        if ($line -match '^AUDIO (\d+) (\d+)$') {
            $n = [int]$Matches[1]; $rate = [int]$Matches[2]
            $bytes = New-Object byte[] ($n * 2)
            $got = 0; $deadline = (Get-Date).AddSeconds(10)
            while ($got -lt $bytes.Length -and (Get-Date) -lt $deadline) {
                try { $got += $sp.Read($bytes, $got, $bytes.Length - $got) } catch [TimeoutException] { }
            }
            if ($got -lt $bytes.Length) { Write-Host "Transfer incomplete ($got of $($bytes.Length) bytes)." -ForegroundColor Red; continue }

            $count++
            $file = Join-Path $outDir ("rec_{0:yyyyMMdd_HHmmss}.wav" -f (Get-Date))
            Write-Wav $file $bytes $rate
            Write-Host "Saved $file - playing..." -ForegroundColor Green
            (New-Object System.Media.SoundPlayer $file).PlaySync()
            if ($Once) { break }
        }
        elseif ($line -ne 'END') {
            Write-Host "ESP32: $line"
        }
    }
}
finally {
    $sp.Close()
}

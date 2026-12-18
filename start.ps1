# Starts Jarvis (settings page + MQTT voice link + Whisper): .\start.ps1
# First run creates src\server\.venv and installs the Python packages.
# Extra arguments go to the server, e.g. .\start.ps1 --port 9000 --no-browser --no-voice

$ErrorActionPreference = 'Stop'
$server = Join-Path $PSScriptRoot 'src\server'
$venvPython = Join-Path $server '.venv\Scripts\python.exe'
$requirements = Join-Path $server 'requirements.txt'
$gpuRequirements = Join-Path $server 'requirements-gpu.txt'
$stamp = Join-Path $server '.venv\.requirements-installed'
$hasNvidia = [bool](Get-Command nvidia-smi -ErrorAction SilentlyContinue)

if (-not (Test-Path $venvPython)) {
    Write-Host 'Creating the Python environment (first run)...' -ForegroundColor Cyan
    if (Get-Command py -ErrorAction SilentlyContinue) { py -3 -m venv (Join-Path $server '.venv') }
    else { python -m venv (Join-Path $server '.venv') }
}

# Reinstall packages when requirements.txt changed since the last install
$newest = @((Get-Item $requirements).LastWriteTime, (Get-Item $gpuRequirements).LastWriteTime) | Sort-Object | Select-Object -Last 1
if (-not (Test-Path $stamp) -or $newest -gt (Get-Item $stamp).LastWriteTime) {
    Write-Host 'Installing Python packages (the first time this downloads a few hundred MB)...' -ForegroundColor Cyan
    & $venvPython -m pip install --disable-pip-version-check -q -r $requirements
    if ($LASTEXITCODE -ne 0) { throw 'pip install failed' }
    if ($hasNvidia) {
        Write-Host 'NVIDIA GPU found: installing the CUDA libraries for Whisper...' -ForegroundColor Cyan
        & $venvPython -m pip install --disable-pip-version-check -q -r $gpuRequirements
        if ($LASTEXITCODE -ne 0) { Write-Host 'GPU libraries failed to install: Whisper will use the CPU.' -ForegroundColor Yellow }
    }
    New-Item -ItemType File -Force $stamp | Out-Null
}

Push-Location $server
try { & $venvPython -m jarvis @args }
finally { Pop-Location }
exit $LASTEXITCODE

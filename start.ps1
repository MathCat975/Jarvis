# Starts the Jarvis settings page: .\start.ps1
# First run creates src\server\.venv and installs the Python packages.
# Extra arguments go to the server, e.g. .\start.ps1 --port 9000 --no-browser

$ErrorActionPreference = 'Stop'
$server = Join-Path $PSScriptRoot 'src\server'
$venvPython = Join-Path $server '.venv\Scripts\python.exe'
$requirements = Join-Path $server 'requirements.txt'
$stamp = Join-Path $server '.venv\.requirements-installed'

if (-not (Test-Path $venvPython)) {
    Write-Host 'Creating the Python environment (first run)...' -ForegroundColor Cyan
    if (Get-Command py -ErrorAction SilentlyContinue) { py -3 -m venv (Join-Path $server '.venv') }
    else { python -m venv (Join-Path $server '.venv') }
}

# Reinstall packages when requirements.txt changed since the last install
if (-not (Test-Path $stamp) -or (Get-Item $requirements).LastWriteTime -gt (Get-Item $stamp).LastWriteTime) {
    Write-Host 'Installing Python packages...' -ForegroundColor Cyan
    & $venvPython -m pip install --disable-pip-version-check -q -r $requirements
    if ($LASTEXITCODE -ne 0) { throw 'pip install failed' }
    New-Item -ItemType File -Force $stamp | Out-Null
}

Push-Location $server
try { & $venvPython -m jarvis @args }
finally { Pop-Location }

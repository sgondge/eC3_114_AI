# Install the eCook3 auto-test watcher: starts at every Windows log-on (Startup folder, no admin rights needed)
# and starts now. It runs the QA cycle whenever project/AP, project/IAP, utilities or qa/sim change.
#
#   powershell -ExecutionPolicy Bypass -File qa\autotest\install_autotest.ps1
#
# Remove with uninstall_autotest.ps1. Results: qa\data\autotest\summary.html
$ErrorActionPreference = 'Stop'
$here   = Split-Path -Parent $MyInvocation.MyCommand.Path
$qa     = Split-Path -Parent $here
$script = Join-Path $here 'autotest.py'

# --- Python (3.11+, the one fwqa already uses)
$py = $null
foreach ($cand in @('py', 'python')) {
    if (Get-Command $cand -ErrorAction SilentlyContinue) {
        $exe = & $cand -c "import sys; print(sys.executable if sys.version_info >= (3, 11) else '')" 2>$null
        if ($LASTEXITCODE -eq 0 -and $exe) { $py = $exe.Trim(); break }
    }
}
if (-not $py) { throw 'Python 3.11 or newer was not found (py / python). Install it from python.org and run this again.' }
$pyw = Join-Path (Split-Path -Parent $py) 'pythonw.exe'
if (-not (Test-Path $pyw)) { $pyw = $py }
Write-Host "Python:  $py"

# --- fwqa dependency
& $py -c "import pytest" 2>$null
if ($LASTEXITCODE -ne 0) {
    Write-Host 'Installing pytest for fwqa ...'
    & $py -m pip install --user pytest
}

# --- WSL (simulation); optional: without it the cycle runs fwqa only and says the simulation was skipped
$wsl = Get-Command wsl.exe -ErrorAction SilentlyContinue
$distros = @()
if ($wsl) {
    $raw = & wsl.exe -l -q 2>$null
    $distros = @($raw | ForEach-Object { ($_ -replace "`0", '').Trim() } | Where-Object { $_ })
}
if ($distros.Count -gt 0) {
    Write-Host "WSL:     $($distros -join ', ')  (simulation runs in '$($distros[0])'; set wsl_distro in autotest.json to change)"
    $repoWsl = '/mnt/' + $qa.Substring(0, 1).ToLower() + ($qa.Substring(2) -replace '\\', '/') -replace '/qa$', ''
    & wsl.exe -e bash -lc "command -v gcc >/dev/null && echo 'int main(void){return 0;}' | gcc -m32 -x c - -o /tmp/.m32 2>/dev/null" 2>$null
    if ($LASTEXITCODE -ne 0) {
        Write-Host ''
        Write-Host 'WSL is not set up for the simulation yet. Once, in a WSL terminal:' -ForegroundColor Yellow
        Write-Host "    cd '$repoWsl' && bash qa/setup_wsl.sh" -ForegroundColor Yellow
        Write-Host '(until then each cycle runs fwqa and reports the simulation as skipped)'
        Write-Host ''
    }
} else {
    Write-Host 'WSL:     not installed - cycles run fwqa only. To add the simulation: wsl --install -d Ubuntu-22.04,' -ForegroundColor Yellow
    Write-Host '         then in Ubuntu: cd /mnt/c/... /eC3_114_AI && bash qa/setup_wsl.sh' -ForegroundColor Yellow
}

# --- Startup shortcut
$startup = [Environment]::GetFolderPath('Startup')
$lnk = Join-Path $startup 'eCook3 auto-test.lnk'
$sh = New-Object -ComObject WScript.Shell
$s = $sh.CreateShortcut($lnk)
$s.TargetPath = $pyw
$s.Arguments = '"' + $script + '"'
$s.WorkingDirectory = $qa
$s.WindowStyle = 7
$s.Description = 'eCook3 firmware auto-test watcher (qa\autotest)'
$s.Save()
Write-Host "Startup: $lnk"

# --- start now (a second instance exits by itself, so this is safe to repeat)
Start-Process -FilePath $pyw -ArgumentList ('"' + $script + '"') -WorkingDirectory $qa -WindowStyle Hidden
Start-Sleep -Seconds 3
& $py $script --status
Write-Host ''
Write-Host 'Running. The first cycle (baseline) starts now; a full simulation run can take 5-15 minutes.'
Write-Host "Results: $qa\data\autotest\summary.html   Log: $qa\data\autotest\autotest.log"

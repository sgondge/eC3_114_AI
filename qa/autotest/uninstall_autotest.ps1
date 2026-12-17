# Stop the eCook3 auto-test watcher and remove it from Windows start-up. Results in qa\data\autotest are kept.
#   powershell -ExecutionPolicy Bypass -File qa\autotest\uninstall_autotest.ps1
$here   = Split-Path -Parent $MyInvocation.MyCommand.Path
$script = Join-Path $here 'autotest.py'
$lnk = Join-Path ([Environment]::GetFolderPath('Startup')) 'eCook3 auto-test.lnk'
if (Test-Path $lnk) { Remove-Item $lnk; Write-Host "removed $lnk" } else { Write-Host 'no start-up shortcut' }
$py = $null
foreach ($cand in @('py', 'python')) { if (Get-Command $cand -ErrorAction SilentlyContinue) { $py = $cand; break } }
if ($py) { & $py $script --stop } else { Write-Host 'Python not found; end pythonw.exe running autotest.py in Task Manager' }

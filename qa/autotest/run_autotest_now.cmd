@echo off
rem One eCook3 test cycle now (fwqa + simulation), in this window, then open the summary.
rem If the background watcher is running, it runs the cycle instead and this window only asks for it.
cd /d "%~dp0.."
where py >nul 2>nul && (set PY=py) || (set PY=python)
%PY% autotest\autotest.py --once
start "" "%~dp0..\data\autotest\summary.html"
pause

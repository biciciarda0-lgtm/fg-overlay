@echo off
cd /d "%~dp0"
larpfg-zerofg.exe --list-adapters
if errorlevel 1 goto done
echo Running 720p on the preferred hardware adapter.
larpfg-zerofg.exe --720p
:done
echo See larpfg-zerofg-benchmark.log and README.md in this folder.
pause

@echo off
cd /d "%~dp0"
larpfg-zerofg.exe --live
echo Exit code: %ERRORLEVEL%
pause

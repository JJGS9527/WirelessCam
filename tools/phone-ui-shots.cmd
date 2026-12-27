@echo off
rem Screenshots on a dedicated debug device, default emulator from emu.cmd.
setlocal
if not defined WCAM_EMULATOR_PORT set "WCAM_EMULATOR_PORT=5560"
set "SER=%~1"
if not defined SER set "SER=emulator-%WCAM_EMULATOR_PORT%"
powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0phone-ui-shots.ps1" -Serial "%SER%"
exit /b %ERRORLEVEL%

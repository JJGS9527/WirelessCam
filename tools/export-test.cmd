@echo off
rem Exporter test with real recordings (test aid, needs videos in the save folder):
rem   export-test.cmd <out.mp4> <file:in:out> [<file:in:out> ...]
rem Runs WirelessCam.exe --export (no window) and prints <out.mp4>.result.json and the exit code.
setlocal
set "ROOT=%~dp0.."
"%ROOT%\pc\build\RelWithDebInfo\WirelessCam.exe" --export %*
set CODE=%ERRORLEVEL%
if exist "%~1.result.json" type "%~1.result.json"
echo.
echo EXPORT_EXIT=%CODE%
endlocal

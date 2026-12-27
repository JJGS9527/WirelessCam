@echo off
pwsh -NoProfile -ExecutionPolicy Bypass -File "%~dp0ui-test.ps1" -All %*
exit /b %ERRORLEVEL%

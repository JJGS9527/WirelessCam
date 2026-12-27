@echo off
rem call android-tools.cmd adb ADB   -- assigns the path in the caller's environment
if "%~2"=="" exit /b 2
chcp 65001 >nul
set "%~2="
for /f "usebackq delims=" %%i in (`powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0android-tools.ps1" -Tool "%~1"`) do set "%~2=%%i"
if not defined %~2 exit /b 1
exit /b 0

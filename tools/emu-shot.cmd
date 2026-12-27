@echo off
rem Saves a screenshot of a device: emu-shot.cmd <serial> <out.png>
setlocal
if "%~2"=="" exit /b 2
call "%~dp0android-tools.cmd" adb ADB || exit /b 1
"%ADB%" -s "%~1" exec-out screencap -p > "%~2"
exit /b %ERRORLEVEL%

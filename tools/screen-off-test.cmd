@echo off
rem Watches the preview for 40 s while turning the phone screen off (at 10 s) and on again (at 25 s).
rem Output: tools\phone-test.log
setlocal
call "%~dp0android-tools.cmd" adb ADB || exit /b 1
cd /d "%~dp0.."
start "" /b cmd /c tools\phone-test.cmd watch --seconds 40
ping -n 11 127.0.0.1 >nul
"%ADB%" shell input keyevent 26
ping -n 16 127.0.0.1 >nul
"%ADB%" shell input keyevent 224
ping -n 20 127.0.0.1 >nul
endlocal

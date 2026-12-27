@echo off
rem Build the APK, install it on the phone, restart the app, then run wcam_client.py with the given arguments.
rem Logs: android\build-android.log, android\install.log, tools\phone-test.log, and tools\cycle.log (steps).
setlocal
cd /d "%~dp0.."
echo build> tools\cycle.log
call tools\build-android.cmd assembleDebug
if errorlevel 1 (echo BUILD_FAILED>> tools\cycle.log & exit /b 1)
echo install>> tools\cycle.log
call tools\install-phone.cmd
if errorlevel 1 (echo INSTALL_FAILED>> tools\cycle.log & exit /b 1)
echo test>> tools\cycle.log
timeout /t 4 /nobreak >nul
if not "%~1"=="" call tools\phone-test.cmd %*
if errorlevel 1 (echo TEST_FAILED>> tools\cycle.log & exit /b 1)
echo CYCLE_DONE>> tools\cycle.log
endlocal

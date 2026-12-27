@echo off
rem Usage: install-phone.cmd [serial]. Uses ANDROID_SERIAL or adb's sole device by default.
rem No permission grants. The app asks on the phone at first use.
setlocal
if not "%~1"=="" set "ANDROID_SERIAL=%~1"
call "%~dp0android-tools.cmd" adb ADB || exit /b 1
pushd "%~dp0..\android" || exit /b 1
"%ADB%" install -r "app\build\outputs\apk\debug\app-debug.apk" > install.log 2>&1
set "RESULT=%ERRORLEVEL%"
>>install.log echo INSTALL_EXIT=%RESULT%
if not "%RESULT%"=="0" goto finish
"%ADB%" shell am start -n com.mg.wirelesscam/.MainActivity >> install.log 2>&1
set "RESULT=%ERRORLEVEL%"
>>install.log echo START_EXIT=%RESULT%
:finish
if not "%RESULT%"=="0" type install.log
popd
endlocal & exit /b %RESULT%

@echo off
rem Builds the phone app. Default: unit tests + debug APK. Pass Gradle tasks to override.
rem Output log: android\build-android.log
setlocal
pushd "%~dp0..\android" || exit /b 1
if not defined ANDROID_HOME if not exist "local.properties" (
  call "%~dp0android-tools.cmd" sdk ANDROID_HOME || exit /b 1
)
set TASKS=%*
if "%TASKS%"=="" set TASKS=testDebugUnitTest assembleDebug
call gradlew.bat %TASKS% --console=plain > build-android.log 2>&1
set "RESULT=%ERRORLEVEL%"
>> build-android.log echo BUILD_EXIT=%RESULT%
popd
endlocal & exit /b %RESULT%

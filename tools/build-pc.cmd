@echo off
rem Builds the PC app (C++ UI + Rust core) with Visual Studio's C++ tools, CMake and Ninja.
rem Usage: build-pc.cmd [RelWithDebInfo|Release|Debug] [--checks]   (default RelWithDebInfo)
rem --checks also builds WirelessCamChecks.exe for tools/check-editor.py --native.
rem Output: pc\build\<config>\WirelessCam.exe, log pc\build\build-pc.log (last line BUILD_EXIT=<code>)
rem Prefer the CMake and Ninja supplied with Visual Studio. PATH is a fallback.
setlocal
set "ROOT=%~dp0.."
set "CFG=%~1"
if "%CFG%"=="" set "CFG=RelWithDebInfo"
set "CHECKS="
if /i "%~2"=="--checks" set "CHECKS=--target WirelessCamChecks"
if /i not "%CFG%"=="RelWithDebInfo" if /i not "%CFG%"=="Release" if /i not "%CFG%"=="Debug" exit /b 2
if not exist "%ROOT%\pc\build" mkdir "%ROOT%\pc\build"
set "LOG=%ROOT%\pc\build\build-pc.log"
call :build > "%LOG%" 2>&1
set "RESULT=%ERRORLEVEL%"
>>"%LOG%" echo BUILD_EXIT=%RESULT%
endlocal & exit /b %RESULT%

:build
rem The newest complete C++ toolset and the newest CMake of the Visual Studio installations; a
rem build folder set up with a compiler that is gone (Visual Studio update) is set up again.
set "VCVARS="
set "VCVER="
set "CMAKE="
set "NINJA="
for /f "usebackq tokens=1,* delims==" %%a in (`powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0vs-tools.ps1" -BuildDir "%ROOT%\pc\build\%CFG%"`) do set "%%a=%%b"
if "%VCVARS%"=="" (
  echo Visual Studio with the C++ x64 tools was not found.
  exit /b 1
)
if "%CMAKE%"=="" (
  echo CMake and Ninja were not found in Visual Studio or on PATH.
  exit /b 1
)
echo C++ tools %VCVER%: "%VCVARS%"
echo CMake: "%CMAKE%"
rem UTF-8 console: the compiler's /showIncludes lines must match the prefix CMake wrote (UTF-8)
rem into build.ninja, otherwise Ninja does not track header dependencies.
chcp 65001 >nul
call "%VCVARS%" -vcvars_ver=%VCVER% >nul
if errorlevel 1 exit /b 1
"%CMAKE%" -S "%ROOT%\pc" -B "%ROOT%\pc\build\%CFG%" -G Ninja -DWCAM_DOWNLOAD_FFMPEG=ON -DCMAKE_MAKE_PROGRAM="%NINJA%" -DCMAKE_BUILD_TYPE=%CFG%
rem A crash gives a negative exit code, which errorlevel 1 does not catch: look for the cache.
if errorlevel 1 exit /b 1
if not exist "%ROOT%\pc\build\%CFG%\CMakeCache.txt" (
  echo CMake did not finish setting up the build folder.
  exit /b 1
)
"%CMAKE%" --build "%ROOT%\pc\build\%CFG%" %CHECKS%
exit /b %ERRORLEVEL%

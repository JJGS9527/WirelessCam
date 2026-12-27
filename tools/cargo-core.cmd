@echo off
rem Use the caller's Cargo configuration and run in pc\core (e.g. test --locked).
setlocal
set "ROOT=%~dp0.."
if not exist "%ROOT%\pc\build" mkdir "%ROOT%\pc\build"
pushd "%ROOT%\pc\core" || exit /b 1
cargo %* > "%ROOT%\pc\build\cargo-core.log" 2>&1
set "RESULT=%ERRORLEVEL%"
popd
>>"%ROOT%\pc\build\cargo-core.log" echo CARGO_EXIT=%RESULT%
endlocal & exit /b %RESULT%

@echo off
rem Runs tools\wcam_client.py against the phone. Output: tools\phone-test.log
rem Usage: tools\phone-test.cmd <wcam_client arguments...>
setlocal
cd /d "%~dp0.."
set PYTHONIOENCODING=utf-8
python tools\wcam_client.py %* > tools\phone-test.log 2>&1
set "RESULT=%ERRORLEVEL%"
>> tools\phone-test.log echo TEST_EXIT=%RESULT%
endlocal & exit /b %RESULT%

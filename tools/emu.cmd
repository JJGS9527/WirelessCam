@echo off
rem A headless Android 12 emulator for looking at the phone app's screen without a phone.
rem   emu.cmd start    boots it and runs until it is stopped (start it in the background);
rem                    the first time, tools\get-emulator-image.ps1 downloads the image
rem   emu.cmd stop     shuts it down
rem Everything lives in pc\build\android-emu; the emulator reaches it through an ASCII junction in
rem %TEMP% (it may not cope with the Chinese folder name). The user's SDK and ~/.android stay as
rem they are. Log: pc\build\android-emu\emu.log ; set WCAM_EMULATOR_PORT to override the default port.
setlocal
set "ROOT=%~dp0.."
set "EMU=%ROOT%\pc\build\android-emu"
if not defined WCAM_EMULATOR_PORT set "WCAM_EMULATOR_PORT=5560"
if /i "%~1"=="stop" goto stop
if /i not "%~1"=="start" exit /b 2
call "%~dp0android-tools.cmd" emulator EMULATOR || exit /b 1
call "%~dp0android-tools.cmd" link LINK || exit /b 1
if not exist "%EMU%\sdk\system-images\android-31\default\x86_64\system.img" (
  powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0get-emulator-image.ps1" || exit /b 1
)
if not exist "%EMU%\avd\wcam31.avd" mkdir "%EMU%\avd\wcam31.avd"
rem The emulator only accepts an SDK folder that has these.
if not exist "%EMU%\sdk\platforms" mkdir "%EMU%\sdk\platforms"
if not exist "%EMU%\sdk\platform-tools" mkdir "%EMU%\sdk\platform-tools"
> "%EMU%\avd\wcam31.ini" (
  echo avd.ini.encoding=UTF-8
  echo path=%LINK%\avd\wcam31.avd
  echo target=android-31
)
> "%EMU%\avd\wcam31.avd\config.ini" (
  echo avd.ini.encoding=UTF-8
  echo AvdId=wcam31
  echo avd.ini.displayname=wcam31
  echo abi.type=x86_64
  echo hw.cpu.arch=x86_64
  echo hw.cpu.ncore=4
  echo image.sysdir.1=system-images\android-31\default\x86_64\
  echo tag.id=default
  echo hw.lcd.width=1080
  echo hw.lcd.height=2400
  echo hw.lcd.density=480
  echo hw.ramSize=2048
  echo disk.dataPartition.size=6G
  echo hw.gpu.enabled=yes
  echo hw.gpu.mode=swiftshader_indirect
  echo hw.keyboard=yes
  echo hw.camera.back=emulated
  echo hw.camera.front=none
  echo hw.audioInput=no
  echo hw.audioOutput=no
  echo showDeviceFrame=no
)
powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0prepare-emulator.ps1" || exit /b 1
set "ANDROID_SDK_ROOT=%LINK%\sdk"
set "ANDROID_AVD_HOME=%LINK%\avd"
set "ANDROID_HOME=%ANDROID_SDK_ROOT%"
"%EMULATOR%" -avd wcam31 -port "%WCAM_EMULATOR_PORT%" -no-window -no-snapshot -no-boot-anim -no-audio -camera-back emulated -camera-front none -no-metrics -gpu swiftshader_indirect > "%EMU%\emu.log" 2>&1
exit /b %ERRORLEVEL%

:stop
powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "%~dp0prepare-emulator.ps1" -Stop
exit /b %ERRORLEVEL%

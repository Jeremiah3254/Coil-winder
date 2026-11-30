@echo off
rem Double-click this file (or run it in a terminal) to test the firmware on a simulated Arduino Mega.
rem Needs Node.js (nodejs.org) and the firmware built once: Arduino IDE > Sketch > Export Compiled Binary.
cd /d "%~dp0"

where node >nul 2>nul
if errorlevel 1 (
  echo Node.js is not installed. Get it from https://nodejs.org and run this again.
  pause
  exit /b 1
)
if not exist "..\..\firmware\CoilWinder\build\arduino.avr.mega\CoilWinder.ino.hex" (
  echo The firmware hasn't been built yet.
  echo Open firmware\CoilWinder\CoilWinder.ino in the Arduino IDE and choose Sketch ^> Export Compiled Binary.
  pause
  exit /b 1
)
if not exist "node_modules\avr8js" (
  echo First run: installing the simulator ^(avr8js^)...
  call npm install --no-fund --no-audit
)

echo.
echo ===== Firmware: USB commands, profiles, winding pulses, buttons, E-stop, knob menu =====
node test_firmware.js
set FW=%errorlevel%
echo.
echo ===== Machine setup: safe defaults, Setup menu tests, E-stop swap, stuck buttons =====
node test_setup.js
set SU=%errorlevel%
echo.
set /a BAD=%FW%+%SU%
if %BAD%==0 (
  echo ALL TESTS PASSED
) else (
  echo SOME TESTS FAILED - see the FAIL lines above
)
pause

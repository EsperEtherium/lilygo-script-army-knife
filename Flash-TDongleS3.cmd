@echo off
setlocal enableextensions

set "ROOT_DIR=%~dp0"
set "FIRMWARE_DIR=%ROOT_DIR%firmware"
set "FALLBACK_PIO=C:\Users\Colli\AppData\Local\uv\cache\archive-v0\7vFWOFrEkmDdZvX3\Scripts\pio.exe"
set "PENV_PIO=%USERPROFILE%\.platformio\penv\Scripts\pio.exe"
set "PIO_EXE="

where pio >nul 2>&1
if not errorlevel 1 (
  set "PIO_EXE=pio"
) else if exist "%FALLBACK_PIO%" (
  set "PIO_EXE=%FALLBACK_PIO%"
) else if exist "%PENV_PIO%" (
  set "PIO_EXE=%PENV_PIO%"
) else (
  echo [ERROR] Could not locate PlatformIO CLI ^(pio^).
  echo Checked PATH, "%FALLBACK_PIO%", and "%PENV_PIO%".
  exit /b 1
)

echo ============================================================================
echo  LilyGO T-Dongle-S3 Firmware Flash Helper ^(lilygo-t-dongle-s3^)
echo ============================================================================
echo  PlatformIO: %PIO_EXE%
echo  Firmware:   %FIRMWARE_DIR%
echo.
echo  NOTE: This firmware uses TinyUSB HID/MSC with ARDUINO_USB_MODE=0 and
echo  ARDUINO_USB_CDC_ON_BOOT=0, so automatic serial reset is not active during
echo  normal operation.
echo.
echo  If upload does not detect the dongle or fails to sync, use GPIO0 BOOT mode:
echo    1. Unplug the LILYGO T-Dongle-S3 from USB.
echo    2. Press and HOLD the GPIO0 ^(BOOT^) button.
echo    3. Plug the dongle into USB while still holding GPIO0.
echo    4. Keep holding for ~1 second, then release GPIO0 ^(LCD stays dark^).
echo    5. Re-run: Flash-TDongleS3.cmd [optional COM port, e.g. COM5]
echo    6. After flashing finishes, unplug and replug the dongle to boot.
echo ============================================================================
echo.

if "%~1"=="" (
  "%PIO_EXE%" run -d "%FIRMWARE_DIR%" -e lilygo-t-dongle-s3 -t upload
) else (
  "%PIO_EXE%" run -d "%FIRMWARE_DIR%" -e lilygo-t-dongle-s3 -t upload --upload-port "%~1"
)

set "EXIT_CODE=%ERRORLEVEL%"
if not "%EXIT_CODE%"=="0" (
  echo.
  echo [FAILED] Upload exited with code %EXIT_CODE%.
  echo Try unplugging the dongle, holding GPIO0 while plugging it back in,
  echo and re-running Flash-TDongleS3.cmd ^(optionally pass COM port: Flash-TDongleS3.cmd COM5^).
  exit /b %EXIT_CODE%
)

echo.
echo [SUCCESS] Flash complete. Unplug and replug the T-Dongle-S3 to run the firmware.
exit /b 0

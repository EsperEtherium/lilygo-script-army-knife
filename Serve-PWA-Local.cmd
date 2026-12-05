@echo off
setlocal enableextensions

set "ROOT_DIR=%~dp0"
set "PWA_DIR=%ROOT_DIR%pwa"
set "FALLBACK_PY=C:\Users\Colli\AppData\Local\uv\cache\archive-v0\7vFWOFrEkmDdZvX3\Scripts\python.exe"
set "PY_EXE="
set "USE_PY_LAUNCHER=0"

python -V >nul 2>&1
if not errorlevel 1 (
  set "PY_EXE=python"
) else if exist "%FALLBACK_PY%" (
  set "PY_EXE=%FALLBACK_PY%"
) else (
  py -3 -V >nul 2>&1
  if not errorlevel 1 (
    set "USE_PY_LAUNCHER=1"
  ) else (
    echo [ERROR] Could not locate Python 3 ^(python / py^).
    echo Checked PATH, "%FALLBACK_PY%", and Windows py launcher.
    exit /b 1
  )
)

echo ============================================================================
echo  LilyGO Script Army Knife - Desktop Local PWA Server
echo ============================================================================
echo  Serving: %PWA_DIR%
echo  URL:     http://localhost:8080/
echo.
echo  NOTE: http://localhost:8080 is for Desktop Chrome / Edge testing ONLY.
echo  Android Chrome offline PWA installation and Web Bluetooth require a
echo  trusted HTTPS origin ^(see README.md: Android Offline PWA Setup^).
echo.
echo  Press Ctrl+C to stop the server.
echo ============================================================================
echo.

if "%USE_PY_LAUNCHER%"=="1" (
  py -3 -m http.server 8080 -d "%PWA_DIR%" -b 127.0.0.1
) else (
  "%PY_EXE%" -m http.server 8080 -d "%PWA_DIR%" -b 127.0.0.1
)

exit /b %ERRORLEVEL%

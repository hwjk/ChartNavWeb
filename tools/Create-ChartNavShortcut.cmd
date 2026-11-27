@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Create-ChartNavShortcut.ps1"
if errorlevel 1 (
  echo.
  echo Failed to create the shortcut.
  pause
  exit /b 1
)
pause
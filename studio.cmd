@echo off
rem Halcyon Studio launcher for Windows: runs studio.sh inside WSL (Windows Subsystem for Linux).
rem First-time setup: open PowerShell as administrator and run  wsl --install  then restart.
where wsl >nul 2>nul
if errorlevel 1 (
  echo Halcyon Studio needs WSL. Open PowerShell as administrator, run:  wsl --install
  echo then restart Windows and double-click this file again.
  pause
  exit /b 1
)
wsl.exe --cd "%~dp0" bash ./studio.sh %*
pause

@echo off
setlocal
net session >nul 2>&1
if errorlevel 1 (
  echo Please run this script as Administrator.
  exit /b 1
)
sc stop NoWareHV >nul 2>&1
sc delete NoWareHV
if exist "%SystemRoot%\System32\drivers\noware_hv.sys" (
  del /F /Q "%SystemRoot%\System32\drivers\noware_hv.sys" >nul 2>&1
)
echo NoWareHV service removed.
endlocal

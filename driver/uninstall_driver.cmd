@echo off
setlocal
net session >nul 2>&1
if errorlevel 1 (
  echo Please run this script as Administrator.
  exit /b 1
)
sc stop NoWareHV
sc delete NoWareHV
echo NoWareHV service removed. The .sys file was left in place.
endlocal

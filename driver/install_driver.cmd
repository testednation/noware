@echo off
setlocal
rem NoWare ring-0 driver installer (manual, opt-in). Run as Administrator.
rem This script never changes code-signing / test-signing settings.
set "SYS=%~dp0noware_hv.sys"
if not exist "%SYS%" (
  echo noware_hv.sys not found next to this script: %SYS%
  exit /b 1
)
net session >nul 2>&1
if errorlevel 1 (
  echo Please run this script as Administrator.
  exit /b 1
)
echo Installing NoWareHV kernel service from:
echo   %SYS%
echo.
echo NOTE: this driver is UNSIGNED and has not been load-tested by the
echo project. On 64-bit Windows with Secure Boot / HVCI, Windows will
echo refuse to start it (error 577) unless YOU enable test-signing mode
echo yourself:  bcdedit /set testsigning on   ^(then reboot^)
echo That lowers boot security machine-wide - only do it on a test PC.
echo On 32-bit Windows XP/Vista/7 the unsigned driver can load normally.
echo.
sc query NoWareHV >nul 2>&1
if not errorlevel 1 (
  echo NoWareHV service already exists - stopping and recreating it.
  sc stop NoWareHV >nul 2>&1
  sc delete NoWareHV >nul 2>&1
)
sc create NoWareHV type= kernel start= demand binPath= "%SYS%"
if errorlevel 1 exit /b 1
sc start NoWareHV
if errorlevel 1 (
  echo.
  echo Driver did not start. If error 577: unsigned driver blocked by
  echo Secure Boot / HVCI / driver signature enforcement - see note above.
  exit /b 1
)
echo NoWareHV started. Device: \\.\NoWareHV
endlocal

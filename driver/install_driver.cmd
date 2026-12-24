@echo off
setlocal
rem NoWare ring-0 driver installer. Run as Administrator.
rem Defaults to automatic startup (start= auto) so NoWareHV runs automatically on boot.
rem Pass --demand for manual/on-demand startup, --non-interactive for silent installer calls.
rem This script never changes code-signing / test-signing settings.
set "START_MODE=auto"
set "NON_INTERACTIVE=0"
:parse_args
if "%~1"=="" goto :args_done
if /I "%~1"=="--demand" set "START_MODE=demand"
if /I "%~1"=="--auto" set "START_MODE=auto"
if /I "%~1"=="--non-interactive" set "NON_INTERACTIVE=1"
shift
goto :parse_args
:args_done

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

rem Copy driver into System32\drivers so auto-start at boot works even if installed from a removable/user folder
set "TARGET_SYS=%SystemRoot%\System32\drivers\noware_hv.sys"
sc query NoWareHV >nul 2>&1
if not errorlevel 1 (
  echo NoWareHV service already exists - stopping and updating it.
  sc stop NoWareHV >nul 2>&1
  sc delete NoWareHV >nul 2>&1
  rem Wait up to 5 seconds for SCM to finish deleting the service (avoids error 1072)
  for /L %%i in (1,1,10) do (
    sc query NoWareHV >nul 2>&1
    if errorlevel 1 goto :deleted_ok
    ping -n 1 -w 500 127.0.0.1 >nul 2>&1
  )
)
:deleted_ok

copy /Y "%SYS%" "%TARGET_SYS%" >nul 2>&1
if errorlevel 1 (
  set "BIN_PATH=%SYS%"
) else (
  set "BIN_PATH=%TARGET_SYS%"
)

echo Installing NoWareHV kernel service (start= %START_MODE%) from:
echo   %BIN_PATH%
echo.
echo NOTE: this driver is UNSIGNED unless you signed it yourself.
echo On 64-bit Windows with Secure Boot / HVCI, Windows will refuse to start
echo an unsigned driver (error 577) unless test-signing is enabled:
echo   bcdedit /set testsigning on   ^(then reboot^)
echo On 32-bit Windows XP/Vista/7 the driver loads without DSE.
echo.

sc create NoWareHV type= kernel start= %START_MODE% error= normal binPath= "%BIN_PATH%" DisplayName= "NoWareHV Ring-0 Hypervisor Driver"
if errorlevel 1 (
  echo Failed to create NoWareHV service.
  exit /b 1
)
sc start NoWareHV
if errorlevel 1 (
  echo.
  echo NoWareHV service was registered ^(start= %START_MODE%^), but could not start right now.
  echo If error 577: unsigned driver blocked by Secure Boot / HVCI / DSE.
  echo NoWare Workstation will still run with WHPX or Software x86 fallback.
  if "%NON_INTERACTIVE%"=="1" exit /b 0
  exit /b 1
)
echo NoWareHV started ^(start= %START_MODE%^). Device: \\.\NoWareHV
endlocal
exit /b 0

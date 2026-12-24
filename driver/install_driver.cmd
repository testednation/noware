@echo off
setlocal
rem NoWare ring-0 driver installer. Run as Administrator.
rem Defaults to automatic startup (start= auto) so NoWareHV runs automatically on boot.
rem Options:
rem   --auto                Start driver automatically on boot (default)
rem   --demand              Start driver manually / on-demand
rem   --trust-cert          Trust bundled noware_test.cer in LocalMachine\Root & TrustedPublisher (default if present)
rem   --no-trust            Do not auto-trust bundled noware_test.cer
rem   --self-sign           Generate one-time machine-local cert, test-sign noware_hv.sys, delete private key
rem   --enable-testsigning  Run "bcdedit /set testsigning on" (requires Secure Boot off + reboot)
rem   --disable-hvci        Disable HVCI Memory Integrity in registry (reboot required)
rem   --non-interactive     Suppress fatal exit on DSE error 577 for silent installer calls
set "START_MODE=auto"
set "NON_INTERACTIVE=0"
set "DO_TRUST_CERT=1"
set "DO_SELF_SIGN=0"
set "DO_ENABLE_TS=0"
set "DO_DISABLE_HVCI=0"
:parse_args
if "%~1"=="" goto :args_done
if /I "%~1"=="--demand"             set "START_MODE=demand"
if /I "%~1"=="--auto"               set "START_MODE=auto"
if /I "%~1"=="--non-interactive"    set "NON_INTERACTIVE=1"
if /I "%~1"=="--trust-cert"         set "DO_TRUST_CERT=1"
if /I "%~1"=="--no-trust"           set "DO_TRUST_CERT=0"
if /I "%~1"=="--self-sign"          set "DO_SELF_SIGN=1"
if /I "%~1"=="--enable-testsigning" set "DO_ENABLE_TS=1"
if /I "%~1"=="--disable-hvci"       set "DO_DISABLE_HVCI=1"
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

set "TS_FLAGS=--non-interactive"
if "%DO_ENABLE_TS%"=="1" set "TS_FLAGS=%TS_FLAGS% --enable-testsigning"
if "%DO_DISABLE_HVCI%"=="1" set "TS_FLAGS=%TS_FLAGS% --disable-hvci"

if "%DO_SELF_SIGN%"=="1" (
  if exist "%~dp0test_sign_driver.cmd" (
    call "%~dp0test_sign_driver.cmd" --self-sign %TS_FLAGS% --sys "%SYS%"
  )
) else if "%DO_TRUST_CERT%"=="1" (
  if exist "%~dp0test_sign_driver.cmd" if exist "%~dp0noware_test.cer" (
    call "%~dp0test_sign_driver.cmd" --trust-cert %TS_FLAGS%
  ) else if "%DO_ENABLE_TS%"=="1" (
    if exist "%~dp0test_sign_driver.cmd" call "%~dp0test_sign_driver.cmd" %TS_FLAGS%
  )
) else if "%DO_ENABLE_TS%"=="1" (
  if exist "%~dp0test_sign_driver.cmd" call "%~dp0test_sign_driver.cmd" %TS_FLAGS%
) else if "%DO_DISABLE_HVCI%"=="1" (
  if exist "%~dp0test_sign_driver.cmd" call "%~dp0test_sign_driver.cmd" %TS_FLAGS%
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

sc create NoWareHV type= kernel start= %START_MODE% error= normal binPath= "%BIN_PATH%" DisplayName= "NoWareHV Ring-0 Hypervisor Driver"
if errorlevel 1 (
  echo Failed to create NoWareHV service.
  exit /b 1
)
sc start NoWareHV
if errorlevel 1 (
  echo.
  echo NoWareHV service was registered ^(start= %START_MODE%^), but could not start right now.
  if "%NON_INTERACTIVE%"=="0" if exist "%~dp0test_sign_driver.cmd" (
    call "%~dp0test_sign_driver.cmd" --diagnose --sys "%SYS%"
  )
  echo NoWare Workstation will still run with WHPX or Software x86 fallback.
  if "%NON_INTERACTIVE%"=="1" exit /b 0
  exit /b 1
)
echo NoWareHV started ^(start= %START_MODE%^). Device: \\.\NoWareHV
endlocal
exit /b 0

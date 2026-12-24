@echo off
setlocal
rem NoWare ring-0 driver installer. Run as Administrator.
rem Defaults to automatic startup (start= auto) so NoWareHV runs automatically on boot.
rem Options:
rem   --auto                Start driver automatically on boot (default)
rem   --demand              Start driver manually / on-demand
rem   --trust-cert          Trust bundled noware_test.cer in LocalMachine\Root & TrustedPublisher
rem   --self-sign           Generate one-time machine-local cert, test-sign noware_hv.sys, delete private key
rem   --enable-testsigning  Run "bcdedit /set testsigning on" (requires Secure Boot off + reboot)
rem   --non-interactive     Suppress fatal exit on DSE error 577 for silent installer calls
set "START_MODE=auto"
set "NON_INTERACTIVE=0"
set "DO_TRUST_CERT=0"
set "DO_SELF_SIGN=0"
set "DO_ENABLE_TS=0"
:parse_args
if "%~1"=="" goto :args_done
if /I "%~1"=="--demand"             set "START_MODE=demand"
if /I "%~1"=="--auto"               set "START_MODE=auto"
if /I "%~1"=="--non-interactive"    set "NON_INTERACTIVE=1"
if /I "%~1"=="--trust-cert"         set "DO_TRUST_CERT=1"
if /I "%~1"=="--self-sign"          set "DO_SELF_SIGN=1"
if /I "%~1"=="--enable-testsigning" set "DO_ENABLE_TS=1"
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

if "%DO_SELF_SIGN%"=="1" (
  if exist "%~dp0test_sign_driver.cmd" (
    if "%DO_ENABLE_TS%"=="1" (
      call "%~dp0test_sign_driver.cmd" --self-sign --enable-testsigning --non-interactive --sys "%SYS%"
    ) else (
      call "%~dp0test_sign_driver.cmd" --self-sign --non-interactive --sys "%SYS%"
    )
  )
) else if "%DO_TRUST_CERT%"=="1" (
  if exist "%~dp0test_sign_driver.cmd" if exist "%~dp0noware_test.cer" (
    if "%DO_ENABLE_TS%"=="1" (
      call "%~dp0test_sign_driver.cmd" --trust-cert --enable-testsigning --non-interactive
    ) else (
      call "%~dp0test_sign_driver.cmd" --trust-cert --non-interactive
    )
  )
) else if "%DO_ENABLE_TS%"=="1" (
  if exist "%~dp0test_sign_driver.cmd" (
    call "%~dp0test_sign_driver.cmd" --enable-testsigning --non-interactive
  )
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
if exist "%~dp0noware_test.cer" (
  echo NOTE: noware_hv.sys is TEST-SIGNED ^(SHA-256 Authenticode^).
  echo On 64-bit Windows with Secure Boot / HVCI, Windows requires test-signing mode:
  echo   test_sign_driver.cmd --trust-cert --enable-testsigning   ^(then reboot^)
) else (
  echo NOTE: Run "test_sign_driver.cmd --self-sign --enable-testsigning" as Administrator
  echo to locally test-sign noware_hv.sys with a one-time machine-local certificate.
)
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
  echo If error 577: test-signed driver requires Windows Test Signing ^(bcdedit /set testsigning on^) + reboot.
  echo NoWare Workstation will still run with WHPX or Software x86 fallback.
  if "%NON_INTERACTIVE%"=="1" exit /b 0
  exit /b 1
)
echo NoWareHV started ^(start= %START_MODE%^). Device: \\.\NoWareHV
endlocal
exit /b 0

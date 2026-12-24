@echo off
setlocal
set "REMOVE_CERT=0"
set "DISABLE_TS=0"
:parse_args
if "%~1"=="" goto :args_done
if /I "%~1"=="--remove-cert"         set "REMOVE_CERT=1"
if /I "%~1"=="--disable-testsigning" set "DISABLE_TS=1"
shift
goto :parse_args
:args_done

net session >nul 2>&1
if errorlevel 1 (
  echo Please run this script as Administrator.
  exit /b 1
)
sc stop NoWareHV >nul 2>&1
sc delete NoWareHV >nul 2>&1
if exist "%SystemRoot%\System32\drivers\noware_hv.sys" (
  del /F /Q "%SystemRoot%\System32\drivers\noware_hv.sys" >nul 2>&1
)
if "%REMOVE_CERT%"=="1" if exist "%~dp0test_sign_driver.cmd" (
  if "%DISABLE_TS%"=="1" (
    call "%~dp0test_sign_driver.cmd" --untrust-cert --disable-testsigning --non-interactive
  ) else (
    call "%~dp0test_sign_driver.cmd" --untrust-cert --non-interactive
  )
) else if "%DISABLE_TS%"=="1" if exist "%~dp0test_sign_driver.cmd" (
  call "%~dp0test_sign_driver.cmd" --disable-testsigning --non-interactive
)
echo NoWareHV service removed.
endlocal

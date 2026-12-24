@echo off
setlocal
rem Configure NoWareHV Ring-0 VT-x/EPT driver to run automatically at Windows startup.
if exist "%~dp0install_driver.cmd" (
  call "%~dp0install_driver.cmd" --auto %*
  exit /b %errorlevel%
)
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
echo Configuring NoWareHV Ring-0 Intel VT-x/EPT Driver for Automatic Startup...
sc stop NoWareHV >nul 2>&1
sc delete NoWareHV >nul 2>&1
for /L %%i in (1,1,10) do (
  sc query NoWareHV >nul 2>&1
  if errorlevel 1 goto :del_done
  ping -n 1 -w 500 127.0.0.1 >nul 2>&1
)
:del_done
set "TARGET_SYS=%SystemRoot%\System32\drivers\noware_hv.sys"
copy /Y "%SYS%" "%TARGET_SYS%" >nul 2>&1
if errorlevel 1 (set "BIN_PATH=%SYS%") else (set "BIN_PATH=%TARGET_SYS%")
sc create NoWareHV type= kernel start= auto error= normal binPath= "%BIN_PATH%" DisplayName= "NoWareHV Ring-0 Hypervisor Driver" || exit /b 1
sc start NoWareHV || exit /b 1
echo Done! NoWareHV is running and will load automatically on Windows startup.
endlocal
exit /b 0

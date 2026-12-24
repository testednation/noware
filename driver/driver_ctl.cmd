@echo off
setlocal
set "SYS=%~dp0noware_hv.sys"
if /I "%~1"=="install" (
    if exist "%~dp0install_driver.cmd" (
        call "%~dp0install_driver.cmd" --auto
        exit /b %errorlevel%
    )
    sc create NoWareHV type= kernel start= auto binPath= "%SYS%"
    sc start NoWareHV
    goto :eof
)
if /I "%~1"=="install-demand" (
    if exist "%~dp0install_driver.cmd" (
        call "%~dp0install_driver.cmd" --demand
        exit /b %errorlevel%
    )
    sc create NoWareHV type= kernel start= demand binPath= "%SYS%"
    sc start NoWareHV
    goto :eof
)
if /I "%~1"=="autostart" (
    sc config NoWareHV start= auto
    sc start NoWareHV
    goto :eof
)
if /I "%~1"=="start" (
    sc start NoWareHV
    goto :eof
)
if /I "%~1"=="stop" (
    sc stop NoWareHV
    goto :eof
)
if /I "%~1"=="uninstall" (
    sc stop NoWareHV >nul 2>&1
    sc delete NoWareHV
    goto :eof
)
if /I "%~1"=="status" (
    sc query NoWareHV
    sc qc NoWareHV
    goto :eof
)
echo Usage: driver_ctl.cmd [install^|install-demand^|autostart^|start^|stop^|uninstall^|status]

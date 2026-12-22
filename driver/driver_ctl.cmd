@echo off
setlocal
set "SYS=%~dp0noware_hv.sys"
if /I "%~1"=="install" (
    sc create NoWareHV type= kernel start= auto binPath= "%SYS%"
    sc config NoWareHV type= kernel start= auto binPath= "%SYS%" >nul 2>&1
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
    goto :eof
)
echo Usage: driver_ctl.cmd [install^|start^|stop^|uninstall^|status]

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
if /I "%~1"=="test-sign" (
    if exist "%~dp0test_sign_driver.cmd" (
        call "%~dp0test_sign_driver.cmd" --self-sign --enable-testsigning
        sc start NoWareHV >nul 2>&1 || call "%~dp0test_sign_driver.cmd" --diagnose
        exit /b %errorlevel%
    )
    echo test_sign_driver.cmd not found.
    exit /b 1
)
if /I "%~1"=="verify-sig" (
    if exist "%~dp0test_sign_driver.cmd" (
        call "%~dp0test_sign_driver.cmd" --verify
        exit /b %errorlevel%
    )
    echo test_sign_driver.cmd not found.
    exit /b 1
)
if /I "%~1"=="diagnose" (
    if exist "%~dp0test_sign_driver.cmd" (
        call "%~dp0test_sign_driver.cmd" --diagnose
        exit /b %errorlevel%
    )
    echo test_sign_driver.cmd not found.
    exit /b 1
)
if /I "%~1"=="status" (
    sc query NoWareHV
    sc qc NoWareHV
    goto :eof
)
echo Usage: driver_ctl.cmd [install^|install-demand^|autostart^|start^|stop^|uninstall^|test-sign^|verify-sig^|diagnose^|status]

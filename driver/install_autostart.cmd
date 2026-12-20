@echo off
setlocal
set "SYS=%~dp0noware_hv.sys"
echo WARNING: unsigned driver, not load-tested. Auto-start only on a test PC.
echo Configuring NoWareHV Ring-0 Intel VT-x/EPT Driver for Automatic Boot Start...
sc stop NoWareHV >nul 2>&1
sc delete NoWareHV >nul 2>&1
sc create NoWareHV type= kernel start= auto binPath= "%SYS%"
sc start NoWareHV
echo Done! NoWareHV will now load automatically on Windows startup.

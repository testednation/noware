@echo off
setlocal EnableExtensions
:: ============================================================================
:: NoWare Workstation — Drop-In WSL2 Replacement Registration Script
:: ============================================================================
:: Replaces Microsoft WSL2 (which requires Hyper-V) with NoWare's native
:: Ring-0 VT-x/EPT + VirtIO-VSOCK + VirtIO-FS + VirtIO-GPU VirGL WSL engine:
::   1. Creates %APPDIR%\shims\wsl.cmd forwarding all args to noware-wsl.exe.
::   2. Prepends %APPDIR%\shims to User PATH (never modifies System32\wsl.exe).
::   3. Sets WSL_BACKEND=noware, NOWARE_WSL=1 and HKCU\Software\NoWare\WslReplacement.
::   4. Clean rollback: register_wsl_replacement.cmd --uninstall

set "APPDIR=%~dp0"
if "%APPDIR:~-1%"=="\" set "APPDIR=%APPDIR:~0,-1%"
set "UNINSTALL=0"

:parse
if "%~1"=="" goto :run
if /I "%~1"=="--appdir" ( set "APPDIR=%~2" & shift & shift & goto :parse )
if /I "%~1"=="--uninstall" ( set "UNINSTALL=1" & shift & goto :parse )
shift
goto :parse

:run
set "WSL_EXE=%APPDIR%\noware-wsl.exe"
if not exist "%WSL_EXE%" set "WSL_EXE=%APPDIR%\build\noware-wsl.exe"
set "SHIM_DIR=%APPDIR%\shims"

if "%UNINSTALL%"=="1" (
  if exist "%SHIM_DIR%\wsl.cmd" del /F /Q "%SHIM_DIR%\wsl.cmd" >nul 2>&1
  reg delete "HKCU\Software\NoWare\WslReplacement" /f >nul 2>&1
  reg delete "HKCU\Environment" /v "WSL_BACKEND" /f >nul 2>&1
  reg delete "HKCU\Environment" /v "NOWARE_WSL" /f >nul 2>&1
  powershell -NoProfile -Command "$p = [Environment]::GetEnvironmentVariable('Path','User'); if ($p) { $parts = ($p -split ';') | Where-Object { $_ -and $_ -ne '%SHIM_DIR%' }; [Environment]::SetEnvironmentVariable('Path', ($parts -join ';'), 'User') }" >nul 2>&1
  echo [NoWare] WSL replacement uninstalled (Windows System32\wsl.exe restored in PATH).
  exit /b 0
)

mkdir "%SHIM_DIR%" >nul 2>&1
(
  echo @echo off
  echo "%WSL_EXE%" %%*
) > "%SHIM_DIR%\wsl.cmd"

setx WSL_BACKEND "noware" >nul 2>&1
setx NOWARE_WSL "1" >nul 2>&1
reg add "HKCU\Software\NoWare\WslReplacement" /v "Enabled" /t REG_DWORD /d 1 /f >nul 2>&1
reg add "HKCU\Software\NoWare\WslReplacement" /v "CliPath" /t REG_SZ /d "%WSL_EXE%" /f >nul 2>&1
reg add "HKCU\Software\NoWare\WslReplacement" /v "ShimDir" /t REG_SZ /d "%SHIM_DIR%" /f >nul 2>&1

:: Prepend %SHIM_DIR% to User PATH so 'wsl' resolves to NoWare's wsl.cmd shim cleanly
powershell -NoProfile -Command "$p = [Environment]::GetEnvironmentVariable('Path','User'); $s = '%SHIM_DIR%'; if (-not $p) { $p = $s } else { $parts = @($s) + (($p -split ';') | Where-Object { $_ -and $_ -ne $s }); $p = $parts -join ';' }; [Environment]::SetEnvironmentVariable('Path',$p,'User')" >nul 2>&1

echo [OK] NoWare WSL2 Replacement registered (%WSL_EXE%).
echo      Run 'wsl --status', 'wsl -l -v', or 'wsl --install -d Ubuntu' in a new terminal!
exit /b 0

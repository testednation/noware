@echo off
setlocal EnableExtensions
:: NoWare Workstation — Acceleration & GPU Preference Helper
:: Called automatically by the Inno Setup installer (and usable from portable packages).
:: Usage:
::   configure_accel.cmd [--nested 1|0] [--gpu3d 1|0] [--vram MB] [--appdir PATH] [--exe NAME]

set "NESTED=1"
set "GPU3D=1"
set "VRAM=256"
set "APPDIR=%~dp0"
if "%APPDIR:~-1%"=="\" set "APPDIR=%APPDIR:~0,-1%"
set "EXENAME=NoWare.exe"

:parse_args
if "%~1"=="" goto :apply
if /I "%~1"=="--nested" ( set "NESTED=%~2" & shift & shift & goto :parse_args )
if /I "%~1"=="--gpu3d"  ( set "GPU3D=%~2"  & shift & shift & goto :parse_args )
if /I "%~1"=="--vram"   ( set "VRAM=%~2"   & shift & shift & goto :parse_args )
if /I "%~1"=="--appdir" ( set "APPDIR=%~2" & shift & shift & goto :parse_args )
if /I "%~1"=="--exe"    ( set "EXENAME=%~2" & shift & shift & goto :parse_args )
shift
goto :parse_args

:apply
set "CFG=%APPDIR%\noware_defaults.cfg"
(
  echo # NoWare Workstation Installer Acceleration Defaults
  echo enable_nested_virt=%NESTED%
  echo enable_3d=%GPU3D%
  echo vram_mb=%VRAM%
) > "%CFG%" 2>nul

:: Persist user-level defaults in HKCU so both installed and portable runs pick them up
reg add "HKCU\Software\NoWare\Defaults" /v enable_nested_virt /t REG_DWORD /d %NESTED% /f >nul 2>&1
reg add "HKCU\Software\NoWare\Defaults" /v enable_3d /t REG_DWORD /d %GPU3D% /f >nul 2>&1
reg add "HKCU\Software\NoWare\Defaults" /v vram_mb /t REG_DWORD /d %VRAM% /f >nul 2>&1

:: Request High-Performance Discrete GPU (GpuPreference=2) in Windows DirectX Graphics Settings
if "%GPU3D%"=="1" (
  reg add "HKCU\Software\Microsoft\DirectX\UserGpuPreferences" /v "%APPDIR%\%EXENAME%" /t REG_SZ /d "GpuPreference=2;" /f >nul 2>&1
  reg add "HKCU\Software\Microsoft\DirectX\UserGpuPreferences" /v "%APPDIR%\nowared.exe" /t REG_SZ /d "GpuPreference=2;" /f >nul 2>&1
)

exit /b 0

@echo off
setlocal EnableExtensions
:: ============================================================================
:: NoWare Workstation — Drop-In Hyper-V Replacement Registration Script
:: ============================================================================
:: Registers NoWare as your Hyper-V replacement:
::   1. Installs PowerShell module 'NoWareHyperV' (Get-VM, New-VM, Start-VM,
::      Stop-VM, Set-VMProcessor, Set-VMMemory, Checkpoint-VM, Get-VMSnapshot,
::      Get-VMSwitch, Import-HyperVVhdx, Remove-VM) backed by noware-hyperv.exe.
::   2. Adds %APPDIR%\shims\hyperv.cmd to user PATH.
::   3. Optional (--disable-ms-hyperv, Admin): disables Microsoft Hyper-V
::      hypervisor launch (bcdedit /set hypervisorlaunchtype off) so NoWare's
::      Ring-0 VT-x/EPT + Nested VT-x + Shadow EPT02 driver owns bare-metal VT-x.
::   4. Clean rollback: register_hyperv_replacement.cmd --uninstall [--restore-ms-hyperv]

set "APPDIR=%~dp0"
if "%APPDIR:~-1%"=="\" set "APPDIR=%APPDIR:~0,-1%"
set "DISABLE_MS_HV=0"
set "RESTORE_MS_HV=0"
set "UNINSTALL=0"

:parse
if "%~1"=="" goto :run
if /I "%~1"=="--appdir" ( set "APPDIR=%~2" & shift & shift & goto :parse )
if /I "%~1"=="--disable-ms-hyperv" ( set "DISABLE_MS_HV=1" & shift & goto :parse )
if /I "%~1"=="--restore-ms-hyperv" ( set "RESTORE_MS_HV=1" & shift & goto :parse )
if /I "%~1"=="--uninstall" ( set "UNINSTALL=1" & shift & goto :parse )
shift
goto :parse

:run
set "HV_EXE=%APPDIR%\noware-hyperv.exe"
if not exist "%HV_EXE%" set "HV_EXE=%APPDIR%\build\noware-hyperv.exe"
set "SHIM_DIR=%APPDIR%\shims"
set "PS5_MOD=%USERPROFILE%\Documents\WindowsPowerShell\Modules\NoWareHyperV"
set "PS7_MOD=%USERPROFILE%\Documents\PowerShell\Modules\NoWareHyperV"

if "%UNINSTALL%"=="1" (
  if exist "%SHIM_DIR%\hyperv.cmd" del /F /Q "%SHIM_DIR%\hyperv.cmd" >nul 2>&1
  if exist "%PS5_MOD%" rmdir /S /Q "%PS5_MOD%" >nul 2>&1
  if exist "%PS7_MOD%" rmdir /S /Q "%PS7_MOD%" >nul 2>&1
  reg delete "HKCU\Software\NoWare\HyperVReplacement" /f >nul 2>&1
  if "%RESTORE_MS_HV%"=="1" (
    bcdedit /set hypervisorlaunchtype auto >nul 2>&1
    sc config vmcompute start= demand >nul 2>&1
    sc config vmms start= demand >nul 2>&1
  )
  echo [NoWare] Hyper-V replacement uninstalled.
  exit /b 0
)

mkdir "%SHIM_DIR%" >nul 2>&1
(
  echo @echo off
  echo "%HV_EXE%" %%*
) > "%SHIM_DIR%\hyperv.cmd"

:: Install PowerShell Hyper-V Replacement Module (PS 5.1 + PS 7+)
for %%M in ("%PS5_MOD%" "%PS7_MOD%") do (
  mkdir %%M >nul 2>&1
  (
    echo # NoWare Hyper-V Replacement PowerShell Module
    echo $script:NoWareHvExe = "%HV_EXE%"
    echo function Get-VM { param([string]$Name^) ^& $script:NoWareHvExe get-vm }
    echo function New-VM { param([string]$Name, [int]$MemoryMB=2048, [int]$ProcessorCount=2, [string]$VHDPath="", [switch]$NestedVirt^)
    echo   $a = @("new-vm", $Name, "--mem", $MemoryMB, "--vcpus", $ProcessorCount^)
    echo   if ($VHDPath^) { $a += @("--vhd", $VHDPath^) }
    echo   if ($NestedVirt^) { $a += "--nested" }
    echo   ^& $script:NoWareHvExe @a
    echo }
    echo function Start-VM { param([string]$Name, [switch]$Headless^) if ($Headless^) { ^& $script:NoWareHvExe start-vm $Name --headless } else { ^& $script:NoWareHvExe start-vm $Name } }
    echo function Stop-VM { param([string]$Name^) ^& $script:NoWareHvExe stop-vm $Name }
    echo function Remove-VM { param([string]$Name^) ^& $script:NoWareHvExe remove-vm $Name }
    echo function Set-VMProcessor { param([string]$VMName, [int]$Count=2, [bool]$ExposeVirtualizationExtensions=$true^) ^& $script:NoWareHvExe set-vmprocessor $VMName --count $Count --expose-virt ([int]$ExposeVirtualizationExtensions^) }
    echo function Set-VMMemory { param([string]$VMName, [int]$MemoryMB=2048^) ^& $script:NoWareHvExe set-vmmemory $VMName --mb $MemoryMB }
    echo function Checkpoint-VM { param([string]$Name, [string]$SnapshotName="Checkpoint"^) ^& $script:NoWareHvExe checkpoint-vm $Name $SnapshotName }
    echo function Get-VMSnapshot { param([string]$VMName^) ^& $script:NoWareHvExe get-vmsnapshot $VMName }
    echo function Get-VMSwitch { ^& $script:NoWareHvExe get-vmswitch }
    echo function Import-HyperVVhdx { param([string]$Name, [string]$Path^) ^& $script:NoWareHvExe import-vhdx $Name $Path }
    echo Export-ModuleMember -Function Get-VM,New-VM,Start-VM,Stop-VM,Remove-VM,Set-VMProcessor,Set-VMMemory,Checkpoint-VM,Get-VMSnapshot,Get-VMSwitch,Import-HyperVVhdx
  ) > "%%~M\NoWareHyperV.psm1"
)

:: Register HKCU metadata & add shims to user PATH
reg add "HKCU\Software\NoWare\HyperVReplacement" /v "Enabled" /t REG_DWORD /d 1 /f >nul 2>&1
reg add "HKCU\Software\NoWare\HyperVReplacement" /v "CliPath" /t REG_SZ /d "%HV_EXE%" /f >nul 2>&1
reg add "HKCU\Software\NoWare\HyperVReplacement" /v "ShimDir" /t REG_SZ /d "%SHIM_DIR%" /f >nul 2>&1

powershell -NoProfile -Command "$p = [Environment]::GetEnvironmentVariable('Path','User'); $s = '%SHIM_DIR%'; if (-not $p) { $p = $s } elseif (($p -split ';') -notcontains $s) { $p = $s + ';' + $p }; [Environment]::SetEnvironmentVariable('Path',$p,'User')" >nul 2>&1

if "%DISABLE_MS_HV%"=="1" (
  :: Free bare-metal Intel VT-x/EPT for NoWare Ring-0 driver by disabling Microsoft Hyper-V launch
  sc stop vmcompute >nul 2>&1
  sc stop vmms >nul 2>&1
  sc config vmcompute start= disabled >nul 2>&1
  sc config vmms start= disabled >nul 2>&1
  bcdedit /set hypervisorlaunchtype off >nul 2>&1
  reg add "HKCU\Software\NoWare\HyperVReplacement" /v "MsHyperVDisabled" /t REG_DWORD /d 1 /f >nul 2>&1
)

echo [OK] NoWare Hyper-V Replacement registered (%HV_EXE%).
exit /b 0

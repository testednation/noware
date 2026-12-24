@echo off
setlocal EnableExtensions
rem NoWare Ring-0 Driver Catalog (.cat) Generator & WHQL Attestation Packager (Windows WDK)
rem
rem Generates noware_hv.cat from driver\noware_hv.inf + noware_hv.sys using WDK Inf2Cat,
rem signs both noware_hv.sys and noware_hv.cat (test cert, EV cert, or Azure Trusted Signing),
rem and packages a Microsoft Hardware Dev Center WHQL Attestation Submission .cab!
rem
rem Usage:
rem   driver\generate_cat.cmd [x64|x86] [--pfx <cert.pfx> --pass <pw>] [--attestation-cab]

set "ARCH=%~1"
if "%ARCH%"=="" set "ARCH=x64"
set "OSLIST=10_X64,Server10_X64"
if /I "%ARCH%"=="x86" set "OSLIST=10_X86,7_X86,XP_X86"

set "PFX="
set "PASS="
set "MAKE_CAB=0"
shift
:parse_args
if "%~1"=="" goto :args_done
if /I "%~1"=="--pfx"  ( shift & set "PFX=%~1" )
if /I "%~1"=="--pass" ( shift & set "PASS=%~1" )
if /I "%~1"=="--attestation-cab" set "MAKE_CAB=1"
shift
goto :parse_args
:args_done

set "DRV_DIR=%~dp0..\build\driver"
if exist "%~dp0noware_hv.sys" set "DRV_DIR=%~dp0."

echo === NoWare Ring-0 Driver Catalog (.cat) Generation (%ARCH%) ===
echo Driver directory: %DRV_DIR%
echo Target OS list:   %OSLIST%

where inf2cat.exe >nul 2>&1
if errorlevel 1 (
  echo [NoWare] inf2cat.exe not on PATH. Run inside WDK Developer Command Prompt or call env.cmd.
  exit /b 1
)

inf2cat.exe /driver:"%DRV_DIR%" /os:%OSLIST% /verbose || exit /b 1

if not "%PFX%"=="" (
  echo === Signing noware_hv.sys and noware_hv.cat with SHA-256 + RFC3161 Timestamp ===
  signtool.exe sign /v /fd SHA256 /f "%PFX%" /p "%PASS%" /tr http://timestamp.digicert.com /td SHA256 "%DRV_DIR%\noware_hv.sys" "%DRV_DIR%\noware_hv.cat" || exit /b 1
  signtool.exe verify /kp /v "%DRV_DIR%\noware_hv.sys"
  signtool.exe verify /pa /v "%DRV_DIR%\noware_hv.cat"
)

if "%MAKE_CAB%"=="1" (
  set "DDF=%DRV_DIR%\noware_whql_%ARCH%.ddf"
  set "CAB=noware_hv_%ARCH%_attestation.cab"
  (
    echo .OPTION EXPLICIT
    echo .Set CabinetFileCountThreshold=0
    echo .Set FolderFileCountThreshold=0
    echo .Set FolderSizeThreshold=0
    echo .Set MaxCabinetSize=0
    echo .Set MaxDiskFileCount=0
    echo .Set MaxDiskSize=0
    echo .Set CompressionType=MSZIP
    echo .Set Cabinet=on
    echo .Set Compress=on
    echo .Set CabinetNameTemplate=%CAB%
    echo .Set DiskDirectoryTemplate=%DRV_DIR%
    echo .Set DestinationDir=noware_hv
    echo "%DRV_DIR%\noware_hv.sys"
    echo "%DRV_DIR%\noware_hv.inf"
    echo "%DRV_DIR%\noware_hv.cat"
  ) > "%DDF%"
  makecab.exe /f "%DDF%" || exit /b 1
  if not "%PFX%"=="" (
    signtool.exe sign /v /fd SHA256 /f "%PFX%" /p "%PASS%" /tr http://timestamp.digicert.com /td SHA256 "%DRV_DIR%\%CAB%" || exit /b 1
  )
  echo === WHQL Attestation Submission CAB Ready: %DRV_DIR%\%CAB% ===
)

endlocal
exit /b 0

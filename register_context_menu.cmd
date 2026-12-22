@echo off
setlocal
echo ============================================================================
echo  Registering "Boot with NoWare" Explorer Context Menu for ALL 15 Formats
echo ============================================================================

set "NOWARE_EXE=%~dp0NoWare-v2.9.0-x64.exe"
if not exist "%NOWARE_EXE%" set "NOWARE_EXE=%~dp0NoWare-v2.9.0-x86.exe"
if not exist "%NOWARE_EXE%" set "NOWARE_EXE=%~dp0NoWare.exe"
if not exist "%NOWARE_EXE%" set "NOWARE_EXE=%~dp0build\NoWare.exe"

set "NOWARE_ICO=%~dp0assets\noware.ico"
if not exist "%NOWARE_ICO%" set "NOWARE_ICO=%NOWARE_EXE%"

:: Register "Boot with NoWare" for ALL 15 supported VM, Disk, ISO, Mac DMG/APFS, and OVA/OVF formats!
for %%E in (.iso .dmg .vhd .vhdx .vmdk .qcow2 .vdi .raw .img .flp .vmx .vbox .ova .ovf .nwvm) do (
    reg add "HKCU\Software\Classes\SystemFileAssociations\%%E\shell\BootWithNoWare" /ve /t REG_SZ /d "Boot with NoWare" /f >nul
    reg add "HKCU\Software\Classes\SystemFileAssociations\%%E\shell\BootWithNoWare" /v "Icon" /t REG_SZ /d "%NOWARE_ICO%" /f >nul
    reg add "HKCU\Software\Classes\SystemFileAssociations\%%E\shell\BootWithNoWare\command" /ve /t REG_SZ /d "\"%NOWARE_EXE%\" --boot \"%%1\"" /f >nul
    reg add "HKCU\Software\Classes\SystemFileAssociations\%%E\shell\BareMetalWithNoWare" /ve /t REG_SZ /d "Boot as Bare Metal with NoWare" /f >nul
    reg add "HKCU\Software\Classes\SystemFileAssociations\%%E\shell\BareMetalWithNoWare" /v "Icon" /t REG_SZ /d "%NOWARE_ICO%" /f >nul
    reg add "HKCU\Software\Classes\SystemFileAssociations\%%E\shell\BareMetalWithNoWare\command" /ve /t REG_SZ /d "\"%NOWARE_EXE%\" --bare-metal \"%%1\"" /f >nul
    echo   [OK] %%E  - Boot with NoWare + Boot as Bare Metal with NoWare
)

:: Also register Docker Compose YAML & Folder entries with the NoWare icon
for %%E in (.yml .yaml) do (
    reg add "HKCU\Software\Classes\SystemFileAssociations\%%E\shell\RunWithNoWareDocker" /ve /t REG_SZ /d "Launch Docker Project with NoWare" /f >nul
    reg add "HKCU\Software\Classes\SystemFileAssociations\%%E\shell\RunWithNoWareDocker" /v "Icon" /t REG_SZ /d "%NOWARE_ICO%" /f >nul
    reg add "HKCU\Software\Classes\SystemFileAssociations\%%E\shell\RunWithNoWareDocker\command" /ve /t REG_SZ /d "\"%NOWARE_EXE%\" \"%%1\"" /f >nul
)
reg add "HKCU\Software\Classes\Directory\shell\RunWithNoWareDocker" /ve /t REG_SZ /d "Open Folder / Docker Project in NoWare" /f >nul
reg add "HKCU\Software\Classes\Directory\shell\RunWithNoWareDocker" /v "Icon" /t REG_SZ /d "%NOWARE_ICO%" /f >nul
reg add "HKCU\Software\Classes\Directory\shell\RunWithNoWareDocker\command" /ve /t REG_SZ /d "\"%NOWARE_EXE%\" \"%%1\"" /f >nul

echo.
echo [DONE] "Boot with NoWare" + "Boot as Bare Metal with NoWare" registered for all 15 formats!

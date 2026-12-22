@echo off
setlocal
set "NOWARE_EXE=%~dp0NoWare-v2.9.0-x64.exe"
if not exist "%NOWARE_EXE%" set "NOWARE_EXE=%~dp0NoWare-v2.9.0-x86.exe"
if not exist "%NOWARE_EXE%" set "NOWARE_EXE=%~dp0NoWare.exe"
if not exist "%NOWARE_EXE%" set "NOWARE_EXE=%~dp0build\NoWare.exe"
set "NOWARED_EXE=%~dp0nowared.exe"
if not exist "%NOWARED_EXE%" set "NOWARED_EXE=%~dp0build\nowared.exe"
echo ========================================================================
echo  Registering NoWare as Native Windows Docker Engine Replacement
echo ========================================================================

:: 1. Register user environment variables so Docker CLI, docker compose, VS Code,
::    and WSLReloaded automatically target NoWare!
setx DOCKER_HOST "npipe:////./pipe/docker_engine" >nul
setx DOCKER_CONTEXT "noware" >nul
setx NOWARE_BACKEND "1" >nul

:: 2. Create ~/.docker/config.json and ~/.docker/contexts/meta/noware context metadata
pwsh -NoProfile -Command "$d = Join-Path $env:USERPROFILE '.docker'; $metaDir = Join-Path $d 'contexts\meta\6e6f77617265646f636b6572636f6e7465787430303030303030303030303030'; New-Item -ItemType Directory -Force -Path $d, $metaDir | Out-Null; $cfgPath = Join-Path $d 'config.json'; Set-Content -Path $cfgPath -Value '{\"currentContext\":\"noware\"}' -Encoding Ascii; $meta = '{\"Name\":\"noware\",\"Metadata\":{\"Description\":\"NoWare Ring-0 VT-x/EPT Docker Engine Replacement\"},\"Endpoints\":{\"docker\":{\"Host\":\"npipe:////./pipe/docker_engine\",\"SkipTLSVerify\":false}}}'; Set-Content -Path (Join-Path $metaDir 'meta.json') -Value $meta -Encoding Ascii; Write-Host ('Registered Docker context [noware] at ' + $cfgPath)"

:: 3. Register NoWare Docker Engine URI and App Path in HKCU so Docker projects/tools find it
reg add "HKCU\Software\NoWare\Docker" /v "EnginePipe" /t REG_SZ /d "\\.\pipe\docker_engine" /f >nul
reg add "HKCU\Software\NoWare\Docker" /v "EngineTcp" /t REG_SZ /d "tcp://127.0.0.1:2375" /f >nul
reg add "HKCU\Software\NoWare\Docker" /v "DaemonPath" /t REG_SZ /d "%NOWARED_EXE%" /f >nul

:: 4. Register context menu for docker-compose.yml/.yaml, Folders, and VM disk/ISO files
reg add "HKCU\Software\Classes\SystemFileAssociations\.yml\shell\RunWithNoWareDocker" /ve /t REG_SZ /d "Launch Docker Project with NoWare" /f >nul
reg add "HKCU\Software\Classes\SystemFileAssociations\.yml\shell\RunWithNoWareDocker\command" /ve /t REG_SZ /d "\"%NOWARE_EXE%\" \"%%1\"" /f >nul
reg add "HKCU\Software\Classes\SystemFileAssociations\.yaml\shell\RunWithNoWareDocker" /ve /t REG_SZ /d "Launch Docker Project with NoWare" /f >nul
reg add "HKCU\Software\Classes\SystemFileAssociations\.yaml\shell\RunWithNoWareDocker\command" /ve /t REG_SZ /d "\"%NOWARE_EXE%\" \"%%1\"" /f >nul
reg add "HKCU\Software\Classes\Directory\shell\RunWithNoWareDocker" /ve /t REG_SZ /d "Open Folder / Docker Project in NoWare" /f >nul
reg add "HKCU\Software\Classes\Directory\shell\RunWithNoWareDocker\command" /ve /t REG_SZ /d "\"%NOWARE_EXE%\" \"%%1\"" /f >nul

echo.
echo [OK] NoWare is now registered as your Windows Docker Engine Replacement!
echo      - DOCKER_HOST     = npipe:////./pipe/docker_engine (and tcp://127.0.0.1:2375)
echo      - DOCKER_CONTEXT  = noware (~/.docker/config.json)
echo      - NOWARE_BACKEND  = 1 (WSLReloaded routes automatically to NoWare)
echo      - Context menu    = Right-click docker-compose.yml/.yaml or any folder to launch in NoWare!

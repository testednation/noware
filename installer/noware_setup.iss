; NoWare Workstation Inno Setup script (v2.12.3)
;
; Packages 64-bit (x64), 32-bit (x86), and Windows on ARM64 (arm64) suites:
;   - Cross-compiled, SHA-256 Authenticode test-signed Ring-0 hypervisor driver
;     (driver\noware_hv.sys with FORCE_INTEGRITY + Intel VT-x/EPT + AMD-V/SVM
;     + Nested VT-x/SVM + Shadow EPT02 on x64, runtime-gated x86 driver on
;     32-bit) + on-device machine-local test-signer (driver\test_sign_driver.cmd)
;     + WHQL catalog packager (driver\generate_cat.cmd) installed & auto-started.
;   - Drop-in Hyper-V Replacement (noware-hyperv.exe + PowerShell NoWareHyperV
;     module + Gen-2 enlightenments + VHDX differencing chains).
;   - Drop-in WSL2 Replacement (noware-wsl.exe + wsl shim + WSLg seamless GUI
;     bridge on Ring-0 VT-x/SVM + VirtIO-VSOCK + VirtIO-FS — zero Hyper-V).
;   - Hardware 3D GPU Acceleration (Direct3D 11 SVGA3D/VirGL + Vulkan Venus /
;     D3D12 interop, 256 MB VRAM) with High-Performance Discrete GPU preference.
;   - Live RAM Snapshots & Migration, USB-IP/VFIO Passthrough, SHA-256-Pinned
;     Asset Downloader, Persistent Encrypted vTPM 2.0 NVRAM, and Live MCP Diag.
;
; Compile (Inno Setup 6.7+ / 7.x):
;   ISCC /DArch=x64 installer\noware_setup.iss            -> Setup-x64 (admin)
;   ISCC /DArch=x86 installer\noware_setup.iss            -> Setup-x86 (admin, 32-bit)
;   ISCC /DArch=arm64 installer\noware_setup.iss          -> Setup-arm64 (admin, ARM64)
;   ISCC /DArch=x64 /DPerUser installer\noware_setup.iss  -> Setup-x64-PerUser
;   ISCC /DArch=x86 /DPerUser installer\noware_setup.iss  -> Setup-x86-PerUser (32-bit)
#ifndef Arch
  #define Arch "x64"
#endif
#define MyAppName "NoWare Workstation"
#define MyAppVersion "2.12.3"
#define MyAppPublisher "NoWare Hypervisor Project"
#define MyAppExeName "NoWare-v" + MyAppVersion + "-" + Arch + ".exe"
#define PayloadDir "..\build-mingw\pkg-" + Arch

[Setup]
#ifdef PerUser
AppId={{9F4C2E11-8B4A-4D7E-A2B9-31E7C5D80111}
#else
AppId={{9F4C2E11-8B4A-4D7E-A2B9-31E7C5D80110}
#endif
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} v{#MyAppVersion} ({#Arch})
AppPublisher={#MyAppPublisher}
VersionInfoVersion={#MyAppVersion}.0
VersionInfoProductName={#MyAppName}
VersionInfoProductVersion={#MyAppVersion}
#ifdef PerUser
DefaultDirName={localappdata}\Programs\NoWare
#else
DefaultDirName={autopf}\NoWare
#endif
DefaultGroupName=NoWare Workstation
AllowNoIcons=yes
#ifdef PerUser
PrivilegesRequired=lowest
#else
PrivilegesRequired=admin
#endif
MinVersion=6.1
OutputDir=..\release\v{#MyAppVersion}
#ifdef PerUser
OutputBaseFilename=NoWare-v{#MyAppVersion}-Setup-{#Arch}-PerUser
#else
OutputBaseFilename=NoWare-v{#MyAppVersion}-Setup-{#Arch}
#endif
SetupIconFile=..\assets\noware.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
#if Arch == "x64"
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
#elif Arch == "arm64"
ArchitecturesAllowed=arm64
ArchitecturesInstallIn64BitMode=arm64
#else
ArchitecturesAllowed=x86compatible
#endif

[Tasks]
Name: "desktopicon"; Description: "Create a Desktop shortcut"; GroupDescription: "Additional icons:"
Name: "contextmenu"; Description: "Add 'Boot with NoWare' + 'Boot as Bare Metal with NoWare' context menus to all 15 supported formats (.iso, .dmg, .vhd, .vhdx, .vmdk, .qcow2, .vdi, .raw, .img, .flp, .vmx, .vbox, .ova, .ovf, .nwvm)"; GroupDescription: "Integrations:"
Name: "dockerreg"; Description: "Register NoWare as Windows Docker Engine Replacement (sets DOCKER_HOST for your user)"; GroupDescription: "Drop-In System Replacements:"
#ifdef PerUser
Name: "hypervreplace"; Description: "Replace Hyper-V CLI/PowerShell with NoWare (installs NoWareHyperV PowerShell module & hyperv shim; per-user does not modify bcdedit)"; GroupDescription: "Drop-In System Replacements:"
#else
Name: "hypervreplace"; Description: "Replace Microsoft Hyper-V with NoWare (installs PowerShell NoWareHyperV cmdlets, hyperv CLI shim, and disables Microsoft Hyper-V hypervisor launch so Ring-0 VT-x/SVM is free)"; GroupDescription: "Drop-In System Replacements:"
#endif
Name: "wslreplace"; Description: "Replace WSL2 with NoWare WSL Engine (registers wsl CLI shim + WSLg seamless GUI on Ring-0 VT-x/SVM + VirtIO-VSOCK/FS — zero Hyper-V required)"; GroupDescription: "Drop-In System Replacements:"
Name: "gpuaccel"; Description: "Enable Hardware 3D GPU Acceleration (Direct3D 11 SVGA3D/VirGL + Vulkan Venus/D3D12, 256 MB VRAM) and assign High-Performance discrete GPU in Windows Graphics Settings"; GroupDescription: "Hypervisor & Hardware Acceleration:"
Name: "nestedvirt"; Description: "Enable Nested Virtualization (Intel VT-x/EPT + AMD-V/SVM + Shadow EPT02 / WHPX) by default for VMs"; GroupDescription: "Hypervisor & Hardware Acceleration:"
#ifdef PerUser
Name: "driverinstall"; Description: "Install the NoWare Ring-0 hypervisor driver service (needs Administrator - per-user install will explain and skip; driver files are still copied to the driver folder)"; GroupDescription: "Hypervisor & Hardware Acceleration:"; Flags: unchecked
#else
Name: "driverinstall"; Description: "Install and auto-start the NoWare Ring-0 VT-x/EPT + AMD-V/SVM driver service on boot (gracefully falls back to WHPX/Soft-x86 if blocked by Secure Boot/DSE)"; GroupDescription: "Hypervisor & Hardware Acceleration:"
Name: "drivertestsign"; Description: "Activate Windows Test Signing Mode & test-sign driver locally on this PC (notifies before activating; signs noware_hv.sys, deletes private key, runs bcdedit /set testsigning on - requires Secure Boot off + reboot)"; GroupDescription: "Hypervisor & Hardware Acceleration:"
Name: "whpxenable"; Description: "Enable Windows Hypervisor Platform (WHPX) feature for Hyper-V coexistence instead of replacing Hyper-V (optional; may require reboot)"; GroupDescription: "Hypervisor & Hardware Acceleration:"; Flags: unchecked
#endif

[Files]
Source: "{#PayloadDir}\{#MyAppExeName}"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\nowared.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-cli.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-vmrun.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-vboxmanage.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-hyperv.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-wsl.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-mcp.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-guest-agent.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-img.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\test_live_hardware.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\test_devices.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\test_functional.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\latest.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\live-hardware.md"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "{#PayloadDir}\roadmap.md"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "{#PayloadDir}\devices.md"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "..\assets\noware.ico"; DestDir: "{app}\assets"; Flags: ignoreversion
Source: "{#PayloadDir}\driver\noware_hv.sys"; DestDir: "{app}\driver"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#PayloadDir}\driver\noware_hv.inf"; DestDir: "{app}\driver"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#PayloadDir}\driver\install_driver.cmd"; DestDir: "{app}\driver"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#PayloadDir}\driver\install_autostart.cmd"; DestDir: "{app}\driver"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#PayloadDir}\driver\uninstall_driver.cmd"; DestDir: "{app}\driver"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#PayloadDir}\driver\driver_ctl.cmd"; DestDir: "{app}\driver"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#PayloadDir}\driver\test_sign_driver.cmd"; DestDir: "{app}\driver"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#PayloadDir}\driver\generate_cat.cmd"; DestDir: "{app}\driver"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#PayloadDir}\driver\noware_hv.cat.json"; DestDir: "{app}\driver"; Flags: ignoreversion skipifsourcedoesntexist
Source: "{#PayloadDir}\driver\noware_test.cer"; DestDir: "{app}\driver"; Flags: ignoreversion skipifsourcedoesntexist
Source: "..\register_context_menu.cmd"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\register_docker_replacement.cmd"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\register_hyperv_replacement.cmd"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\register_wsl_replacement.cmd"; DestDir: "{app}"; Flags: ignoreversion
Source: "configure_accel.cmd"; DestDir: "{app}"; Flags: ignoreversion

[Registry]
; Assign High-Performance discrete GPU (GpuPreference=2) in Windows Graphics Settings
Root: HKCU; Subkey: "Software\Microsoft\DirectX\UserGpuPreferences"; ValueType: string; ValueName: "{app}\{#MyAppExeName}"; ValueData: "GpuPreference=2;"; Tasks: gpuaccel; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Microsoft\DirectX\UserGpuPreferences"; ValueType: string; ValueName: "{app}\nowared.exe"; ValueData: "GpuPreference=2;"; Tasks: gpuaccel; Flags: uninsdeletevalue
; Persist NoWare acceleration defaults for GUI & CLI first launch
Root: HKCU; Subkey: "Software\NoWare\Defaults"; ValueType: dword; ValueName: "enable_3d"; ValueData: "1"; Tasks: gpuaccel; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\NoWare\Defaults"; ValueType: dword; ValueName: "enable_3d"; ValueData: "0"; Tasks: not gpuaccel; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\NoWare\Defaults"; ValueType: dword; ValueName: "vram_mb"; ValueData: "256"; Tasks: gpuaccel; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\NoWare\Defaults"; ValueType: dword; ValueName: "enable_nested_virt"; ValueData: "1"; Tasks: nestedvirt; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\NoWare\Defaults"; ValueType: dword; ValueName: "enable_nested_virt"; ValueData: "0"; Tasks: not nestedvirt; Flags: uninsdeletevalue

[Icons]
Name: "{group}\NoWare Workstation v{#MyAppVersion} ({#Arch})"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\assets\noware.ico"
Name: "{group}\NoWare WSL2 Terminal"; Filename: "{cmd}"; Parameters: "/k """"{app}\noware-wsl.exe"" --status"""; IconFilename: "{app}\assets\noware.ico"
Name: "{group}\NoWare Hyper-V Manager CLI"; Filename: "{cmd}"; Parameters: "/k """"{app}\noware-hyperv.exe"" status"""; IconFilename: "{app}\assets\noware.ico"
Name: "{group}\NoWare Hardware & Driver Status"; Filename: "{cmd}"; Parameters: "/k """"{app}\noware-cli.exe"" status"""; IconFilename: "{app}\assets\noware.ico"
Name: "{group}\NoWare Live Hardware Boot Test Guide"; Filename: "{app}\docs\live-hardware.md"
Name: "{autodesktop}\NoWare Workstation v{#MyAppVersion}"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\assets\noware.ico"; Tasks: desktopicon

[Run]
Filename: "{cmd}"; Parameters: "/c ""{app}\register_context_menu.cmd"""; Tasks: contextmenu; Flags: runhidden waituntilterminated
Filename: "{cmd}"; Parameters: "/c ""{app}\register_docker_replacement.cmd"""; Tasks: dockerreg; Flags: runhidden waituntilterminated
#ifdef PerUser
Filename: "{cmd}"; Parameters: "/c ""{app}\register_hyperv_replacement.cmd"" --appdir ""{app}"""; Tasks: hypervreplace; Flags: runhidden waituntilterminated
#else
Filename: "{cmd}"; Parameters: "/c ""{app}\register_hyperv_replacement.cmd"" --appdir ""{app}"" --disable-ms-hyperv"; Tasks: hypervreplace and (not whpxenable); Flags: runhidden waituntilterminated
Filename: "{cmd}"; Parameters: "/c ""{app}\register_hyperv_replacement.cmd"" --appdir ""{app}"""; Tasks: hypervreplace and whpxenable; Flags: runhidden waituntilterminated
#endif
Filename: "{cmd}"; Parameters: "/c ""{app}\register_wsl_replacement.cmd"" --appdir ""{app}"""; Tasks: wslreplace; Flags: runhidden waituntilterminated
Filename: "{cmd}"; Parameters: "/c ""{app}\configure_accel.cmd"" --nested 1 --gpu3d 1 --vram 256 --appdir ""{app}"" --exe ""{#MyAppExeName}"""; Tasks: nestedvirt and gpuaccel; Flags: runhidden waituntilterminated
Filename: "{cmd}"; Parameters: "/c ""{app}\configure_accel.cmd"" --nested 1 --gpu3d 0 --vram 128 --appdir ""{app}"" --exe ""{#MyAppExeName}"""; Tasks: nestedvirt and (not gpuaccel); Flags: runhidden waituntilterminated
Filename: "{cmd}"; Parameters: "/c ""{app}\configure_accel.cmd"" --nested 0 --gpu3d 1 --vram 256 --appdir ""{app}"" --exe ""{#MyAppExeName}"""; Tasks: (not nestedvirt) and gpuaccel; Flags: runhidden waituntilterminated
Filename: "{cmd}"; Parameters: "/c ""{app}\configure_accel.cmd"" --nested 0 --gpu3d 0 --vram 128 --appdir ""{app}"" --exe ""{#MyAppExeName}"""; Tasks: (not nestedvirt) and (not gpuaccel); Flags: runhidden waituntilterminated
#ifdef PerUser
Filename: "{cmd}"; Parameters: "/c echo Per-user install: the ring-0 driver service needs Administrator, so it was NOT installed. Driver files are in {app}\driver - run install_driver.cmd or test_sign_driver.cmd as Administrator later if you want it. & pause"; Tasks: driverinstall; Flags: waituntilterminated
#else
Filename: "{cmd}"; Parameters: "/c ""{app}\driver\install_driver.cmd"" --auto --self-sign --enable-testsigning --non-interactive"; Tasks: driverinstall; Check: ShouldActivateTestMode; Flags: runhidden waituntilterminated
Filename: "{cmd}"; Parameters: "/c ""{app}\driver\install_driver.cmd"" --auto --trust-cert --non-interactive"; Tasks: driverinstall; Check: ShouldSkipTestMode; Flags: runhidden waituntilterminated
Filename: "{cmd}"; Parameters: "/c ""{app}\driver\test_sign_driver.cmd"" --self-sign --enable-testsigning --non-interactive"; Tasks: not driverinstall; Check: ShouldActivateTestMode; Flags: runhidden waituntilterminated
Filename: "{sys}\dism.exe"; Parameters: "/Online /Enable-Feature /FeatureName:HypervisorPlatform /All /NoRestart"; Tasks: whpxenable; Flags: runhidden waituntilterminated
#endif
Filename: "{app}\{#MyAppExeName}"; Description: "Launch NoWare Workstation v{#MyAppVersion}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{cmd}"; Parameters: "/c ""{app}\register_wsl_replacement.cmd"" --appdir ""{app}"" --uninstall"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveNoWareWSL"
Filename: "{cmd}"; Parameters: "/c ""{app}\register_hyperv_replacement.cmd"" --appdir ""{app}"" --uninstall"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveNoWareHyperV"
#ifndef PerUser
Filename: "{cmd}"; Parameters: "/c ""{app}\driver\uninstall_driver.cmd"" --remove-cert"; Flags: runhidden waituntilterminated; RunOnceId: "RemoveNoWareHV"
#endif

[UninstallDelete]
Type: files; Name: "{app}\noware_defaults.cfg"
Type: filesandordirs; Name: "{app}\shims"

#ifndef PerUser
[Code]
var
  TestModeApproved: Boolean;
  TestModePrompted: Boolean;

procedure InitializeWizard;
begin
  TestModeApproved := False;
  TestModePrompted := False;
end;

function ShouldActivateTestMode: Boolean;
begin
  Result := WizardIsTaskSelected('drivertestsign') and TestModeApproved;
end;

function ShouldSkipTestMode: Boolean;
begin
  Result := not ShouldActivateTestMode;
end;

function UpdateReadyMemo(Space, NewLine, MemoUserInfoInfo, MemoDirInfo, MemoTypeInfo,
  MemoComponentsInfo, MemoGroupInfo, MemoTasksInfo: String): String;
var
  S: String;
begin
  S := '';
  if MemoUserInfoInfo <> '' then S := S + MemoUserInfoInfo + NewLine + NewLine;
  if MemoDirInfo <> '' then S := S + MemoDirInfo + NewLine + NewLine;
  if MemoTypeInfo <> '' then S := S + MemoTypeInfo + NewLine + NewLine;
  if MemoComponentsInfo <> '' then S := S + MemoComponentsInfo + NewLine + NewLine;
  if MemoGroupInfo <> '' then S := S + MemoGroupInfo + NewLine + NewLine;
  if MemoTasksInfo <> '' then S := S + MemoTasksInfo + NewLine + NewLine;
  if WizardIsTaskSelected('drivertestsign') then
    S := S + 'Windows Test Signing Mode Notification:' + NewLine +
      Space + 'Setup will activate Windows Test Signing Mode (bcdedit /set testsigning on)' + NewLine +
      Space + 'and test-sign noware_hv.sys locally (confirmation shown before activation; reboot required).' + NewLine;
  Result := S;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var
  Msg: String;
begin
  Result := True;
  if (CurPageID = wpReady) and WizardIsTaskSelected('drivertestsign') then
  begin
    Msg :=
      'Windows Test Signing Mode Notification' + #13#10 + #13#10 +
      'NoWare Workstation is about to activate Windows Test Signing Mode (bcdedit /set testsigning on) so Windows can load the Ring-0 hypervisor driver (noware_hv.sys).' + #13#10 + #13#10 +
      'What Setup will do:' + #13#10 +
      '  1. Generate a one-time machine-local certificate, sign noware_hv.sys (SHA-256 + page hashes), trust the public cert, and immediately delete the private key.' + #13#10 +
      '  2. Enable Windows Test Signing Mode via bcdedit (a small "Test Mode" watermark will appear in the bottom-right corner of the desktop).' + #13#10 +
      '  3. Prompt to restart Windows when setup completes (UEFI Secure Boot and Memory Integrity/HVCI must be OFF for Windows to load the Ring-0 driver).' + #13#10 +
      '  4. You can turn Test Mode off anytime via: bcdedit /set testsigning off' + #13#10 + #13#10 +
      'Activate Windows Test Signing Mode now?' + #13#10 +
      '(Choose No to continue installing WITHOUT activating Test Mode - NoWare will fall back to WHPX / Software x86.)';
    case SuppressibleMsgBox(Msg, mbConfirmation, MB_YESNOCANCEL, IDYES) of
      IDYES:
        begin
          TestModeApproved := True;
          TestModePrompted := True;
        end;
      IDNO:
        begin
          TestModeApproved := False;
          TestModePrompted := True;
        end;
      IDCANCEL:
        Result := False;
    end;
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssInstall) and (not TestModePrompted) then
  begin
    if WizardSilent and WizardIsTaskSelected('drivertestsign') then
      TestModeApproved := True;
  end;
end;

function NeedRestart: Boolean;
begin
  Result := TestModeApproved;
end;
#endif

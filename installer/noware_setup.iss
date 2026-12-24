; NoWare Workstation Inno Setup script (v2.8.0)
;
; Packages the REAL portable-suite payload produced by build_mingw.sh
; (build-mingw\pkg-x64 / pkg-x86), including the cross-compiled ring-0
; driver (driver\noware_hv.sys, UNSIGNED, not load-tested). Installing
; the driver service is an UNCHECKED task; the installer never enables
; test-signing or changes code-signing settings. WHPX and the XP SP3
; edition are not in this installer (XP ships portable-only).
;
; Compile (Inno Setup 6.7+ / 7.x):
;   ISCC /DArch=x64 installer\noware_setup.iss            -> Setup-x64 (admin)
;   ISCC /DArch=x86 installer\noware_setup.iss            -> Setup-x86 (admin)
;   ISCC /DArch=x64 /DPerUser installer\noware_setup.iss  -> Setup-x64-PerUser
;   ISCC /DArch=x86 /DPerUser installer\noware_setup.iss  -> Setup-x86-PerUser
; PerUser installs to %LocalAppData%\Programs\NoWare with NO admin
; (PrivilegesRequired=lowest); context menus are per-user (HKCU). The
; driver files still ship in driver\, but installing the driver SERVICE
; needs admin, so the per-user driver task explains and skips gracefully.
#ifndef Arch
  #define Arch "x64"
#endif
#define MyAppName "NoWare Workstation"
#define MyAppVersion "2.8.0"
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
#else
ArchitecturesAllowed=x86compatible
#endif

[Tasks]
Name: "desktopicon"; Description: "Create a Desktop shortcut"; GroupDescription: "Additional icons:"
Name: "contextmenu"; Description: "Add 'Boot with NoWare' + 'Boot as Bare Metal with NoWare' context menus to all 15 supported formats (.iso, .dmg, .vhd, .vhdx, .vmdk, .qcow2, .vdi, .raw, .img, .flp, .vmx, .vbox, .ova, .ovf, .nwvm)"; GroupDescription: "Integrations:"
Name: "dockerreg"; Description: "Register NoWare as Windows Docker Engine Replacement (sets DOCKER_HOST for your user)"; GroupDescription: "Integrations:"; Flags: unchecked
#ifdef PerUser
Name: "driverinstall"; Description: "Install the NoWare ring-0 driver service (needs Administrator - per-user install will explain and skip; driver files are still copied to the driver folder)"; GroupDescription: "Integrations:"; Flags: unchecked
#else
Name: "driverinstall"; Description: "Install and auto-start the NoWare ring-0 hypervisor driver service on boot (UNSIGNED unless self-signed; gracefully falls back to WHPX/Soft-x86 if blocked by Secure Boot/DSE)"; GroupDescription: "Integrations:"
#endif

[Files]
Source: "{#PayloadDir}\{#MyAppExeName}"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\nowared.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-cli.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-vmrun.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-vboxmanage.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-mcp.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-guest-agent.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\noware-img.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\test_live_hardware.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\test_devices.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\latest.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\live-hardware.md"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "{#PayloadDir}\roadmap.md"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "{#PayloadDir}\devices.md"; DestDir: "{app}\docs"; Flags: ignoreversion
Source: "..\assets\noware.ico"; DestDir: "{app}\assets"; Flags: ignoreversion
Source: "{#PayloadDir}\driver\noware_hv.sys"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "{#PayloadDir}\driver\noware_hv.inf"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "{#PayloadDir}\driver\install_driver.cmd"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "{#PayloadDir}\driver\install_autostart.cmd"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "{#PayloadDir}\driver\uninstall_driver.cmd"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "{#PayloadDir}\driver\driver_ctl.cmd"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "..\register_context_menu.cmd"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\register_docker_replacement.cmd"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\NoWare Workstation v{#MyAppVersion} ({#Arch})"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\assets\noware.ico"
Name: "{group}\NoWare Live Hardware Boot Test Guide"; Filename: "{app}\docs\live-hardware.md"
Name: "{autodesktop}\NoWare Workstation v{#MyAppVersion}"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\assets\noware.ico"; Tasks: desktopicon

[Run]
Filename: "{cmd}"; Parameters: "/c ""{app}\register_context_menu.cmd"""; Tasks: contextmenu; Flags: runhidden waituntilterminated
Filename: "{cmd}"; Parameters: "/c ""{app}\register_docker_replacement.cmd"""; Tasks: dockerreg; Flags: runhidden waituntilterminated
#ifdef PerUser
Filename: "{cmd}"; Parameters: "/c echo Per-user install: the ring-0 driver service needs Administrator, so it was NOT installed. Driver files are in {app}\driver - run install_driver.cmd as Administrator later if you want it (UNSIGNED driver; see README). & pause"; Tasks: driverinstall; Flags: waituntilterminated
#else
Filename: "{cmd}"; Parameters: "/c ""{app}\driver\install_driver.cmd"" --auto --non-interactive"; Tasks: driverinstall; Flags: runhidden waituntilterminated
#endif
Filename: "{app}\{#MyAppExeName}"; Description: "Launch NoWare Workstation v{#MyAppVersion}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{cmd}"; Parameters: "/c sc stop NoWareHV & sc delete NoWareHV & del /F /Q ""%SystemRoot%\System32\drivers\noware_hv.sys"""; Flags: runhidden waituntilterminated; RunOnceId: "RemoveNoWareHV"

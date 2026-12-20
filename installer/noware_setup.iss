; NoWare Workstation Inno Setup script (v2.6.0)
;
; Packages the REAL portable-suite payload produced by build_mingw.sh
; (build-mingw\pkg-x64 / pkg-x86). It does NOT bundle the ring-0 driver
; (noware_hv.sys), the Windows XP SP3 edition, or WHPX — those need an
; MSVC/WDK build (build.cmd / build_x86_xp.cmd) and are not in this package.
;
; Compile (Inno Setup 6.7+ / 7.x):
;   ISCC /DArch=x64 installer\noware_setup.iss   -> NoWare-v2.6.0-Setup-x64.exe
;   ISCC /DArch=x86 installer\noware_setup.iss   -> NoWare-v2.6.0-Setup-x86.exe
#ifndef Arch
  #define Arch "x64"
#endif
#define MyAppName "NoWare Workstation"
#define MyAppVersion "2.6.0"
#define MyAppPublisher "NoWare Hypervisor Project"
#define MyAppExeName "NoWare-v" + MyAppVersion + "-" + Arch + ".exe"
#define PayloadDir "..\build-mingw\pkg-" + Arch

[Setup]
AppId={{9F4C2E11-8B4A-4D7E-A2B9-31E7C5D80110}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} v{#MyAppVersion} ({#Arch})
AppPublisher={#MyAppPublisher}
VersionInfoVersion={#MyAppVersion}.0
VersionInfoProductName={#MyAppName}
VersionInfoProductVersion={#MyAppVersion}
DefaultDirName={autopf}\NoWare
DefaultGroupName=NoWare Workstation
AllowNoIcons=yes
PrivilegesRequired=admin
MinVersion=6.1
OutputDir=..\release\v{#MyAppVersion}
OutputBaseFilename=NoWare-v{#MyAppVersion}-Setup-{#Arch}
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
Source: "..\register_context_menu.cmd"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\register_docker_replacement.cmd"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\NoWare Workstation v{#MyAppVersion} ({#Arch})"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\assets\noware.ico"
Name: "{group}\NoWare Live Hardware Boot Test Guide"; Filename: "{app}\docs\live-hardware.md"
Name: "{autodesktop}\NoWare Workstation v{#MyAppVersion}"; Filename: "{app}\{#MyAppExeName}"; IconFilename: "{app}\assets\noware.ico"; Tasks: desktopicon

[Run]
Filename: "{cmd}"; Parameters: "/c ""{app}\register_context_menu.cmd"""; Tasks: contextmenu; Flags: runhidden waituntilterminated
Filename: "{cmd}"; Parameters: "/c ""{app}\register_docker_replacement.cmd"""; Tasks: dockerreg; Flags: runhidden waituntilterminated
Filename: "{app}\{#MyAppExeName}"; Description: "Launch NoWare Workstation v{#MyAppVersion}"; Flags: nowait postinstall skipifsilent

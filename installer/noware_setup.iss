#define MyAppName "NoWare Workstation"
#define MyAppVersion "2.4.0"
#define MyAppPublisher "NoWare Hypervisor Project"
#define MyAppExeName "NoWare-v2.4.0-x64.exe"

[Setup]
AppId={{9F4C2E11-8B4A-4D7E-A2B9-31E7C5D80110}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
DefaultDirName={autopf}\NoWare
DefaultGroupName=NoWare Workstation
AllowNoIcons=yes
OutputDir=..\release\v2.4.0
OutputBaseFilename=NoWare-v2.4.0-Setup
SetupIconFile=..\assets\noware.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible x86compatible
ArchitecturesInstallIn64BitMode=x64compatible

[Tasks]
Name: "desktopicon"; Description: "Create a Desktop shortcut"; GroupDescription: "Additional icons:"
Name: "contextmenu"; Description: "Add 'Boot with NoWare' context menu to all 15 supported formats (.iso, .dmg, .vhd, .vhdx, .vmdk, .qcow2, .vdi, .raw, .img, .flp, .vmx, .vbox, .ova, .ovf, .nwvm)"; GroupDescription: "Integrations:"
Name: "dockerreg"; Description: "Register NoWare as Windows Docker Engine Replacement"; GroupDescription: "Integrations:"

[Files]
Source: "..\build\NoWare.exe"; DestDir: "{app}"; DestName: "NoWare-v2.4.0-x64.exe"; Check: Is64BitInstallMode; Flags: ignoreversion
Source: "..\build\nowared.exe"; DestDir: "{app}"; Check: Is64BitInstallMode; Flags: ignoreversion
Source: "..\build\noware-cli.exe"; DestDir: "{app}"; Check: Is64BitInstallMode; Flags: ignoreversion
Source: "..\build\noware-vmrun.exe"; DestDir: "{app}"; Check: Is64BitInstallMode; Flags: ignoreversion
Source: "..\build\noware-vboxmanage.exe"; DestDir: "{app}"; Check: Is64BitInstallMode; Flags: ignoreversion
Source: "..\build\noware-mcp.exe"; DestDir: "{app}"; Check: Is64BitInstallMode; Flags: ignoreversion
Source: "..\build\noware-guest-agent.exe"; DestDir: "{app}"; Check: Is64BitInstallMode; Flags: ignoreversion
Source: "..\build\noware-img.exe"; DestDir: "{app}"; Check: Is64BitInstallMode; Flags: ignoreversion
Source: "..\build\driver\noware_hv.sys"; DestDir: "{app}\driver"; Check: Is64BitInstallMode; Flags: ignoreversion
Source: "..\build\x86\NoWare.exe"; DestDir: "{app}\x86"; DestName: "NoWare-v2.4.0-x86.exe"; Flags: ignoreversion
Source: "..\build\x86\nowared.exe"; DestDir: "{app}\x86"; Flags: ignoreversion
Source: "..\build\x86\noware-cli.exe"; DestDir: "{app}\x86"; Flags: ignoreversion
Source: "..\build\x86\noware-vmrun.exe"; DestDir: "{app}\x86"; Flags: ignoreversion
Source: "..\build\x86\noware-vboxmanage.exe"; DestDir: "{app}\x86"; Flags: ignoreversion
Source: "..\build\x86\noware-mcp.exe"; DestDir: "{app}\x86"; Flags: ignoreversion
Source: "..\build\x86\noware-guest-agent.exe"; DestDir: "{app}\x86"; Flags: ignoreversion
Source: "..\build\x86\noware-img.exe"; DestDir: "{app}\x86"; Flags: ignoreversion
Source: "..\build\xp\NoWare-XP.exe"; DestDir: "{app}\xp"; DestName: "NoWare-v2.4.0-XP-x86.exe"; Flags: ignoreversion
Source: "..\build\xp\noware-img-xp.exe"; DestDir: "{app}\xp"; DestName: "noware-img-v2.4.0-XP-x86.exe"; Flags: ignoreversion
Source: "..\assets\noware.ico"; DestDir: "{app}\assets"; Flags: ignoreversion
Source: "..\register_docker_replacement.cmd"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\register_context_menu.cmd"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\NoWare Workstation v2.4.0 (x64)"; Filename: "{app}\NoWare-v2.4.0-x64.exe"; IconFilename: "{app}\assets\noware.ico"; Check: Is64BitInstallMode
Name: "{group}\NoWare Workstation v2.4.0 (32-bit x86)"; Filename: "{app}\x86\NoWare-v2.4.0-x86.exe"; IconFilename: "{app}\assets\noware.ico"
Name: "{group}\NoWare Workstation v2.4.0 (Windows XP SP3)"; Filename: "{app}\xp\NoWare-v2.4.0-XP-x86.exe"; IconFilename: "{app}\assets\noware.ico"
Name: "{autodesktop}\NoWare Workstation v2.4.0"; Filename: "{app}\NoWare-v2.4.0-x64.exe"; IconFilename: "{app}\assets\noware.ico"; Tasks: desktopicon; Check: Is64BitInstallMode

[Run]
Filename: "{cmd}"; Parameters: "/c ""{app}\register_context_menu.cmd"""; Tasks: contextmenu; Flags: runhidden
Filename: "{cmd}"; Parameters: "/c ""{app}\register_docker_replacement.cmd"""; Tasks: dockerreg; Flags: runhidden
Filename: "{app}\NoWare-v2.4.0-x64.exe"; Description: "Launch NoWare Workstation v2.4.0"; Check: Is64BitInstallMode; Flags: nowait postinstall skipifsilent

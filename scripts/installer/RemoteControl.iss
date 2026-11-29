#define AppName "远程控制"
#define AppVersion "1.0.0"
#define AppPublisher "RemoteControl.WinUI"

#ifndef PayloadDir
  #error PayloadDir must point to the published WinUI client directory.
#endif
#ifndef OutputDir
  #error OutputDir must point to the temporary installer output directory.
#endif

[Setup]
AppId={{3C70D68D-8BD6-4F29-AC6E-5266AA9983CF}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
DefaultDirName={localappdata}\Programs\RemoteControl
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
UsePreviousAppDir=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
SetupIconFile={#PayloadDir}\Assets\RemoteControl.ico
UninstallDisplayIcon={app}\RemoteControl.WinUI.exe
UninstallDisplayName={#AppName}
OutputDir={#OutputDir}
OutputBaseFilename=install
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
ShowLanguageDialog=no
CloseApplications=yes
RestartApplications=no
SetupLogging=yes
Uninstallable=yes
CreateUninstallRegKey=yes
VersionInfoVersion=1.0.0.0
VersionInfoCompany={#AppPublisher}
VersionInfoDescription=远程控制安装程序
VersionInfoProductName={#AppName}
VersionInfoProductVersion={#AppVersion}

[Languages]
Name: "chinesesimplified"; MessagesFile: "compiler:Default.isl,Languages\ChineseSimplified.isl"

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; GroupDescription: "附加快捷方式："; Flags: unchecked

[Files]
Source: "{#PayloadDir}\*"; DestDir: "{app}"; Excludes: "*.pdb"; Flags: ignoreversion recursesubdirs createallsubdirs

[InstallDelete]
; Remove only the two helper files created by the prior script-based installer.
Type: files; Name: "{app}\uninstall.ps1"
Type: files; Name: "{app}\.install-manifest.json"

[Registry]
; Clean the legacy Apps & Features entry; Inno creates its own uninstall registration.
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Uninstall\RemoteControl"; Flags: deletekey

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\RemoteControl.WinUI.exe"
Name: "{autoprograms}\Uninstall {#AppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\RemoteControl.WinUI.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\RemoteControl.WinUI.exe"; Description: "启动远程控制"; Flags: nowait postinstall skipifsilent

; 沿用 v2 安装标识。只在隔离目录试装，不发布或执行在线更新。
[Setup]
AppId={{19AE0DAF-53F0-4695-8EE2-9FE8A091B225}
AppName=CommTool
AppVersion={#Version}
AppPublisher=heropml
DefaultDirName={autopf}\CommTool
DefaultGroupName=CommTool
UninstallDisplayIcon={app}\CommTool.exe
SetupIconFile={#Icon}
OutputDir={#Dest}
OutputBaseFilename={#Artifact}
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
WizardStyle=modern
DisableDirPage=no
AllowNoIcons=yes
Compression=lzma2/fast
SolidCompression=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
#if FileExists(CompilerPath + "Languages\ChineseSimplified.isl")
Name: "chinesesimp"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"
#endif
#if FileExists(CompilerPath + "Languages\ChineseTraditional.isl")
Name: "chinesetrad"; MessagesFile: "compiler:Languages\ChineseTraditional.isl"
#endif

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#Payload}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\CommTool"; Filename: "{app}\CommTool.exe"
Name: "{group}\{cm:UninstallProgram,CommTool}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\CommTool"; Filename: "{app}\CommTool.exe"; Tasks: desktopicon

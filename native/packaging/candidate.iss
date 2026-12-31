; 内部候选的独立安装标识和目录。不得指向正式版 AppId 或发布目录。
[Setup]
AppId={{13991FD8-D7D0-4ABD-8A40-A88FA97D803F}
AppName=CommTool Qt6 Candidate
AppVersion={#Version}
AppPublisher=MG_Project
DefaultDirName={autopf}\CommToolQt6-Candidate
DefaultGroupName=CommTool Qt6 Candidate
UninstallDisplayIcon={app}\CommToolQt6.exe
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
Name: "{group}\CommTool Qt6 Candidate"; Filename: "{app}\CommToolQt6.exe"
Name: "{group}\{cm:UninstallProgram,CommTool Qt6 Candidate}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\CommTool Qt6 Candidate"; Filename: "{app}\CommToolQt6.exe"; Tasks: desktopicon

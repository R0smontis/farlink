; Farlink Flutter Windows installer (Inno Setup 7.0.2+).
;
; Compile with:
;   ISCC.exe --define=AppVersion=1.8.0-beta.8 --define=VersionNumeric=1.8.0.8
;     --define=PayloadDir=C:\path\to\Release --output-dir=C:\out farlink_flutter_setup.iss
;
; Deliberately mirrors apps\desktop\scripts\windows\farlink_setup.iss:
;   * installs the relay under Program Files by default, with a per-user opt-out;
;   * shared AppId so upgrades replace legacy or previous Flutter installs cleanly;
;   * Start Menu always, desktop shortcut optional;
;   * keeps user state under %LOCALAPPDATA%\Programs\Farlink on upgrade and uninstall.

#if Ver < EncodeVer(7, 0, 2)
  #error "Inno Setup 7.0.2 or newer is required (7.1.1 x64 recommended)."
#endif

#define FarlinkAppName "Farlink"
#define FarlinkPublisher "Farlink contributors"
#define FarlinkUrl "https://github.com/R0smontis/farlink"
#define FarlinkAppId "{{3E6B0F2C-9A47-4D8E-B5C1-6F7A2D9E4B18}"

#ifndef AppVersion
  #error "AppVersion is required (for example --define=AppVersion=1.8.0-beta.8)."
#endif
#ifndef VersionNumeric
  #error "VersionNumeric is required (for example --define=VersionNumeric=1.8.0.8)."
#endif
#ifndef PayloadDir
  #error "PayloadDir is required (the Flutter Windows Release directory)."
#endif

#ifndef OutputDir
  #define OutputDir "..\..\build\windows\dist"
#endif
#ifndef OutputBaseFilename
  #define OutputBaseFilename "farlink-windows-x64-" + AppVersion + "-setup"
#endif

[Setup]
AppId={#FarlinkAppId}
AppName={#FarlinkAppName}
AppVersion={#AppVersion}
AppVerName={#FarlinkAppName} {#AppVersion}
AppPublisher={#FarlinkPublisher}
AppPublisherURL={#FarlinkUrl}
AppSupportURL={#FarlinkUrl}
AppCopyright=Copyright (C) Farlink contributors

PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible

DefaultDirName={autopf}\{#FarlinkAppName}
DefaultGroupName={#FarlinkAppName}
DisableDirPage=yes
DisableProgramGroupPage=yes
AllowNoIcons=no
UsePreviousAppDir=no
UsePreviousTasks=yes
UsePreviousLanguage=yes
UsePreviousSetupType=yes
UsePreviousPrivileges=no

CloseApplications=force
CloseApplicationsFilter=*.exe
RestartApplications=no

Uninstallable=yes
CreateUninstallRegKey=yes
UninstallDisplayName={#FarlinkAppName}
UninstallDisplayIcon={app}\farlink_app.exe

WizardStyle=modern dynamic
SetupIconFile=..\runner\resources\app_icon.ico

ShowLanguageDialog=auto
LanguageDetectionMethod=uilanguage

Compression=lzma2/ultra64
SolidCompression=yes
OutputDir={#OutputDir}
OutputBaseFilename={#OutputBaseFilename}
VersionInfoVersion={#VersionNumeric}
VersionInfoProductVersion={#VersionNumeric}
VersionInfoTextVersion={#AppVersion}
VersionInfoProductTextVersion={#AppVersion}
VersionInfoCompany={#FarlinkPublisher}
VersionInfoDescription=Farlink Setup
VersionInfoCopyright=Copyright (C) Farlink contributors
VersionInfoOriginalFileName={#OutputBaseFilename}.exe

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "zhcn"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"

[CustomMessages]
en.StartupGroup=Windows startup
zhcn.StartupGroup=Windows 启动
en.TrayLogin=Start Farlink in the notification area when I sign in
zhcn.TrayLogin=在我登录 Windows 时启动 Farlink 并最小化到系统托盘
en.UnattendedBoot=Allow authenticated remote access before Windows sign-in on this PC
zhcn.UnattendedBoot=允许通过身份验证的远程设备在登录 Windows 前访问此电脑

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"
Name: "traylogin"; Description: "{cm:TrayLogin}"; GroupDescription: "{cm:StartupGroup}"; Flags: checkedonce
Name: "unattendedboot"; Description: "{cm:UnattendedBoot}"; GroupDescription: "{cm:StartupGroup}"; Check: IsAdminInstallMode; Flags: unchecked

#define FarlinkFlutterSetup 1

#include "..\..\..\desktop\scripts\windows\input_service.iss"

[Files]
Source: "{#PayloadDir}\*"; DestDir: "{app}"; Excludes: "*.pdb,*.lib,*.exp"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\{#FarlinkAppName}"; Filename: "{app}\farlink_app.exe"; WorkingDir: "{app}"; IconFilename: "{app}\farlink_app.exe"
Name: "{autodesktop}\{#FarlinkAppName}"; Filename: "{app}\farlink_app.exe"; WorkingDir: "{app}"; IconFilename: "{app}\farlink_app.exe"; Tasks: desktopicon

[Run]
; An explicitly selected machine host needs the elevated GUI once to publish
; its protected identity. Ordinary GUI launches retain the original user token.
Filename: "{app}\farlink_app.exe"; Description: "{cm:LaunchProgram,{#StringChange(FarlinkAppName, '&', '&&')}}"; Flags: runascurrentuser nowait postinstall skipifsilent; Check: EnableUnattendedBoot
Filename: "{app}\farlink_app.exe"; Description: "{cm:LaunchProgram,{#StringChange(FarlinkAppName, '&', '&&')}}"; Flags: nowait postinstall skipifsilent; Check: not EnableUnattendedBoot

[Code]
procedure StopRunningFarlink();
var
  QuitMessage: LongInt;
  ResultCode: Integer;
begin
  QuitMessage := RegisterWindowMessage('FarlinkFlutterQuit');
  if QuitMessage <> 0 then
    PostBroadcastMessage(QuitMessage, 0, 0);
  Sleep(600);
  Exec(ExpandConstant('{sys}\taskkill.exe'), '/F /T /IM farlink_app.exe', '',
       SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Sleep(300);
end;


function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := PrepareInputService();
  if Result = '' then
    StopRunningFarlink();
end;

function InitializeUninstall(): Boolean;
begin
  StopRunningFarlink();
  Result := True;
end;

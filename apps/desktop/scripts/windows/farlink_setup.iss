; Farlink Windows installer (Inno Setup 7.0.2+).
;
; Build with build_setup.ps1 so the payload manifest and output name are
; validated. A direct compile needs at least:
;   ISCC.exe -dAppVersion=1.7.7-beta.4 -dVersionNumeric=1.7.7.4
;     -dPayloadDir=C:\path\to\payload -o<output-dir> farlink_setup.iss
;
; The installer supports per-user installs but defaults to an elevated install
; so the input relay is available for elevated desktop apps:
;   * installs in Program Files for all users or LocalAppData for the current user;
;   * registers a stable Apps & Features entry for upgrades/repairs;
;   * keeps Start Menu always, desktop shortcut optional;
;   * installs and starts the Farlink input service only in admin install mode;
;   * never deletes {app}\data, {app}\logs, or any other unmanifested user file.
;
; Inno Setup 7.0.2 is the first release that bundles the official
; ChineseSimplified translation at Languages\ChineseSimplified.isl.
; 7.1.1 x64 is the recommended compiler.

#if Ver < EncodeVer(7, 0, 2)
  #error "Inno Setup 7.0.2 or newer is required (7.1.1 x64 recommended)."
#endif

#define FarlinkAppName "Farlink"
#define FarlinkPublisher "Farlink contributors"
#define FarlinkUrl "https://github.com/R0smontis/farlink"

; Never change this GUID. It is the upgrade identity and the suffix of the
; per-user uninstall registry key. A new GUID creates a second Apps entry.
#define FarlinkAppId "{{3E6B0F2C-9A47-4D8E-B5C1-6F7A2D9E4B18}"

#ifndef AppVersion
  #error "AppVersion is required (for example -dAppVersion=1.7.7-beta.4)."
#endif
#ifndef VersionNumeric
  #error "VersionNumeric is required (for example -dVersionNumeric=1.7.7.4)."
#endif
#ifndef PayloadDir
  #error "PayloadDir is required (the extracted portable payload directory)."
#endif

#ifndef OutputDir
  #define OutputDir "..\..\..\..\dist"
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

; Admin mode is the default for the input service; users may explicitly keep
; a per-user install when they do not want to install a machine service.
PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible

; Auto-select protected Program Files for admin installs and the stable per-user
; LocalAppData\Programs path for non-admin installs.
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

; Restart Manager closes the Farlink GUI cleanly during upgrade so locked
; binaries are never replaced under a running process.
CloseApplications=yes
RestartApplications=no

; One stable Apps & Features entry for the selected install mode.
Uninstallable=yes
CreateUninstallRegKey=yes
UninstallDisplayName={#FarlinkAppName}
UninstallDisplayIcon={app}\farlink.exe

; Modern wizard that follows the Windows light/dark setting.
WizardStyle=modern dynamic
SetupIconFile=..\..\resources\windows\farlink.ico

; English is the fallback; Simplified Chinese is selected for Chinese Windows.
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

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

#include "input_service.iss"

[Files]
; Exactly the seven runtime binaries and nine usbmmidd_v2 driver files from
; the verified portable payload. No wildcard or recursive copy is used, so the
; install log cannot grow to include user data or unrelated files.
Source: "{#PayloadDir}\farlink.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\farlink_service.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\farlink_session_helper.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\farlink_privacy_window.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\farlink_privacy_cursor_helper.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\slint_cpp.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\wgc_plugin.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PayloadDir}\usbmmidd_v2\License.txt"; DestDir: "{app}\usbmmidd_v2"; Flags: ignoreversion
Source: "{#PayloadDir}\usbmmidd_v2\deviceinstaller.exe"; DestDir: "{app}\usbmmidd_v2"; Flags: ignoreversion
Source: "{#PayloadDir}\usbmmidd_v2\deviceinstaller64.exe"; DestDir: "{app}\usbmmidd_v2"; Flags: ignoreversion
Source: "{#PayloadDir}\usbmmidd_v2\idd_instructions.txt"; DestDir: "{app}\usbmmidd_v2"; Flags: ignoreversion
Source: "{#PayloadDir}\usbmmidd_v2\usbmmIdd.inf"; DestDir: "{app}\usbmmidd_v2"; Flags: ignoreversion
Source: "{#PayloadDir}\usbmmidd_v2\usbmmidd.bat"; DestDir: "{app}\usbmmidd_v2"; Flags: ignoreversion
Source: "{#PayloadDir}\usbmmidd_v2\usbmmidd.cat"; DestDir: "{app}\usbmmidd_v2"; Flags: ignoreversion
Source: "{#PayloadDir}\usbmmidd_v2\Win32\usbmmIdd.dll"; DestDir: "{app}\usbmmidd_v2\Win32"; Flags: ignoreversion
Source: "{#PayloadDir}\usbmmidd_v2\x64\usbmmIdd.dll"; DestDir: "{app}\usbmmidd_v2\x64"; Flags: ignoreversion

[Icons]
Name: "{group}\{#FarlinkAppName}"; Filename: "{app}\farlink.exe"; WorkingDir: "{app}"; IconFilename: "{app}\farlink.exe"
Name: "{autodesktop}\{#FarlinkAppName}"; Filename: "{app}\farlink.exe"; WorkingDir: "{app}"; IconFilename: "{app}\farlink.exe"; Tasks: desktopicon

[Code]
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  ResultCode: Integer;
begin
  Result := PrepareInputService();
  if Result = '' then
    Exec(ExpandConstant('{sys}\taskkill.exe'), '/IM farlink.exe /T', '',
         SW_HIDE, ewWaitUntilTerminated, ResultCode);
end;

; No [UninstallDelete] section: Inno removes only the manifest above and empty
; directories. {app}\data, {app}\logs and all other user files are retained.

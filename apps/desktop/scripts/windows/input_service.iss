; Setup's private {tmp} is protected against non-elevated writes on local
; drives. Use the packaged preflight tool, never a previous installation.
[Files]
Source: "{#PayloadDir}\farlink_service.exe"; DestName: "farlink_setup_service.exe"; Flags: dontcopy noencryption

[Code]
function SetupDriveType(Root: String): UINT;
  external 'GetDriveTypeW@kernel32.dll stdcall setuponly';

function PrepareInputService(): String;
var
  ResultCode: Integer;
begin
  Result := '';
  if not IsAdminInstallMode then exit;
  if not PathSame(ExpandFileName(ExpandConstant('{app}')),
                  ExpandFileName(ExpandConstant('{commonpf64}\{#FarlinkAppName}'))) then begin
    Result := 'The Windows input service requires the default Program Files folder.';
    exit;
  end;
  if SetupDriveType(AddBackslash(ExtractFileDrive(ExpandConstant('{tmp}')))) <> 3 then begin
    Result := 'Farlink Setup requires a local temporary folder.';
    exit;
  end;
  ExtractTemporaryFile('farlink_setup_service.exe');
  if not Exec(ExpandConstant('{tmp}\farlink_setup_service.exe'), '--prepare-install',
              ExpandConstant('{tmp}'), SW_HIDE, ewWaitUntilTerminated, ResultCode) or
     (ResultCode <> 0) then
    Result := 'Unable to secure the Farlink installation directory or stop the existing input service.';
end;

#ifdef FarlinkFlutterSetup
function EnableUnattendedBoot(): Boolean;
begin
  Result := IsAdminInstallMode and WizardIsTaskSelected('unattendedboot');
end;
#endif

procedure CurStepChanged(CurStep: TSetupStep);
var
  ResultCode: Integer;
  Arguments: String;
begin
  if CurStep <> ssPostInstall then exit;
  if IsAdminInstallMode then begin
    // Bootstrap also stages the bundled usbmmidd_v2\mttvdd\MttVDD.inf, when
    // present, after validating the installation tree. No device is created yet.
    Arguments := '--bootstrap-service';
#ifdef FarlinkFlutterSetup
    if EnableUnattendedBoot() then Arguments := Arguments + ' --unattended';
#endif
    if not Exec(ExpandConstant('{app}\farlink_service.exe'), Arguments,
                ExpandConstant('{app}'), SW_HIDE, ewWaitUntilTerminated, ResultCode) then
      RaiseException('Farlink could not start its Windows input service installer.');
    if ResultCode = 2 then
      Log('Windows could not pre-stage MttVDD. Super Screen will retry when requested.')
    else if ResultCode <> 0 then
      RaiseException('Farlink could not install or start its Windows input service.');
  end;
#ifdef FarlinkFlutterSetup
  // The same scheduler code handles upgrades, manual settings and setup. Only
  // remove a recognized HKCU Run value after registering the replacement.
  Arguments := '--migrate-flutter-login';
  if WizardIsTaskSelected('traylogin') or EnableUnattendedBoot() then
    Arguments := '--enable-flutter-login';
  if not Exec(ExpandConstant('{app}\farlink_service.exe'), Arguments,
              ExpandConstant('{app}'), SW_HIDE, ewWaitUntilTerminated, ResultCode) or
     (ResultCode <> 0) then
    RaiseException('Farlink could not configure the Windows sign-in task.');
#endif
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  ResultCode: Integer;
begin
  if (CurUninstallStep <> usUninstall) or
     not FileExists(ExpandConstant('{app}\farlink_service.exe')) then exit;
#ifdef FarlinkFlutterSetup
  if not Exec(ExpandConstant('{app}\farlink_service.exe'), '--remove-flutter-login',
              ExpandConstant('{app}'), SW_HIDE, ewWaitUntilTerminated, ResultCode) or
     (ResultCode <> 0) then
    RaiseException('Farlink could not remove its Windows sign-in task.');
#endif
  if IsAdminInstallMode then begin
    if not Exec(ExpandConstant('{app}\farlink_service.exe'), '--uninstall',
                ExpandConstant('{app}'), SW_HIDE, ewWaitUntilTerminated, ResultCode) or
       (ResultCode <> 0) then
      RaiseException('Farlink could not remove its Windows input service.');
  end;
end;

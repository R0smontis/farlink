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

procedure CurStepChanged(CurStep: TSetupStep);
var
  ResultCode: Integer;
begin
  if (CurStep = ssPostInstall) and IsAdminInstallMode then begin
    if not Exec(ExpandConstant('{app}\farlink_service.exe'), '--bootstrap-service',
                ExpandConstant('{app}'), SW_HIDE, ewWaitUntilTerminated, ResultCode) or
       (ResultCode <> 0) then
      RaiseException('Farlink could not install or start its Windows input service.');
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  ResultCode: Integer;
begin
  if (CurUninstallStep = usUninstall) and IsAdminInstallMode and
     FileExists(ExpandConstant('{app}\farlink_service.exe')) then begin
    if not Exec(ExpandConstant('{app}\farlink_service.exe'), '--uninstall',
                ExpandConstant('{app}'), SW_HIDE, ewWaitUntilTerminated, ResultCode) or
       (ResultCode <> 0) then
      RaiseException('Farlink could not remove its Windows input service.');
  end;
end;

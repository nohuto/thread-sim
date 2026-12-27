#define AppId "54994e2f-467a-4dcc-95ad-567b14d3bda6"
#define AppName "ThreadSim"
#define AppExeName "thread-sim.exe"
#define BuildDir "..\\build\\x64-release\\Release"
#define AppVersion GetFileVersionString(AddBackslash(BuildDir) + AppExeName)

[Setup]
AppId={#AppId}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=nohuto
AppPublisherURL=https://github.com/nohuto/thread-sim
AppSupportURL=https://discord.noverse.dev
AppUpdatesURL=https://github.com/nohuto/thread-sim/releases
VersionInfoVersion={#AppVersion}
AppCopyright=(C) 2026 nohuto
DefaultDirName={code:GetDefaultDir}
DisableProgramGroupPage=yes
LicenseFile=..\LICENSE
SetupIconFile=..\resources\thread-sim.ico
UninstallDisplayName={#AppName}
UninstallDisplayIcon={app}\{#AppExeName}
; without them it shows Inno's dark default
WizardSmallImageFile=images\small-*.png
WizardImageFile=images\large-*.png
WizardSmallImageFileDynamicDark=images\small-*.png
WizardImageFileDynamicDark=images\large-*.png
SolidCompression=yes
ChangesAssociations=yes
ChangesEnvironment=yes
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MinVersion=10.0.14393
PrivilegesRequiredOverridesAllowed=dialog
WizardStyle=modern dynamic
OutputDir=..\build\dist
OutputBaseFilename=thread-sim-Setup-{#AppVersion}-x64

[Messages]
PrivilegesRequiredOverrideTitle=Install Mode
PrivilegesRequiredOverrideText1=Install %1 for:
PrivilegesRequiredOverrideAllUsersRecommended=&All users
PrivilegesRequiredOverrideCurrentUser=&Only me

[Tasks]
Name: "startmenu"; Description: "Start menu shortcut"; GroupDescription: "Shortcuts:"; Flags: checkedonce
Name: "desktopicon"; Description: "Desktop shortcut"; GroupDescription: "Shortcuts:"; Flags: checkedonce
Name: "open_with"; Description: "Add to ""Open with"" for .jsonc"; GroupDescription: "Integration:"
Name: "add_path"; Description: "Add to PATH"; GroupDescription: "Integration:"; Flags: unchecked

[Files]
Source: "..\assets\examples\*.jsonc"; DestDir: "{app}\examples"
Source: "{#BuildDir}\{#AppExeName}"; DestDir: "{app}"; Flags: ignoreversion

[InstallDelete]
Type: files; Name: "{app}\is-*.tmp"

[Icons]
Name: "{autoprograms}\ThreadSim"; Filename: "{app}\{#AppExeName}"; Tasks: startmenu
Name: "{autodesktop}\ThreadSim"; Filename: "{app}\{#AppExeName}"; Tasks: desktopicon

[Registry]
Root: HKA; Subkey: "Software\Classes\Applications\{#AppExeName}"; Flags: uninsdeletekey; Tasks: open_with
Root: HKA; Subkey: "Software\Classes\Applications\{#AppExeName}\SupportedTypes"; ValueType: string; ValueName: ".jsonc"; ValueData: ""; Tasks: open_with
Root: HKA; Subkey: "Software\Classes\Applications\{#AppExeName}\shell\open\command"; ValueType: string; ValueData: """{app}\{#AppExeName}"" --config ""%1"""; Tasks: open_with

[Code]
function EnvironmentKey: String;
begin
  if IsAdminInstallMode then
    Result := 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment'
  else
    Result := 'Environment';
end;

procedure AddToPath;
var
  Paths, App: String;
begin
  if not WizardIsTaskSelected('add_path') then
    Exit;
  App := ExpandConstant('{app}');
  if not RegQueryStringValue(HKA, EnvironmentKey, 'Path', Paths) then
    Paths := '';
  if (Pos(';' + Uppercase(App) + ';', ';' + Uppercase(Paths) + ';') > 0) or (Pos(';' + Uppercase(App) + '\;', ';' + Uppercase(Paths) + ';') > 0) then
    Exit;
  if (Paths <> '') and (Copy(Paths, Length(Paths), 1) <> ';') then
    Paths := Paths + ';';
  if not RegWriteExpandStringValue(HKA, EnvironmentKey, 'Path', Paths + App) then
    SuppressibleMsgBox('ThreadSim couldn''t be added to PATH.', mbError, MB_OK, IDOK);
end;

procedure RemoveFromPath;
var
  Paths, App: String;
begin
  if not RegQueryStringValue(HKA, EnvironmentKey, 'Path', Paths) then
    Exit;
  App := ExpandConstant('{app}');
  Paths := ';' + Paths + ';';
  if StringChangeEx(Paths, ';' + App + ';', ';', True) + StringChangeEx(Paths, ';' + App + '\;', ';', True) > 0 then
    RegWriteExpandStringValue(HKA, EnvironmentKey, 'Path', Copy(Paths, 2, Length(Paths) - 2));
end;

const
  UninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{#AppId}_is1';

procedure RemoveEmptyUninstallLogs;
var
  Folder: String;
  Find: TFindRec;
begin
  Folder := AddBackslash(ExpandConstant('{app}'));
  if not FindFirst(Folder + 'unins???.dat', Find) then
    Exit;
  try
    repeat
      if (Find.SizeHigh = 0) and (Find.SizeLow = 0) then begin
        Log('removing empty uninstall log ' + Find.Name);
        DeleteFile(Folder + Find.Name);
        DeleteFile(Folder + ChangeFileExt(Find.Name, '.exe'));
        DeleteFile(Folder + ChangeFileExt(Find.Name, '.msg'));
      end;
    until not FindNext(Find);
  finally
    FindClose(Find);
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then
    RemoveEmptyUninstallLogs;
  if CurStep = ssPostInstall then
    AddToPath;
end;

function DataFolder: String;
begin
  Result := ExpandConstant('{localappdata}\Noverse\ThreadSim');
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
    RemoveFromPath;
  if CurUninstallStep <> usPostUninstall then
    Exit;
  if not RemoveDir(DataFolder) and DirExists(DataFolder) and not UninstallSilent then
    if MsgBox('Also remove ThreadSim''s data? This deletes your settings.', mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
      DelTree(DataFolder, True, True, True);
  RemoveDir(ExpandConstant('{localappdata}\Noverse'));
end;

function InitializeSetup: Boolean;
var
  Installed: String;
  InstalledVersion, ThisVersion: Int64;
begin
  Result := True;
  if not RegQueryStringValue(HKA, UninstallKey, 'DisplayVersion', Installed) then
    Exit;
  if StrToVersion(Installed, InstalledVersion) and StrToVersion('{#AppVersion}', ThisVersion) then
    if ComparePackedVersion(InstalledVersion, ThisVersion) <= 0 then
      Exit;
  Log('refused: installed version ' + Installed + ' is newer than {#AppVersion} or unreadable');
  if not WizardSilent then
    MsgBox('ThreadSim ' + Installed + ' is already installed. This setup installs the older version {#AppVersion} and stops.', mbError, MB_OK);
  Result := False;
end;

function Relaunch: Boolean;
begin
  Result := ExpandConstant('{param:RELAUNCH|0}') = '1';
end;

function GetDefaultDir(Param: String): String;
begin
  if IsAdminInstallMode then begin
    Result := ExpandConstant('{autopf}\Noverse\ThreadSim');
  end else begin
    Result := DataFolder;
  end;
end;

[Run]
Filename: "{app}\{#AppExeName}"; Description: "Open ThreadSim"; Flags: nowait postinstall skipifsilent
Filename: "{app}\{#AppExeName}"; Flags: nowait runasoriginaluser skipifnotsilent; Check: Relaunch

[UninstallDelete]
Type: files; Name: "{app}\is-*.tmp"
Type: dirifempty; Name: "{app}"
Type: dirifempty; Name: "{autopf}\Noverse"

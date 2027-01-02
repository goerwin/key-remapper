; Run it with build.ps1 installer. It installs the app, the Interception driver
; and the startup task that runs DeviceLinks. The uninstaller removes them all.

[Setup]
AppId={{6E0F2B0C-5A1D-4C0E-9B7E-3B1C7D0E8A52}
AppName=KeyRemapper
AppVersion={#Version}
AppPublisher=Erwin Gaitan
AppPublisherURL=https://github.com/goerwin/key-remapper
DefaultDirName={autopf}\KeyRemapper
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=admin
; The driver only exists for x64
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MinVersion=10.0.19041
OutputDir=..\dist
OutputBaseFilename=KeyRemapper-{#Version}-Setup
SetupIconFile=app.ico
UninstallDisplayIcon={app}\KeyRemapper.exe
VersionInfoVersion={#Version}
WizardStyle=modern
; CloseApp does it
CloseApplications=no

[Messages]
ConfirmUninstall=Uninstall %1?%n%nThis also removes its startup task and the Interception driver, and then Windows has to restart. Your config folder is kept.

[Files]
Source: "..\build\windows\KeyRemapper.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "vendors\interception\interception.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "vendors\interception\LICENSE.txt"; DestDir: "{app}\driver"; Flags: ignoreversion
Source: "vendors\interception\install-interception.exe"; DestDir: "{app}\driver"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\KeyRemapper"; Filename: "{app}\KeyRemapper.exe"

[Run]
Filename: "{app}\KeyRemapper.exe"; Parameters: "--launch-at-login"; Flags: runasoriginaluser; Check: IsFirstInstall
Filename: "{app}\KeyRemapper.exe"; Flags: nowait runasoriginaluser; Check: IsDriverRunning

[Code]
const
  CLASS_KEY = 'SYSTEM\CurrentControlSet\Control\Class\';
  KEYBOARDS = '{4d36e96b-e325-11ce-bfc1-08002be10318}';
  MICE = '{4d36e96f-e325-11ce-bfc1-08002be10318}';
  APP_KEY = 'SOFTWARE\KeyRemapper';
  RUN_KEY = 'Software\Microsoft\Windows\CurrentVersion\Run';
  RUN_STATE_KEY = 'Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run';
  TASK = 'KeyRemapper device links';
  WM_CLOSE = $10;
  // The second one is the same for all the users
  MUTEXES = 'KeyRemapper,Global\KeyRemapper';
  STILL_RUNNING = 'KeyRemapper is still running, maybe for another user of this PC. Quit it from its icon next to the clock and try again.';

var
  FirstInstall, AddedDriver, Installed, RemovedDriver: Boolean;

function IsFirstInstall: Boolean;
begin
  Result := FirstInstall;
end;

// The driver adds "keyboard" and "mouse" to the filters of their classes
function HasFilter(ClassId, Filter: String): Boolean;
var
  Filters: String;
begin
  Result := RegQueryMultiStringValue(HKLM, CLASS_KEY + ClassId, 'UpperFilters', Filters)
    and (Pos(#0 + Filter + #0, #0 + Lowercase(Filters) + #0) > 0);
end;

function IsDriverFileReady(Name: String): Boolean;
begin
  Result := FileExists(ExpandConstant('{sys}\drivers\' + Name + '.sys'))
    and RegKeyExists(HKLM, 'SYSTEM\CurrentControlSet\Services\' + Name);
end;

function IsDriverInstalled: Boolean;
begin
  Result := HasFilter(KEYBOARDS, 'keyboard') and HasFilter(MICE, 'mouse')
    and IsDriverFileReady('keyboard') and IsDriverFileReady('mouse');
end;

function HasDriverFilters: Boolean;
begin
  Result := HasFilter(KEYBOARDS, 'keyboard') or HasFilter(MICE, 'mouse');
end;

function RunHidden(Exe, Params: String): Boolean;
var
  ExitCode: Integer;
begin
  Result := Exec(Exe, Params, '', SW_HIDE, ewWaitUntilTerminated, ExitCode) and (ExitCode = 0);
end;

// Installed and loaded, it only loads when Windows starts
function IsDriverRunning: Boolean;
begin
  Result := IsDriverInstalled and RunHidden(ExpandConstant('{cmd}'),
    '/c sc query keyboard | find "RUNNING" && sc query mouse | find "RUNNING"');
end;

// Uninstalling the driver leaves its files to be deleted by the next restart.
// Installing it before that would leave Windows without them
function IsDriverBeingRemoved: Boolean;
var
  Operations: String;
begin
  Result := RegQueryMultiStringValue(HKLM, 'SYSTEM\CurrentControlSet\Control\Session Manager',
    'PendingFileRenameOperations', Operations);
  Operations := Lowercase(Operations);
  Result := Result and ((Pos('\drivers\keyboard.sys', Operations) > 0) or (Pos('\drivers\mouse.sys', Operations) > 0));
end;

// Its window only exists for the tray icon
function CloseApp: Boolean;
var
  Window: HWND;
  I: Integer;
begin
  Window := FindWindowByClassName('KeyRemapper');
  if Window <> 0 then
    PostMessage(Window, WM_CLOSE, 0, 0);
  for I := 1 to 50 do
    if CheckForMutexes(MUTEXES) then
      Sleep(100);
  Result := not CheckForMutexes(MUTEXES);
end;

// A blocked driver leaves the PC without keyboard and mouse
function GetBlocker: String;
var
  State: Cardinal;
begin
  Result := '';
  if FileExists(ExpandConstant('{sys}\CodeIntegrity\CiPolicies\Active\{{8F9CB695-5D48-48D6-A329-7202B44607E3}.cip')) then
    Result := 'The driver policy of Windows is on in this PC, and it can block the keyboard driver that KeyRemapper needs.'
  else if RegQueryDWordValue(HKLM, 'SYSTEM\CurrentControlSet\Control\CI\Policy', 'VerifiedAndReputablePolicyState', State)
    and (State = 1) then
    Result := 'Smart App Control is on in this PC, and it blocks apps like KeyRemapper.';
end;

function InitializeSetup: Boolean;
var
  Blocker: String;
begin
  FirstInstall := not RegValueExists(HKLM, APP_KEY, 'Version');
  Blocker := '';
  if not IsDriverRunning then
    Blocker := GetBlocker;
  Result := Blocker = '';
  if not Result then
    SuppressibleMsgBox(Blocker + #13#10#13#10 + 'Nothing was installed.', mbError, MB_OK, IDOK);
end;

// Before any file is copied, so a failure leaves nothing behind
function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if IsDriverBeingRemoved then begin
    NeedsRestart := True;
    Result := 'Windows has to restart to finish removing the keyboard driver. Run this installer again after that.';
    exit;
  end;
  if not CloseApp then begin
    Result := STILL_RUNNING;
    exit;
  end;
  if IsDriverInstalled then
    exit;

  ExtractTemporaryFile('install-interception.exe');
  AddedDriver := True;
  RunHidden(ExpandConstant('{tmp}\install-interception.exe'), '/install');
  if IsDriverInstalled then
    RegWriteDWordValue(HKLM, APP_KEY, 'InstalledDriver', 1)
  else
    Result := 'The Interception driver could not be installed.';
end;

// Windows can't use the keyboard when a filter is missing its driver, and
// without the app there would be no way to uninstall it
procedure DeinitializeSetup;
begin
  if not AddedDriver or Installed then
    exit;
  RunHidden(ExpandConstant('{tmp}\install-interception.exe'), '/uninstall');
  RegDeleteValue(HKLM, APP_KEY, 'InstalledDriver');
  RegDeleteKeyIfEmpty(HKLM, APP_KEY);
end;

function NeedRestart: Boolean;
begin
  Result := not IsDriverRunning;
end;

// schtasks has no option to also start it on battery
function GetTaskXml: String;
begin
  Result := '<Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">'
    + '<Triggers><BootTrigger/></Triggers>'
    + '<Principals><Principal id="Author"><UserId>S-1-5-18</UserId><RunLevel>HighestAvailable</RunLevel></Principal></Principals>'
    + '<Settings><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries><StopIfGoingOnBatteries>false</StopIfGoingOnBatteries></Settings>'
    + '<Actions Context="Author"><Exec><Command>' + ExpandConstant('{app}\KeyRemapper.exe') + '</Command>'
    + '<Arguments>--link-devices</Arguments></Exec></Actions></Task>';
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Xml: String;
begin
  if CurStep <> ssPostInstall then
    exit;

  Installed := True;
  RegWriteStringValue(HKLM, APP_KEY, 'Version', '{#Version}');
  Xml := ExpandConstant('{tmp}\task.xml');
  if SaveStringToFile(Xml, GetTaskXml, False)
    and RunHidden(ExpandConstant('{sys}\schtasks.exe'), '/create /f /tn "' + TASK + '" /xml "' + Xml + '"') then
    RunHidden(ExpandConstant('{sys}\schtasks.exe'), '/run /tn "' + TASK + '"')
  else
    SuppressibleMsgBox('The startup task could not be created. Keyboards may stop working after reconnecting them several times, until Windows restarts.',
      mbError, MB_OK, IDOK);
end;

function ShouldRemoveDriver: Boolean;
var
  Value: Cardinal;
begin
  Result := RegQueryDWordValue(HKLM, APP_KEY, 'InstalledDriver', Value) and (Value = 1);
  if not Result and HasDriverFilters then
    Result := SuppressibleMsgBox('The Interception driver was already in this PC before KeyRemapper. Other apps may use it.'
      + #13#10#13#10 + 'Remove it too?', mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES;
end;

procedure RemoveLaunchAtLogin;
var
  Users: TArrayOfString;
  I: Integer;
begin
  // This runs as administrator, which can be another user
  if RegGetSubkeyNames(HKU, '', Users) then
    for I := 0 to GetArrayLength(Users) - 1 do begin
      RegDeleteValue(HKU, Users[I] + '\' + RUN_KEY, 'KeyRemapper');
      RegDeleteValue(HKU, Users[I] + '\' + RUN_STATE_KEY, 'KeyRemapper');
    end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep <> usUninstall then
    exit;

  if not CloseApp then begin
    SuppressibleMsgBox(STILL_RUNNING, mbError, MB_OK, IDOK);
    Abort;
  end;

  if ShouldRemoveDriver then begin
    RunHidden(ExpandConstant('{app}\driver\install-interception.exe'), '/uninstall');
    RemovedDriver := not HasDriverFilters;
    if not RemovedDriver then begin
      SuppressibleMsgBox('The Interception driver could not be removed, so nothing was uninstalled.', mbError, MB_OK, IDOK);
      Abort;
    end;
  end;

  RunHidden(ExpandConstant('{sys}\schtasks.exe'), '/delete /f /tn "' + TASK + '"');
  RemoveLaunchAtLogin;
  RegDeleteKeyIncludingSubkeys(HKLM, APP_KEY);
end;

function UninstallNeedRestart: Boolean;
begin
  Result := RemovedDriver;
end;

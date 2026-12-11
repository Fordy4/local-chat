; Build with packaging/build-installers.py and Inno Setup 7.1.1.
#ifndef Edition
  #error Edition is required
#endif
#if Edition != "cpu" && Edition != "cuda" && Edition != "vulkan"
  #error Unknown edition
#endif
#define ProductId "Fordy4.LocalChat"
#define Product "Local Chat"
#define DisplayEdition Edition == "cpu" ? "CPU" : (Edition == "cuda" ? "CUDA" : "Vulkan")

[Setup]
AppId={#ProductId}
AppName={#Product}
AppVersion=1.0.0
AppVerName={#Product} 1.0.0 ({#DisplayEdition})
AppPublisher=Fordy4
VersionInfoCompany=Fordy4
VersionInfoDescription={#Product} {#DisplayEdition} Setup
VersionInfoProductName={#Product}
VersionInfoVersion=1.0.0.0
SetupIconFile=..\app\local-chat.ico
SetupArchitecture=x64
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MinVersion=10.0.22000
PrivilegesRequired=lowest
DefaultDirName={localappdata}\Programs\Local Chat
DisableDirPage=no
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\local-chat.exe
UninstallDisplayName={#Product} 1.0.0 ({#DisplayEdition})
SetupMutex=Fordy4.LocalChat.Setup
AllowNetworkDrive=no
AllowUNCPath=no
UsePreviousAppDir=no
UsePreviousTasks=no
RestartApplications=no
WizardStyle=modern
LicenseFile={#Extras}\Recipient-Agreement.txt
OutputBaseFilename=local-chat-v1.0.0-windows-x64-{#Edition}-setup
Compression=zip/6
SolidCompression=no

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; Flags: unchecked

[Files]
; The builder validates every name and digest before supplying this directory.
Source: "{#Payload}\*"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Extras}\*"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{userprograms}\Local Chat"; Filename: "{app}\local-chat.exe"
Name: "{userdesktop}\Local Chat"; Filename: "{app}\local-chat.exe"; Tasks: desktopicon

[Code]
var
  Accepted: Boolean;

function InitializeSetup(): Boolean;
begin
  Result := False;
  if WizardSilent then
  begin
    Log('Interactive acceptance of the runtime terms is required.');
    Exit;
  end;
  if RegKeyExists(HKCU64, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{#ProductId}_is1') then
  begin
    MsgBox('Close Local Chat and uninstall the installed edition before running Setup. Your conversations, settings and registered models will be preserved.', mbInformation, MB_OK);
    Exit;
  end;
  Result := True;
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if CurPageID = wpLicense then
  begin
    Accepted := False;
    WizardForm.LicenseNotAcceptedRadio.Checked := True;
    WizardForm.NextButton.Enabled := False;
  end;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
begin
  Result := True;
  if CurPageID = wpLicense then
  begin
    Accepted := WizardForm.LicenseAcceptedRadio.Checked and not WizardSilent;
    Result := Accepted;
  end;
end;

function EmptyDirectory(Dir: String): Boolean;
var
  Entry: TFindRec;
begin
  Result := False;
  if FindFirst(AddBackslash(Dir) + '*', Entry) then
  try
    repeat
      if (Entry.Name <> '.') and (Entry.Name <> '..') then Exit;
    until not FindNext(Entry);
    Result := True;
  finally
    FindClose(Entry);
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Dir: String;
begin
  Result := '';
  Dir := WizardDirValue;
  if WizardSilent or not Accepted or not WizardForm.LicenseAcceptedRadio.Checked then
    Result := 'Return to the license page and accept the runtime terms to install.'
  else if DirExists(Dir) and not EmptyDirectory(Dir) then
    Result := 'Choose an empty installation folder. Setup preserves existing files.';
end;

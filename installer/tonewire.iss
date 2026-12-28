; SPDX-License-Identifier: Apache-2.0
; Copyright 2026 The Tonewire authors

; Builds one file that installs Tonewire, with Inno Setup 6:
;   iscc installer\tonewire.iss            takes the programs from build\, puts the installer into build\
;   iscc /DBuild=build\x installer\tonewire.iss
; tests\installer.ps1 installs, updates and removes it for real. Run that only on a computer you can throw away.

#ifndef Build
  #define Build "build"
#endif
#define Programs "..\" + Build
#define Version GetVersionNumbersString(AddBackslash(SourcePath) + Programs + "\Tonewire.exe")
#define Short Copy(Version, 1, RPos(".", Version) - 1)
; The same number as in driver\driver.cpp. It must never change: programs remember the card by it.
#define Driver "{{C5E2A0D4-93B1-4E57-8F26-7D0E61B4A9F3}"

[Setup]
AppId={{0F4B7C52-6B0E-4C36-9A0D-3E9B5D1C7A84}
AppName=Tonewire
AppVersion={#Short}
AppVerName=Tonewire {#Short}
AppPublisher=The Tonewire authors
AppPublisherURL=https://tonewire.org
AppSupportURL=https://github.com/salathem/tonewire-windows/issues
AppUpdatesURL=https://github.com/salathem/tonewire-windows/releases
VersionInfoVersion={#Version}
DefaultDirName={autopf}\Tonewire
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.17763
OutputDir={#Programs}
OutputBaseFilename=Tonewire-{#Short}-setup
SetupIconFile=..\app\Tonewire.ico
UninstallDisplayIcon={app}\Tonewire.exe
UninstallDisplayName=Tonewire
WizardStyle=modern
Compression=lzma2
SolidCompression=yes
; Audio programs that use the driver are named, and the user decides. Tonewire itself is ended by the code below.
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "de"; MessagesFile: "compiler:Languages\German.isl"

[CustomMessages]
en.StartWithWindows=Start with Windows (recommended)
de.StartWithWindows=Mit Windows starten (empfohlen)
; What the page "Ready to Install" shows. "|" begins a new line, %1 is the folder.
en.Changes=What Setup changes on this computer:||•  Program: %1|•  ASIO driver “Tonewire” for audio programs|•  Firewall: Tonewire may receive from the local network,|    only on UDP 5004, 9875, 319 and 320
de.Changes=Das ändert sich auf diesem Computer:||•  Programm: %1|•  ASIO-Treiber «Tonewire» für Tonprogramme|•  Firewall: Tonewire darf aus dem eigenen Netz empfangen,|    nur auf UDP 5004, 9875, 319 und 320
en.ChangesAutostart=|•  Tonewire starts with Windows
de.ChangesAutostart=|•  Tonewire startet mit Windows
en.ChangesEnd=||To remove it all: Windows Settings, Apps, Tonewire.|Tonewire sends no data to its makers.
de.ChangesEnd=||Alles wieder entfernen: Windows-Einstellungen, Apps, Tonewire.|Tonewire schickt keine Daten an seine Hersteller.
en.Firewall=Opening the firewall for Tonewire only, from the local network only …
de.Firewall=Die Firewall wird geöffnet, nur für Tonewire und nur aus dem eigenen Netz …
en.InUse=An audio program is using the driver of Tonewire. Close it and try again.
de.InUse=Ein Tonprogramm benutzt gerade den Treiber von Tonewire. Bitte schliessen und nochmals versuchen.
en.StillRunning=Tonewire is still running. Right-click its icon next to the clock, choose “Quit”, and try again.
de.StillRunning=Tonewire läuft noch. Rechtsklick auf das Zeichen neben der Uhr, «Beenden» wählen und nochmals versuchen.

[Messages]
en.FinishedLabel=Tonewire is installed. It now asks for the number of channels and the network port.%n%nAfter that, choose “Tonewire” as the ASIO device in your audio program.
de.FinishedLabel=Tonewire ist eingerichtet. Es fragt jetzt nach der Anzahl Kanäle und dem Netz-Anschluss.%n%nDanach im Tonprogramm als ASIO-Gerät «Tonewire» wählen.

[Tasks]
Name: "autostart"; Description: "{cm:StartWithWindows}"

[Files]
Source: "{#Programs}\Tonewire.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Programs}\Tonewire_asio.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}\licenses"; DestName: "Tonewire.txt"; Flags: ignoreversion
Source: "..\NOTICE"; DestDir: "{app}\licenses"; DestName: "Notice.txt"; Flags: ignoreversion
Source: "..\third_party\cwASIO\LICENSE"; DestDir: "{app}\licenses"; DestName: "cwASIO.txt"; Flags: ignoreversion

[Dirs]
; Also removed if a version before 2.5 has made it.
Name: "{app}"; Flags: uninsalwaysuninstall

[InstallDelete]
; From versions before 2.5, which came with a script instead of an installer.
Type: files; Name: "{app}\einrichten.ps1"
Type: files; Name: "{app}\Entfernen.cmd"

[Icons]
Name: "{commonprograms}\Tonewire"; Filename: "{app}\Tonewire.exe"

[Registry]
; The driver: a COM class, and the list in which audio programs look for ASIO drivers.
Root: HKLM; Subkey: "SOFTWARE\Classes\CLSID\{#Driver}"; ValueType: string; ValueData: "Tonewire"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\Classes\CLSID\{#Driver}\InprocServer32"; ValueType: string; ValueData: "{app}\Tonewire_asio.dll"
Root: HKLM; Subkey: "SOFTWARE\Classes\CLSID\{#Driver}\InprocServer32"; ValueType: string; ValueName: "ThreadingModel"; ValueData: "Both"
Root: HKLM; Subkey: "SOFTWARE\ASIO\Tonewire"; ValueType: string; ValueName: "CLSID"; ValueData: "{#Driver}"; Flags: uninsdeletekey
Root: HKLM; Subkey: "SOFTWARE\ASIO\Tonewire"; ValueType: string; ValueName: "Description"; ValueData: "Tonewire"
Root: HKLM; Subkey: "SOFTWARE\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "Tonewire"; ValueData: """{app}\Tonewire.exe"" --hidden"; Flags: uninsdeletevalue; Tasks: autostart
Root: HKLM; Subkey: "SOFTWARE\Microsoft\Windows\CurrentVersion\Run"; ValueName: "Tonewire"; ValueType: none; Flags: deletevalue; Tasks: not autostart

[Run]
; 5004 is the sound, 9875 the announcements, 319 and 320 the clock of the network, which Tonewire only listens to.
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""Tonewire"""; Flags: runhidden; StatusMsg: "{cm:Firewall}"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""Tonewire"" dir=in action=allow program=""{app}\Tonewire.exe"" protocol=UDP localport=5004,9875,319,320 remoteip=localsubnet profile=any"; Flags: runhidden; StatusMsg: "{cm:Firewall}"
Filename: "{app}\Tonewire.exe"; Description: "{cm:LaunchProgram,Tonewire}"; Flags: nowait postinstall skipifsilent
Filename: "{app}\Tonewire.exe"; Parameters: "--hidden"; Flags: nowait runasoriginaluser skipifnotsilent

[UninstallRun]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""Tonewire"""; Flags: runhidden; RunOnceId: "Firewall"

[Code]
const
  WM_COMMAND = $0111;
  QUIT = 203;                    { M_QUIT in app\ui.cpp, the same in all versions }

{ Nobody else has the file open. A file that does not exist is free, too. }
function IsFree(const Name: String): Boolean;
var
  F: TFileStream;
begin
  Result := not FileExists(Name);
  if Result then exit;
  try
    F := TFileStream.Create(Name, fmOpenReadWrite or fmShareExclusive);
    F.Free;
    Result := True;
  except
  end;
end;

{ Asks Tonewire to end, as with "Quit" next to the clock, and waits until it has. }
function EndTonewire: Boolean;
var
  I: Integer;
  Window: HWND;
begin
  for I := 1 to 50 do begin
    Window := FindWindowByClassName('TonewireWindow');
    if Window <> 0 then PostMessage(Window, WM_COMMAND, QUIT, 0);
    Result := (Window = 0) and IsFree(ExpandConstant('{app}\Tonewire.exe'));
    if Result then exit;
    Sleep(200);
  end;
end;

{ Afterwards Setup itself looks for audio programs that use the driver, see CloseApplications. }
function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  if not EndTonewire then Result := CustomMessage('StillRunning');
end;

{ Nobody should find out afterwards what has changed. }
function UpdateReadyMemo(Space, NewLine, MemoUserInfoInfo, MemoDirInfo, MemoTypeInfo, MemoComponentsInfo,
  MemoGroupInfo, MemoTasksInfo: String): String;
begin
  Result := FmtMessage(CustomMessage('Changes'), [ExpandConstant('{app}')]);
  if WizardIsTaskSelected('autostart') then Result := Result + CustomMessage('ChangesAutostart');
  Result := Result + CustomMessage('ChangesEnd');
  StringChangeEx(Result, '|', NewLine, True);
end;

function InitializeUninstall: Boolean;
begin
  Result := True;
  while Result and not IsFree(ExpandConstant('{app}\Tonewire_asio.dll')) do
    Result := SuppressibleMsgBox(CustomMessage('InUse'), mbError, MB_RETRYCANCEL, IDCANCEL) = IDRETRY;
  while Result and not EndTonewire do
    Result := SuppressibleMsgBox(CustomMessage('StillRunning'), mbError, MB_RETRYCANCEL, IDCANCEL) = IDRETRY;
end;

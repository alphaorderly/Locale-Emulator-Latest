#ifndef AppVersion
  #define AppVersion "3.1.0"
#endif
#ifndef PayloadDir
  #error PayloadDir must be supplied by Scripts/Build.ps1
#endif
#ifndef OutputDir
  #define OutputDir "..\artifacts\installer"
#endif
#ifndef PackageSuffix
  #define PackageSuffix "-dev-unsigned"
#endif
#define ShellClsid "{C52B9871-E5E9-41FD-B84D-C5ACADBEC7AE}"

[Setup]
AppId={{D6A43565-7CD0-4D3F-80C8-25EA10FB0C3C}
AppName=Locale Emulator
AppVersion={#AppVersion}
AppPublisher=Locale Emulator maintainers
AppPublisherURL=https://github.com/alphaorderly/Locale-Emulator-Latest
DefaultDirName={autopf}\Locale Emulator
DefaultGroupName=Locale Emulator
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog commandline
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
MinVersion=10.0.19045
OutputDir={#OutputDir}
OutputBaseFilename=LocaleEmulator-{#AppVersion}-win-x64{#PackageSuffix}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
UninstallDisplayIcon={app}\LEGUI.exe
LicenseFile=..\COPYING.LESSER
CloseApplications=yes
CloseApplicationsFilter=LEGUI.exe,LEProc.exe,LEUpdater.exe,LEWorker.exe
RestartApplications=no
ChangesAssociations=yes
SetupLogging=yes
; This Boolean directive is evaluated inside PerformInstall's rollback
; transaction immediately before uninstall registration. Unlike file hooks,
; its exceptions are fatal. The exact Inno 6.7.3 behavior has a fault fixture.
CreateUninstallRegKey=FinalizeInstallation
#ifdef ProductionPackage
SignTool=ProductionSign
SignedUninstaller=yes
#endif

[Languages]
; Setup selects the entry matching the Windows display language, or the first.
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "ko"; MessagesFile: "compiler:Languages\Korean.isl"
Name: "ja"; MessagesFile: "compiler:Languages\Japanese.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#PayloadDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs uninsrestartdelete; Excludes: "LEConfig.xml,*.le.config"

[Icons]
Name: "{group}\Locale Emulator Profiles"; Filename: "{app}\LEGUI.exe"
Name: "{group}\{cm:UninstallProgram,Locale Emulator}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\Locale Emulator"; Filename: "{app}\LEGUI.exe"; Tasks: desktopicon

[Run]
; Setup starts postinstall entries as the original user, not elevated, so the
; first-run settings import keeps running in the correct profile.
Filename: "{app}\LEGUI.exe"; Description: "{cm:LaunchProgram,Locale Emulator}"; Flags: nowait postinstall skipifsilent

[Code]
const
  ClsidKey = 'Software\Classes\CLSID\{#ShellClsid}';
  ServerKey = ClsidKey + '\InprocServer32';
  MenuKey = 'Software\Classes\*\shellex\ContextMenuHandlers\{#ShellClsid}';
  ProductKey = 'Software\Locale Emulator';
  FriendlyName = 'LocaleEmulator.LEContextMenuHandler Class';
  ExpectedShellHash = '{#GetSHA256OfFile(PayloadDir + "\shell\" + AppVersion + "\LEContextMenuHandler.dll")}';
  ExpectedWorkerHash = '{#GetSHA256OfFile(PayloadDir + "\x86\LEWorker.exe")}';
  ExpectedLoaderHash = '{#GetSHA256OfFile(PayloadDir + "\x86\LoaderDll.dll")}';
  ExpectedCoreHash = '{#GetSHA256OfFile(PayloadDir + "\x86\LocaleEmulator.dll")}';
  ExpectedInventoryHash = '{#GetSHA256OfFile(PayloadDir + "\payload.sha256")}';

type
  TRegistrySnapshot = record
    Key: String;
    Name: String;
    KeyExisted: Boolean;
    Existed: Boolean;
    Value: String;
    ValueType: LongWord;
  end;

var
  RegistrationRoot: Integer;
  SavedValues: array of TRegistrySnapshot;
  RegistryChanged: Boolean;
  RegistrationCommitted: Boolean;
  OldServerPath: String;
  OldInstallPath: String;
  LegacyDirectory: String;

function GetFileAttributesW(FileName: String): LongWord;
  external 'GetFileAttributesW@kernel32.dll stdcall';

function OrdinaryPath(Path: String): Boolean;
var Attributes: LongWord;
begin
  Attributes := GetFileAttributesW(Path);
  Result := (Attributes <> $FFFFFFFF) and ((Attributes and $400) = 0);
end;

function VersionDirectoryName(Name: String): Boolean;
var Index, Dots: Integer;
begin
  Result := False;
  Dots := 0;
  if Length(Name) < 5 then Exit;
  if (Name[1] = '.') or (Name[Length(Name)] = '.') or (Pos('..', Name) <> 0) then Exit;
  for Index := 1 to Length(Name) do begin
    if Name[Index] = '.' then Dots := Dots + 1
    else if (Name[Index] < '0') or (Name[Index] > '9') then Exit;
  end;
  Result := (Dots = 2) or (Dots = 3);
end;

#include "RegistryTransaction.iss"

function ShellPath: String;
begin
  Result := ExpandConstant('{app}\shell\{#AppVersion}\LEContextMenuHandler.dll');
end;

function OwnedOldShell: Boolean;
var CanonicalApp, CanonicalFile, VersionDir, ShellDir: String;
begin
  Result := False;
  if OldInstallPath = '' then Exit;
  if (Length(OldServerPath) < 3) or (OldServerPath[2] <> ':') or (OldServerPath[3] <> '\') then Exit;
  CanonicalApp := ExpandFileName(ExpandConstant('{app}'));
  CanonicalFile := ExpandFileName(OldServerPath);
  VersionDir := ExtractFileDir(CanonicalFile);
  ShellDir := ExtractFileDir(VersionDir);
  Result := (CompareText(ExpandFileName(OldInstallPath), CanonicalApp) = 0) and
    (CompareText(ShellDir, AddBackslash(CanonicalApp) + 'shell') = 0) and
    VersionDirectoryName(ExtractFileName(VersionDir)) and
    (CompareText(ExtractFileName(CanonicalFile), 'LEContextMenuHandler.dll') = 0) and
    OrdinaryPath(CanonicalApp) and OrdinaryPath(ShellDir) and
    OrdinaryPath(VersionDir) and OrdinaryPath(CanonicalFile);
  if Result then OldServerPath := CanonicalFile;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var CodeBase: String;
begin
  Result := '';
  if IsAdminInstallMode then RegistrationRoot := HKLM64 else RegistrationRoot := HKCU64;
  RegQueryStringValue(RegistrationRoot, ServerKey, '', OldServerPath);
  RegQueryStringValue(RegistrationRoot, ProductKey, 'InstallDirectory', OldInstallPath);
  RegQueryStringValue(RegistrationRoot, ProductKey, 'LegacyInstallDirectory', LegacyDirectory);
  if LegacyDirectory = '' then begin
    if RegQueryStringValue(RegistrationRoot, ServerKey, 'CodeBase', CodeBase) and
      (CompareText(ExtractFileName(CodeBase), 'LEContextMenuHandler.dll') = 0) then begin
      { The old managed registration uses a file:/// URI. Percent decoding is
        performed by the first-run migration reader, not by Setup. }
      LegacyDirectory := ExtractFileDir(CodeBase);
    end else if (OldInstallPath <> '') and
      FileExists(AddBackslash(OldInstallPath) + 'LEConfig.xml') then
      LegacyDirectory := OldInstallPath;
  end;
  SaveValue(ClsidKey, '');
  SaveValue(ServerKey, '');
  SaveValue(ServerKey, 'ThreadingModel');
  SaveValue(MenuKey, '');
  SaveValue(ProductKey, 'InstallDirectory');
  SaveValue(ProductKey, 'ShellDllPath');
  SaveValue(ProductKey, 'LegacyInstallDirectory');
end;

procedure VerifyFile(Path, ExpectedHash: String);
begin
  if not FileExists(Path) or (CompareText(GetSHA256OfFile(Path), ExpectedHash) <> 0) then
    RaiseException('Installed file failed SHA-256 verification: ' + Path);
end;

procedure VerifyPayloadInventory;
var Lines: TArrayOfString;
    Index: Integer;
    RelativeName, FullPath, RootPath, InventoryPath: String;
begin
  RootPath := AddBackslash(ExpandFileName(ExpandConstant('{app}')));
  InventoryPath := RootPath + 'payload.sha256';
  VerifyFile(InventoryPath, ExpectedInventoryHash);
  if not LoadStringsFromFile(InventoryPath, Lines) then
    RaiseException('Unable to read installed payload inventory.');
  if (GetArrayLength(Lines) = 0) or (GetArrayLength(Lines) > 10000) then
    RaiseException('Invalid installed payload inventory size.');
  for Index := 0 to GetArrayLength(Lines) - 1 do begin
    if (Length(Lines[Index]) < 67) or (Copy(Lines[Index], 65, 2) <> '  ') then
      RaiseException('Invalid installed payload inventory entry.');
    RelativeName := Copy(Lines[Index], 67, Length(Lines[Index]));
    StringChangeEx(RelativeName, '/', '\', True);
    FullPath := ExpandFileName(RootPath + RelativeName);
    if (Pos(':', RelativeName) <> 0) or
      (Pos(Lowercase(RootPath), Lowercase(FullPath)) <> 1) then
      RaiseException('Installed payload entry is outside the application folder.');
    VerifyFile(FullPath, Copy(Lines[Index], 1, 64));
  end;
end;

procedure CommitRegistration;
var FailureMessage: String;
begin
    VerifyPayloadInventory;
    VerifyFile(ShellPath, ExpectedShellHash);
    VerifyFile(ExpandConstant('{app}\x86\LEWorker.exe'), ExpectedWorkerHash);
    VerifyFile(ExpandConstant('{app}\x86\LoaderDll.dll'), ExpectedLoaderHash);
    VerifyFile(ExpandConstant('{app}\x86\LocaleEmulator.dll'), ExpectedCoreHash);
    RegistryChanged := True;
    try
      WriteValue(ClsidKey, '', FriendlyName);
      WriteValue(ServerKey, '', ShellPath);
      WriteValue(ServerKey, 'ThreadingModel', 'Apartment');
      WriteValue(MenuKey, '', '{#ShellClsid}');
      WriteValue(ProductKey, 'InstallDirectory', ExpandConstant('{app}'));
      WriteValue(ProductKey, 'ShellDllPath', ShellPath);
      if LegacyDirectory <> '' then WriteValue(ProductKey, 'LegacyInstallDirectory', LegacyDirectory);
    except
      FailureMessage := GetExceptionMessage;
      if RestoreRegistration then
        RaiseException('Shell registration failed and the previous registration was restored. ' + FailureMessage)
      else
        RaiseException('Shell registration failed and restoration was incomplete. ' + FailureMessage);
    end;
end;

function FinalizeInstallation: Boolean;
begin
  if not RegistrationCommitted then begin
    CommitRegistration;
    RegistrationCommitted := True;
  end;
  Result := True;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then begin
    { At this point the fatal finalization directive completed. }
    RegistryChanged := False;
    { Only the previous DLL registered by this installation is queued. No
      recursive deletion and no cleanup of another installation's files. }
    if OwnedOldShell and (CompareText(OldServerPath, ShellPath) <> 0) and FileExists(OldServerPath) then
      RestartReplace(OldServerPath, '');
  end;
end;

procedure DeinitializeSetup;
begin
  if RegistryChanged and not RestoreRegistration then
    Log('ERROR: prior shell registration could not be fully restored.');
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var RegisteredPath, MenuValue, FailureMessage: String;
    OwnServer, OwnProduct: Boolean;
begin
  if CurUninstallStep = usUninstall then begin
    if IsAdminInstallMode then RegistrationRoot := HKLM64 else RegistrationRoot := HKCU64;
    OwnServer := RegQueryStringValue(RegistrationRoot, ServerKey, '', RegisteredPath) and
      (CompareText(RegisteredPath, ShellPath) = 0);
    OwnProduct := RegQueryStringValue(RegistrationRoot, ProductKey, 'InstallDirectory', RegisteredPath) and
      (CompareText(RegisteredPath, ExpandConstant('{app}')) = 0);
    if OwnServer then begin
      SaveValue(ClsidKey, '');
      SaveValue(ServerKey, '');
      SaveValue(ServerKey, 'ThreadingModel');
      SaveValue(MenuKey, '');
    end;
    if OwnProduct then begin
      SaveValue(ProductKey, 'InstallDirectory');
      SaveValue(ProductKey, 'ShellDllPath');
    end;
    try
      if OwnServer then begin
        if RegQueryStringValue(RegistrationRoot, MenuKey, '', MenuValue) and
          ((CompareText(MenuValue, '{#ShellClsid}') = 0) or (CompareText(MenuValue, FriendlyName) = 0)) then
          DeleteValueChecked(MenuKey, '');
        { Remove only owned values. Recursive key deletion would erase legacy
          or third-party subkeys that the value-level rollback cannot restore. }
        DeleteMatchingValue(ServerKey, '', ShellPath);
        DeleteMatchingValue(ServerKey, 'ThreadingModel', 'Apartment');
        DeleteMatchingValue(ClsidKey, '', FriendlyName);
        RegDeleteKeyIfEmpty(RegistrationRoot, MenuKey);
        RegDeleteKeyIfEmpty(RegistrationRoot, ServerKey);
        RegDeleteKeyIfEmpty(RegistrationRoot, ClsidKey);
      end;
      if OwnProduct then begin
        DeleteValueChecked(ProductKey, 'InstallDirectory');
        DeleteMatchingValue(ProductKey, 'ShellDllPath', ShellPath);
      { Preserve first-run migration metadata and all user profiles. }
        RegDeleteKeyIfEmpty(RegistrationRoot, ProductKey);
      end;
    except
      FailureMessage := GetExceptionMessage;
      if RestoreRegistration then
        RaiseException('Uninstall could not remove registration; previous registration was restored. ' + FailureMessage)
      else
        RaiseException('Uninstall could not remove registration and restoration was incomplete. ' + FailureMessage);
    end;
  end;
end;

#ifndef FixtureSource
  #error FixtureSource must point at the test payload
#endif
#ifndef FixtureDestination
  #error FixtureDestination must point at an isolated test directory
#endif
#ifndef FixtureCase
  #define FixtureCase "success"
#endif

[Setup]
AppId=LocaleEmulatorInstallerTransactionFixture
AppName=Locale Emulator installation transaction fixture
AppVersion=1.0
DefaultDirName={#FixtureDestination}
UsePreviousAppDir=no
UsePreviousLanguage=no
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
Uninstallable=yes
CreateUninstallRegKey=FinalizeFixture
CreateAppDir=yes
OutputBaseFilename=installer-transaction-{#FixtureCase}
Compression=none
SolidCompression=no
CloseApplications=no
RestartApplications=no
SetupLogging=yes

[Files]
Source: "{#FixtureSource}"; DestDir: "{app}"; DestName: "payload.txt"; Flags: ignoreversion

[Code]
function FinalizeFixture: Boolean;
begin
  if not FileExists(ExpandConstant('{app}\payload.txt')) then
    RaiseException('The fixture payload was not copied before commit.');
#ifdef InjectFailure
  Log('LE_TEST_EXPECTED_REGISTRATION_FAILURE');
  RaiseException('LE_TEST_EXPECTED_REGISTRATION_FAILURE');
#endif
  { Test the production commit timing without creating an Add/Remove Programs
    entry. Uninstaller files are confined to this workspace fixture directory. }
  Result := False;
end;

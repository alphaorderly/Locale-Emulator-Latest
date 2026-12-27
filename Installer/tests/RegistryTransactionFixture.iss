#ifndef FixtureSource
  #error FixtureSource is required
#endif
#ifndef FixtureDestination
  #error FixtureDestination is required
#endif
#ifndef FixtureRegistryKey
  #error FixtureRegistryKey is required
#endif

[Setup]
AppId=LocaleEmulatorRegistryTransactionFixture
AppName=Locale Emulator isolated registry transaction fixture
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
OutputBaseFilename=registry-transaction-fixture
Compression=none
SolidCompression=no
CloseApplications=no
RestartApplications=no
SetupLogging=yes

[Files]
Source: "{#FixtureSource}"; DestDir: "{app}"; DestName: "payload.txt"; Flags: ignoreversion

[Code]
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

#include "..\RegistryTransaction.iss"

procedure Check(Condition: Boolean; Message: String);
begin
  if not Condition then RaiseException(Message);
end;

function StringEquals(Key, Name, Expected: String): Boolean;
var Value: String;
begin
  Result := RegQueryStringValue(RegistrationRoot, Key, Name, Value) and (Value = Expected);
end;

function FinalizeFixture: Boolean;
var Key: String;
    DwordValue: Cardinal;
    Rejected: Boolean;
begin
  RegistrationRoot := HKCU64;
  Key := '{#FixtureRegistryKey}';
  Check(Pos('Software\LocaleEmulator.TestFixture\', Key) = 1, 'Unsafe fixture registry location.');
  Check(not RegKeyExists(RegistrationRoot, Key), 'The unique fixture key already exists.');
  try
    Check(RegWriteStringValue(RegistrationRoot, Key, 'Original', 'before'), 'Unable to prepare string fixture.');
    SaveValue(Key, 'Original');
    SaveValue(Key, 'Created');
    WriteValue(Key, 'Original', 'after');
    WriteValue(Key, 'Created', 'new');
    Check(RestoreRegistration, 'String rollback failed.');
    Check(StringEquals(Key, 'Original', 'before'), 'Original string bytes were not restored.');
    Check(not RegValueExists(RegistrationRoot, Key, 'Created'), 'Created value survived rollback.');
    Check(RestoreRegistration, 'Repeated rollback failed.');
    Log('LE_TEST_PASS string-and-absent-value-rollback');

    SetArrayLength(SavedValues, 0);
    WriteValue(Key + '\ExistingEmpty', 'Prepare', 'remove');
    DeleteValueChecked(Key + '\ExistingEmpty', 'Prepare');
    Check(RegKeyExists(RegistrationRoot, Key + '\ExistingEmpty'), 'Unable to prepare an existing empty key.');
    SaveValue(Key + '\ExistingEmpty', 'Created');
    SaveValue(Key + '\NewKey', 'Created');
    WriteValue(Key + '\ExistingEmpty', 'Created', 'new');
    WriteValue(Key + '\NewKey', 'Created', 'new');
    Check(RestoreRegistration, 'Key-existence rollback failed.');
    Check(RegKeyExists(RegistrationRoot, Key + '\ExistingEmpty'), 'The original empty key was deleted.');
    Check(not RegValueExists(RegistrationRoot, Key + '\ExistingEmpty', 'Created'), 'The new value remained in the original empty key.');
    Check(not RegKeyExists(RegistrationRoot, Key + '\NewKey'), 'The newly created key survived rollback.');
    Check(RestoreRegistration, 'Repeated key-existence rollback failed.');
    Check(RegKeyExists(RegistrationRoot, Key + '\ExistingEmpty'), 'Repeated rollback deleted the original empty key.');
    Log('LE_TEST_PASS preserve-existing-empty-key-and-remove-new-key');

    SetArrayLength(SavedValues, 0);
    Check(RegWriteExpandStringValue(RegistrationRoot, Key, 'Expanded', '%TEMP%\Locale Emulator'), 'Unable to prepare expandable string.');
    SaveValue(Key, 'Expanded');
    WriteValue(Key, 'Expanded', 'changed-to-REG_SZ');
    Check(RestoreRegistration, 'Expandable string rollback failed.');
    Check(QueryValueType(Key, 'Expanded') = 2, 'REG_EXPAND_SZ type was lost.');
    Check(StringEquals(Key, 'Expanded', '%TEMP%\Locale Emulator'), 'Expandable string data was changed.');
    Log('LE_TEST_PASS expandable-string-type-and-data');

    SetArrayLength(SavedValues, 0);
    WriteValue(Key, 'Owned', 'our-file.dll');
    WriteValue(Key, 'Unrelated', 'another-file.dll');
    WriteValue(Key + '\UnrelatedSubkey', '', 'keep');
    DeleteMatchingValue(Key, 'Owned', 'our-file.dll');
    DeleteMatchingValue(Key, 'Unrelated', 'our-file.dll');
    RegDeleteKeyIfEmpty(RegistrationRoot, Key);
    Check(not RegValueExists(RegistrationRoot, Key, 'Owned'), 'Owned value was not removed.');
    Check(StringEquals(Key, 'Unrelated', 'another-file.dll'), 'Unrelated value was removed.');
    Check(StringEquals(Key + '\UnrelatedSubkey', '', 'keep'), 'Unrelated subkey was removed.');
    Log('LE_TEST_PASS preserve-unrelated-values-and-subkeys');

    WriteValue(Key, 'Owned', 'our-file.dll');
    SaveValue(Key, 'Owned');
    DeleteMatchingValue(Key, 'Owned', 'our-file.dll');
    Check(RestoreRegistration, 'Partial-removal rollback failed.');
    Check(StringEquals(Key, 'Owned', 'our-file.dll'), 'Removed owned value was not restored.');
    Check(StringEquals(Key + '\UnrelatedSubkey', '', 'keep'), 'Partial rollback touched unrelated subkeys.');
    Log('LE_TEST_PASS partial-removal-rollback');

    SetArrayLength(SavedValues, 0);
    SaveValue(Key, 'Owned');
    WriteValue(Key, 'Owned', 'changed-before-failure');
    Rejected := False;
    try
      { A registry key name beyond the Windows limit causes a real failed
        write, without changing ACLs or touching any protected hive. }
      WriteValue(Key + '\' + StringOfChar('x', 512), '', 'invalid');
    except
      Rejected := True;
      Check(RestoreRegistration, 'Failed-write rollback failed.');
    end;
    Check(Rejected, 'The intentionally invalid registry write succeeded.');
    Check(StringEquals(Key, 'Owned', 'our-file.dll'), 'Prior value was not restored after failed write.');
    Log('LE_TEST_PASS failed-write-restores-prior-values');

    SetArrayLength(SavedValues, 0);
    Check(RegWriteDWordValue(RegistrationRoot, Key, 'Dword', 17), 'Unable to prepare non-string fixture.');
    Rejected := False;
    try SaveValue(Key, 'Dword'); except Rejected := True; end;
    Check(Rejected, 'Unsupported registry type was accepted.');
    Check(RegQueryDWordValue(RegistrationRoot, Key, 'Dword', DwordValue) and (DwordValue = 17), 'Unsupported value was changed.');
    Log('LE_TEST_PASS unsupported-type-preserved');
  finally
    if RegKeyExists(RegistrationRoot, Key) then
      Check(RegDeleteKeyIncludingSubkeys(RegistrationRoot, Key), 'Unable to clean unique fixture registry key.');
  end;
  Check(not RegKeyExists(RegistrationRoot, Key), 'Fixture registry key was not removed.');
  Log('LE_TEST_PASS registry-fixture-cleanup');
  Result := False;
end;

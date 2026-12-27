{ Shared by the real installer and the isolated registry transaction fixture.
  The caller declares TRegistrySnapshot, RegistrationRoot, SavedValues and
  RegistryChanged. Only explicit 64-bit HKCU/HKLM string values are changed. }

function LERegOpenKeyEx(RootKey: LongWord; SubKey: String; Options, Access: LongWord; var Key: LongWord): LongInt;
  external 'RegOpenKeyExW@advapi32.dll stdcall';
function LERegQueryValueType(Key: LongWord; Name: String; Reserved: LongWord; var ValueType: LongWord; Data: LongWord; var Size: LongWord): LongInt;
  external 'RegQueryValueExW@advapi32.dll stdcall';
function LERegCloseKey(Key: LongWord): LongInt;
  external 'RegCloseKey@advapi32.dll stdcall';

function QueryValueType(KeyName, ValueName: String): LongWord;
var Root, Key: LongWord;
    Size: LongWord;
begin
  if RegistrationRoot = HKCU64 then Root := HKCU
  else if RegistrationRoot = HKLM64 then Root := HKLM
  else RaiseException('Registry transaction requires an explicit 64-bit hive.');
  { KEY_QUERY_VALUE | KEY_WOW64_64KEY }
  if LERegOpenKeyEx(Root, KeyName, 0, $101, Key) <> 0 then
    RaiseException('Unable to query registry value type: ' + KeyName);
  try
    Size := 0;
    if LERegQueryValueType(Key, ValueName, 0, Result, 0, Size) <> 0 then
      RaiseException('Unable to snapshot registry value type: ' + KeyName + '\' + ValueName);
  finally
    LERegCloseKey(Key);
  end;
end;

procedure SaveValue(Key, Name: String);
var Count: Integer;
begin
  Count := GetArrayLength(SavedValues);
  SetArrayLength(SavedValues, Count + 1);
  SavedValues[Count].Key := Key;
  SavedValues[Count].Name := Name;
  SavedValues[Count].KeyExisted := RegKeyExists(RegistrationRoot, Key);
  SavedValues[Count].Existed := RegValueExists(RegistrationRoot, Key, Name);
  if SavedValues[Count].Existed then begin
    if not RegQueryStringValue(RegistrationRoot, Key, Name, SavedValues[Count].Value) then
      RaiseException('Unable to snapshot existing shell registration: ' + Key + '\' + Name);
    SavedValues[Count].ValueType := QueryValueType(Key, Name);
    if (SavedValues[Count].ValueType <> 1) and (SavedValues[Count].ValueType <> 2) then
      RaiseException('Unsupported existing registry value type: ' + Key + '\' + Name);
  end;
end;

function RestoreRegistration: Boolean;
var Index: Integer;
begin
  Result := True;
  for Index := GetArrayLength(SavedValues) - 1 downto 0 do begin
    if SavedValues[Index].Existed then begin
      if SavedValues[Index].ValueType = 2 then begin
        if not RegWriteExpandStringValue(RegistrationRoot, SavedValues[Index].Key, SavedValues[Index].Name, SavedValues[Index].Value) then Result := False;
      end else begin
        if not RegWriteStringValue(RegistrationRoot, SavedValues[Index].Key, SavedValues[Index].Name, SavedValues[Index].Value) then Result := False;
      end;
    end else begin
      if RegValueExists(RegistrationRoot, SavedValues[Index].Key, SavedValues[Index].Name) and
        not RegDeleteValue(RegistrationRoot, SavedValues[Index].Key, SavedValues[Index].Name) then Result := False;
      if not SavedValues[Index].KeyExisted then
        RegDeleteKeyIfEmpty(RegistrationRoot, SavedValues[Index].Key);
    end;
  end;
  RegistryChanged := False;
end;

procedure WriteValue(Key, Name, Value: String);
begin
  if not RegWriteStringValue(RegistrationRoot, Key, Name, Value) then
    RaiseException('Unable to write shell registration: ' + Key + '\' + Name);
end;

procedure DeleteValueChecked(Key, Name: String);
begin
  if RegValueExists(RegistrationRoot, Key, Name) and
    not RegDeleteValue(RegistrationRoot, Key, Name) then
    RaiseException('Unable to remove installation value: ' + Key + '\' + Name);
end;

procedure DeleteMatchingValue(Key, Name, Expected: String);
var Value: String;
begin
  if RegQueryStringValue(RegistrationRoot, Key, Name, Value) and
    (CompareText(Value, Expected) = 0) then DeleteValueChecked(Key, Name);
end;

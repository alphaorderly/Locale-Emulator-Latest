param([Parameter(Mandatory = $true)][string]$WorkerPath)
$ErrorActionPreference = 'Stop'
$sourceWorker = (Resolve-Path -LiteralPath $WorkerPath).Path
$testDirectory = Join-Path (Split-Path -Parent $sourceWorker) ('profile-save-test-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testDirectory | Out-Null
$saveWorker = Join-Path $testDirectory 'LEWorker.exe'
Copy-Item -LiteralPath $sourceWorker -Destination $saveWorker
$profilePath = Join-Path $testDirectory '한글 application.exe.le.config'
$profileGuid = '12345678-1234-5678-90ab-1234567890ab'
function Invoke-ProfileSave([string]$Path, [string]$Name, [string]$Parameter, [uint32]$ExpectedError = 0, [string]$Guid = $profileGuid) {
    $pipeName = 'LEProfile-Test-' + [Guid]::NewGuid().ToString('N')
    $options = [IO.Pipes.PipeOptions]::Asynchronous -bor [IO.Pipes.PipeOptions]::CurrentUserOnly
    $pipe = [IO.Pipes.NamedPipeServerStream]::new($pipeName, [IO.Pipes.PipeDirection]::InOut, 1,
        [IO.Pipes.PipeTransmissionMode]::Byte, $options)
    $timeout = [Threading.CancellationTokenSource]::new(15000)
    $process = $null
    try {
        $connection = $pipe.WaitForConnectionAsync($timeout.Token)
        $process = Start-Process -FilePath $saveWorker -ArgumentList @('--save-profile', '--pipe', $pipeName, '--parent-pid', "$PID") -WindowStyle Hidden -PassThru
        $connection.GetAwaiter().GetResult()
        $memory = [IO.MemoryStream]::new()
        $payload = [IO.BinaryWriter]::new($memory, [Text.Encoding]::Unicode, $true)
        $payload.Write([uint32]63)
        foreach ($value in @($Path, $Name, $Guid, $Parameter, 'ja-JP', 'Tokyo Standard Time')) {
            $bytes = [Text.Encoding]::Unicode.GetBytes($value)
            $payload.Write([uint32]$bytes.Length)
            $payload.Write($bytes)
        }
        $payload.Flush()
        $body = $memory.ToArray()
        $writer = [IO.BinaryWriter]::new($pipe, [Text.Encoding]::Unicode, $true)
        $writer.Write([uint32]0x3157454c); $writer.Write([uint16]1); $writer.Write([uint16]5)
        $writer.Write([uint32]$body.Length); $writer.Write($body); $writer.Flush()
        function Read-Bytes([int]$Length) {
            $result = [byte[]]::new($Length)
            $offset = 0
            while ($offset -lt $Length) {
                $read = $pipe.ReadAsync($result, $offset, $Length - $offset, $timeout.Token).GetAwaiter().GetResult()
                if ($read -eq 0) { throw 'The profile helper disconnected early.' }
                $offset += $read
            }
            return ,$result
        }
        $header = Read-Bytes 12
        if ([BitConverter]::ToUInt32($header, 0) -ne 0x3157454c -or [BitConverter]::ToUInt16($header, 4) -ne 1) { throw 'Invalid profile helper protocol.' }
        $kind = [BitConverter]::ToUInt16($header, 6)
        $length = [BitConverter]::ToUInt32($header, 8)
        if ($length -gt 1048576) { throw 'Oversized profile response.' }
        $response = Read-Bytes ([int]$length)
        $errorCode = [BitConverter]::ToUInt32($response, 0)
        if (($ExpectedError -eq 0 -and ($kind -ne 3 -or $errorCode -ne 0)) -or
            ($ExpectedError -ne 0 -and ($kind -ne 4 -or $errorCode -ne $ExpectedError))) {
            throw "Unexpected profile helper response kind=$kind error=$errorCode (expected $ExpectedError)."
        }
        if (-not $process.WaitForExit(15000)) { throw 'The profile helper did not exit.' }
    } finally { $timeout.Dispose(); $pipe.Dispose(); if ($null -ne $process) { $process.Dispose() } }
}

$originalName = "한글 & `"이름`""
$originalParameter = "`"a < b & c`"`r`n한국어"
Invoke-ProfileSave $profilePath $originalName $originalParameter
[xml]$saved = Get-Content -LiteralPath $profilePath -Raw -Encoding UTF8
$originalXml = Get-Content -LiteralPath $profilePath -Raw -Encoding UTF8
if ($saved.LEConfig.Profiles.Profile.Name -ne $originalName -or
    $saved.LEConfig.Profiles.Profile.Parameter -ne $originalParameter -or
    $saved.LEConfig.Profiles.Profile.Guid -ne $profileGuid -or
    $saved.LEConfig.Profiles.Profile.RedirectRegistry -ne 'true' -or
    $saved.LEConfig.Profiles.Profile.RegionPatch -ne 'true') { throw 'Profile XML did not preserve values.' }
$firstHash = (Get-FileHash -LiteralPath $profilePath).Hash
Invoke-ProfileSave $profilePath 'second profile' 'second value'
if ((Get-FileHash -LiteralPath ($profilePath + '.bak')).Hash -ne $firstHash) { throw 'The previous profile was not backed up.' }
Invoke-ProfileSave $profilePath 'third profile' 'third value'
$beforeLock = (Get-FileHash -LiteralPath $profilePath).Hash
$lock = [IO.FileStream]::new($profilePath + '.lock', [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
try { Invoke-ProfileSave $profilePath 'locked update' '' 32 } finally { $lock.Dispose() }
if ((Get-FileHash -LiteralPath $profilePath).Hash -ne $beforeLock) { throw 'A locked profile was changed.' }
foreach ($invalid in @('<LEConfig>', '<Other><Profiles/></Other>', '<LEConfig><Profiles><Profile/></Profiles></LEConfig>',
    '<!DOCTYPE LEConfig [<!ENTITY x "text">]><LEConfig><Profiles/></LEConfig>')) {
    [IO.File]::WriteAllText($profilePath, $invalid, [Text.UTF8Encoding]::new($false))
    $invalidHash = (Get-FileHash -LiteralPath $profilePath).Hash
    Invoke-ProfileSave $profilePath 'attempted overwrite' '' 13
    if ((Get-FileHash -LiteralPath $profilePath).Hash -ne $invalidHash) { throw 'An invalid profile was overwritten.' }
}
$aliasDocument = [xml]$originalXml
$aliasProfile = $aliasDocument.LEConfig.Profiles.Profile.CloneNode($true)
$aliasProfile.SetAttribute('Guid', $profileGuid.Replace('-', '').ToUpperInvariant())
$aliasDocument.LEConfig.Profiles.AppendChild($aliasProfile) | Out-Null
[IO.File]::WriteAllText($profilePath, $aliasDocument.OuterXml, [Text.UTF8Encoding]::new($false))
$aliasHash = (Get-FileHash -LiteralPath $profilePath).Hash
Invoke-ProfileSave $profilePath 'attempted alias overwrite' '' 13
if ((Get-FileHash -LiteralPath $profilePath).Hash -ne $aliasHash) { throw 'A duplicate GUID alias profile was overwritten.' }
Invoke-ProfileSave ($profilePath + ':stream') 'invalid ADS' '' 123
Invoke-ProfileSave (Join-Path $testDirectory 'wrong.xml') 'invalid suffix' '' 123
Invoke-ProfileSave (Join-Path $testDirectory 'invalid-guid.le.config') 'invalid GUID' '' 87 'not-a-guid'
if (Get-ChildItem -LiteralPath $testDirectory -Filter '*.tmp') { throw 'A temporary profile file was left behind.' }
'Native profile-save creation, UTF-8 escaping, replacement/backup, lock refusal, malformed/DTD/duplicate-GUID protection, and path/GUID rejection verified without core DLLs.'

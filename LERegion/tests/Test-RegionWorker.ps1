#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string] $WorkerPath,
    [Parameter(Mandatory = $true)][string] $ProbePath,
    [ValidateSet('ja-JP', 'ko-KR', 'zh-CN', 'zh-TW')][string] $Locale = 'ja-JP',
    [switch] $RegionOff,
    [switch] $Suspended,
    [switch] $Redirected,
    [switch] $SpawnChild,
    [switch] $NoUiHook,
    [switch] $MockApp,
    [ValidateSet('static', 'dynamic', 'dll')][string] $Fixture = 'static',
    [switch] $UnsupportedEntry,
    [switch] $ReloadUser32,
    [switch] $RunMatrix,
    [string] $ReportDirectory
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$workerAbsolute = (Resolve-Path -LiteralPath $WorkerPath).Path
$probeAbsolute = (Resolve-Path -LiteralPath $ProbePath).Path
if (-not $ReportDirectory) {
    $ReportDirectory = Join-Path ([IO.Path]::GetTempPath()) ('le-region-worker-' + [Guid]::NewGuid().ToString('N'))
}
New-Item -ItemType Directory -Path $ReportDirectory -Force | Out-Null
$ReportDirectory = [IO.Path]::GetFullPath($ReportDirectory)
if ($RunMatrix) {
    $caseNumber = 0
    $caseProofs = @()
    $matrixHashes = @{}
    foreach ($testLocale in @('ja-JP', 'ko-KR')) {
        foreach ($testRedirected in @($false, $true)) {
            $modes = @('normal', 'suspended', 'child', 'off', 'ui-independent', 'mock-allow', 'mock-block', 'mock-suspended')
            if ($Fixture -ne 'static') { $modes += 'reload' }
            foreach ($mode in $modes) {
                $caseNumber++
                $parameters = @{
                    WorkerPath = $workerAbsolute; ProbePath = $probeAbsolute; Locale = $testLocale; Fixture = $Fixture
                    Redirected = $testRedirected; ReportDirectory = (Join-Path $ReportDirectory ("case-$caseNumber"))
                    Suspended = ($mode -eq 'suspended' -or $mode -eq 'mock-suspended'); SpawnChild = ($mode -eq 'child')
                    RegionOff = ($mode -eq 'off' -or $mode -eq 'mock-block'); NoUiHook = ($mode -eq 'ui-independent')
                    MockApp = $mode.StartsWith('mock-')
                    ReloadUser32 = ($mode -eq 'reload')
                }
                & $PSCommandPath @parameters
                $caseProof = Join-Path $parameters.ReportDirectory 'verification.json'
                $proof = Get-Content -LiteralPath $caseProof -Raw | ConvertFrom-Json
                if (-not $proof.passed) { throw "Region matrix case $caseNumber did not produce passing evidence." }
                foreach ($binary in $proof.binaries) {
                    if ($matrixHashes.ContainsKey($binary.path) -and $matrixHashes[$binary.path] -ne $binary.sha256) {
                        throw "Region matrix cases used different builds of $($binary.path)."
                    }
                    $matrixHashes[$binary.path] = $binary.sha256
                }
                $caseProofs += [IO.Path]::GetRelativePath($ReportDirectory, $caseProof)
            }
        }
    }
    foreach ($binary in $matrixHashes.Keys) {
        if ((Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash.ToLowerInvariant() -ne $matrixHashes[$binary]) {
            throw "A region matrix binary changed before verification completed: $binary"
        }
    }
    $matrixProof = [ordered]@{
        schemaVersion = 1; passed = $true; caseCount = $caseNumber; fixture = $Fixture
        completedUtc = [DateTimeOffset]::UtcNow.ToString('O'); cases = $caseProofs; binaries = $matrixHashes
    }
    [IO.File]::WriteAllText((Join-Path $ReportDirectory 'matrix-verification.json'), ($matrixProof | ConvertTo-Json -Depth 8), [Text.UTF8Encoding]::new($false))
    Write-Host "PASS region worker matrix fixture=$Fixture : $caseNumber cases. Evidence: $ReportDirectory"
    return
}
if ($RegionOff -and $SpawnChild) { throw 'The region-off case is separate from the region-propagation child case.' }
if ($UnsupportedEntry -and ($RegionOff -or $Fixture -eq 'static')) { throw 'The unsupported-entry case requires a region-enabled deferred-load fixture.' }
if ($ReloadUser32 -and ($RegionOff -or $Fixture -eq 'static')) { throw 'The reload case requires a region-enabled deferred-load fixture.' }
$binaryPaths = @($workerAbsolute, $probeAbsolute)
foreach ($name in @('LoaderDll.dll', 'LocaleEmulator.dll', 'core.sha256')) { $binaryPaths += Join-Path (Split-Path -Parent $workerAbsolute) $name }
if ($Fixture -eq 'dll') { $binaryPaths += Join-Path (Split-Path -Parent $probeAbsolute) 'LERegion.Payload.dll' }
$initialHashes = @{}
foreach ($binary in $binaryPaths) { $initialHashes[$binary] = (Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash.ToLowerInvariant() }
$flags = [uint32]$(if ($NoUiHook) { 0 } else { 1 })
if (-not $RegionOff) { $flags = $flags -bor 16 }
if ($Suspended) { $flags = $flags -bor 8 }
$localeSettings = @{
    'ja-JP' = @{ codePage=932; lcid=1041; charset=128; timezone='Tokyo Standard Time'; bias=-540 }
    'ko-KR' = @{ codePage=949; lcid=1042; charset=129; timezone='Korea Standard Time'; bias=-540 }
    'zh-CN' = @{ codePage=936; lcid=2052; charset=134; timezone='China Standard Time'; bias=-480 }
    'zh-TW' = @{ codePage=950; lcid=1028; charset=136; timezone='Taipei Standard Time'; bias=-480 }
}
$selectedLocale = $localeSettings[$Locale]
$codePage = [uint32]$selectedLocale.codePage
$lcid = [uint32]$selectedLocale.lcid
$charset = [uint32]$selectedLocale.charset
$timezone = $selectedLocale.timezone
$timezoneBias = [int]$selectedLocale.bias
$reportPath = Join-Path $ReportDirectory ('region-probe-' + [Guid]::NewGuid().ToString('N') + '.txt')
$pipeName = 'LERegion-Test-' + [Guid]::NewGuid().ToString('N')
$options = [IO.Pipes.PipeOptions]::Asynchronous -bor [IO.Pipes.PipeOptions]::CurrentUserOnly
$pipe = [IO.Pipes.NamedPipeServerStream]::new($pipeName, [IO.Pipes.PipeDirection]::InOut, 1,
    [IO.Pipes.PipeTransmissionMode]::Byte, $options)
$timeout = [Threading.CancellationTokenSource]::new(30000)
$process = $null
$target = $null
$redirectFiles = @()
$bodyStream = $null
$bodyWriter = $null
$writer = $null
if ($null -eq ('LERegionWorkerNative' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class LERegionWorkerNative {
    [DllImport("kernel32.dll", SetLastError=true)] public static extern IntPtr OpenThread(uint access, bool inherit, uint id);
    [DllImport("kernel32.dll", SetLastError=true)] public static extern uint ResumeThread(IntPtr thread);
    [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll", SetLastError=true)] public static extern bool GetNamedPipeClientProcessId(SafePipeHandle pipe, out uint pid);
}
'@
}
function Read-Exact([int] $Length) {
    $bytes = [byte[]]::new($Length)
    $offset = 0
    $deadline = [Threading.CancellationTokenSource]::new(30000)
    try {
        while ($offset -lt $Length) {
            $count = $pipe.ReadAsync($bytes, $offset, $Length - $offset, $deadline.Token).GetAwaiter().GetResult()
            if ($count -eq 0) { throw 'The worker disconnected before returning a complete region test frame.' }
            $offset += $count
        }
        return ,$bytes
    } finally { $deadline.Dispose() }
}
function Read-Frame {
    $header = Read-Exact 12
    $length = [BitConverter]::ToUInt32($header, 8)
    if ([BitConverter]::ToUInt32($header, 0) -ne 0x3157454c -or [BitConverter]::ToUInt16($header, 4) -ne 1 -or $length -gt 1048576) {
        throw 'Invalid region worker response frame.'
    }
    $kind = [BitConverter]::ToUInt16($header, 6)
    $bytes = Read-Exact ([int]$length)
    if ($kind -eq 4) {
        if ($length -lt 8) { throw 'Invalid failure response.' }
        $messageLength = [BitConverter]::ToUInt32($bytes, 4)
        if ($messageLength -gt $length - 8 -or $messageLength % 2 -ne 0) { throw 'Invalid failure message.' }
        if (-not $UnsupportedEntry) {
            throw ('Region worker failure {0}: {1}' -f [BitConverter]::ToUInt32($bytes, 0), [Text.Encoding]::Unicode.GetString($bytes, 8, [int]$messageLength))
        }
    }
    return [pscustomobject]@{ Kind = $kind; Bytes = $bytes }
}
function Write-Verification([string] $Outcome) {
    $binaries = @()
    foreach ($binary in $binaryPaths) {
        $current = (Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($current -ne $initialHashes[$binary]) { throw "A native test binary changed during the case: $binary" }
        $binaries += [ordered]@{ path = $binary; sha256 = $current }
    }
    $proof = [ordered]@{
        schemaVersion = 1; passed = $true; outcome = $Outcome; completedUtc = [DateTimeOffset]::UtcNow.ToString('O')
        fixture = $Fixture; locale = $Locale; flags = $flags; redirected = [bool]$Redirected
        codePage = $codePage; lcid = $lcid; charset = $charset; timezone = $timezone; timezoneBias = $timezoneBias
        suspended = [bool]$Suspended; child = [bool]$SpawnChild; mockApplication = [bool]$MockApp
        unsupportedEntry = [bool]$UnsupportedEntry; report = $reportPath; binaries = $binaries
        reloadUser32 = [bool]$ReloadUser32
    }
    [IO.File]::WriteAllText((Join-Path $ReportDirectory 'verification.json'), ($proof | ConvertTo-Json -Depth 8), [Text.UTF8Encoding]::new($false))
}
try {
    $connection = $pipe.WaitForConnectionAsync($timeout.Token)
    $process = Start-Process -FilePath $workerAbsolute -ArgumentList @('--pipe', $pipeName, '--parent-pid', "$PID") -WindowStyle Hidden -PassThru
    $connection.GetAwaiter().GetResult()
    [uint32]$clientPid = 0
    if (-not [LERegionWorkerNative]::GetNamedPipeClientProcessId($pipe.SafePipeHandle, [ref]$clientPid) -or $clientPid -ne $process.Id) {
        throw 'The test pipe client is not the launched worker.'
    }
    $bodyStream = [IO.MemoryStream]::new()
    $bodyWriter = [IO.BinaryWriter]::new($bodyStream, [Text.Encoding]::Unicode, $true)
    foreach ($value in @($codePage, $codePage, $lcid, $charset, $flags)) { $bodyWriter.Write([uint32]$value) }
    $arguments = if ($RegionOff) { '--expect-no-region' } else { '--expect-region' }
    $arguments += ' --marker "' + $reportPath + '"'
    if ($SpawnChild) { $arguments += ' --spawn-child' }
    if ($Redirected) { $arguments += ' --io-probe' }
    if ($MockApp) { $arguments += $(if ($RegionOff) { ' --mock-block' } else { ' --mock-allow' }) }
    if ($Fixture -eq 'dll') { $arguments += ' --load-payload' }
    if ($UnsupportedEntry) { $arguments += ' --unsupported-entry' }
    if ($ReloadUser32) { $arguments += ' --reload-user32' }
    $commandLine = '"' + $probeAbsolute + '" ' + $arguments
    foreach ($value in @($probeAbsolute, $commandLine, (Split-Path -Parent $probeAbsolute), $Locale, $timezone)) {
        $encoded = [Text.Encoding]::Unicode.GetBytes($value)
        $bodyWriter.Write([uint32]$encoded.Length); $bodyWriter.Write($encoded)
    }
    $bodyWriter.Flush()
    $body = $bodyStream.ToArray()
    $writer = [IO.BinaryWriter]::new($pipe, [Text.Encoding]::Unicode, $true)
    $writer.Write([uint32]0x3157454c); $writer.Write([uint16]1)
    $writer.Write([uint16]$(if ($Redirected) { 6 } else { 1 }))
    $writer.Write([uint32]($body.Length + $(if ($Redirected) { 28 } else { 0 })))
    if ($Redirected) {
        $stdinFile = [IO.FileStream]::new($reportPath + '.stdin', [IO.FileMode]::CreateNew, [IO.FileAccess]::ReadWrite, [IO.FileShare]::ReadWrite)
        $stdoutFile = [IO.FileStream]::new($reportPath + '.stdout', [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::ReadWrite)
        $stderrFile = [IO.FileStream]::new($reportPath + '.stderr', [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::ReadWrite)
        $redirectFiles = @($stdinFile, $stdoutFile, $stderrFile)
        $encoded = [Text.Encoding]::ASCII.GetBytes('region stdin marker')
        $stdinFile.Write($encoded, 0, $encoded.Length); $stdinFile.Flush(); $stdinFile.Position = 0
        foreach ($stream in $redirectFiles) { $writer.Write([uint64]$stream.SafeFileHandle.DangerousGetHandle().ToInt64()) }
        $writer.Write([uint32]0)
    }
    $writer.Write($body); $writer.Flush()
    $started = Read-Frame
    if ($started.Kind -ne 2 -or $started.Bytes.Length -ne 8 -or [BitConverter]::ToUInt32($started.Bytes, 0) -ne 0) {
        throw 'The region target did not report a successful Started result.'
    }
    $targetPid = [BitConverter]::ToUInt32($started.Bytes, 4)
    if ($targetPid -eq 0) { throw 'The region worker did not report the actual target PID.' }
    if ($Suspended) {
        $target = [Diagnostics.Process]::GetProcessById([int]$targetPid)
        $null = $target.Handle
        Start-Sleep -Milliseconds 250
        if ((Test-Path -LiteralPath $reportPath) -or (Test-Path -LiteralPath ($reportPath + '.tls'))) {
            throw 'Region execution ran application TLS or main before the suspended target was explicitly resumed.'
        }
        $primary = $target.Threads | Sort-Object StartTime | Select-Object -First 1
        if ($null -eq $primary) { throw 'The suspended target has no primary thread.' }
        $thread = [LERegionWorkerNative]::OpenThread(2, $false, [uint32]$primary.Id)
        if ($thread -eq [IntPtr]::Zero) { throw 'Could not open the suspended primary thread.' }
        try {
            $previous = [LERegionWorkerNative]::ResumeThread($thread)
            if ($previous -ne 1) { throw "Expected one explicit primary-thread suspension, got $previous." }
        } finally { [LERegionWorkerNative]::CloseHandle($thread) | Out-Null }
    }
    $completed = Read-Frame
    if ($UnsupportedEntry) {
        if ($completed.Kind -ne 4 -or $completed.Bytes.Length -lt 8 -or [BitConverter]::ToUInt32($completed.Bytes, 0) -ne 50) {
            $actualCode = if ($completed.Bytes.Length -ge 4) { [BitConverter]::ToUInt32($completed.Bytes, 0).ToString('x8') } else { '?' }
            throw "An unsupported MessageBox entry did not propagate ERROR_NOT_SUPPORTED from the target core to the launcher (kind=$($completed.Kind), code=$actualCode). Evidence: $ReportDirectory"
        }
        if ((Test-Path -LiteralPath $reportPath) -or (Test-Path -LiteralPath ($reportPath + '.result'))) {
            throw 'The target continued its application work after region-hook initialization failed.'
        }
        if (-not (Test-Path -LiteralPath ($reportPath + '.tls'))) { throw 'The unsupported-entry fixture did not reach its own application TLS before registering the fault callback.' }
        if (-not $process.WaitForExit(30000) -or $process.ExitCode -eq 0) { throw 'The failed worker did not return a nonzero process exit code.' }
        Write-Verification 'unsupported-prologue-explicitly-rejected'
        Write-Host "PASS unsupported region prologue rejected explicitly through worker IPC (fixture=$Fixture redirected=$Redirected). Evidence: $ReportDirectory"
        return
    }
    $expectedExit = [uint32]$(if ($MockApp -and $RegionOff) { 77 } else { 0 })
    if ($completed.Kind -ne 3 -or $completed.Bytes.Length -ne 4 -or [BitConverter]::ToUInt32($completed.Bytes, 0) -ne $expectedExit) {
        $exitCode = if ($completed.Bytes.Length -ge 4) { [BitConverter]::ToUInt32($completed.Bytes, 0) } else { '?' }
        throw "The region probe did not complete successfully (kind=$($completed.Kind), exit=$exitCode). Evidence: $ReportDirectory"
    }
    if (-not $process.WaitForExit(30000) -or $process.ExitCode -ne 0) { throw 'The worker did not exit successfully after the region target.' }
    $values = @{}
    foreach ($line in (Get-Content -LiteralPath $reportPath)) {
        $parts = $line.Split('=', 2)
        if ($parts.Length -eq 2) { $values[$parts[0]] = $parts[1] }
    }
    foreach ($expectation in @{ pid = "$targetPid"; exit = "$expectedExit"; tlsResult = '0'; ansi = "$codePage"; oem = "$codePage"; userLcid = "$lcid"; systemLcid = "$lcid"; timezoneBias = "$timezoneBias"; timezoneStatus = '0'; patternCases = $(if ($RegionOff) { '0' } elseif ($Fixture -eq 'static') { '9' } else { '8' }) }.GetEnumerator()) {
        if ($values[$expectation.Key] -ne $expectation.Value) { throw "Region report mismatch for $($expectation.Key): $($values[$expectation.Key]). Evidence: $ReportDirectory" }
    }
    if (-not (Test-Path -LiteralPath ($reportPath + '.tls'))) { throw 'The region probe never wrote its application TLS marker after execution.' }
    if ($SpawnChild -and $values['childExit'] -ne '0') { throw 'The child did not inherit the region option before its TLS callback.' }
    if ($Fixture -ne 'static' -and $values['dynamicInitiallyAbsent'] -ne '1') { throw 'The deferred-load fixture had already loaded user32 before its application TLS callback.' }
    if ($ReloadUser32 -and $values['reloadPreserved'] -ne '1') { throw 'The user32 free/reload cycle did not preserve the pinned hooked mapping.' }
    if ($Fixture -eq 'dll') {
        if ($values['payloadExit'] -ne "$expectedExit") { throw 'The game DLL did not complete its region scenario.' }
        $dllValues = @{}
        foreach ($line in (Get-Content -LiteralPath ($reportPath + '.dll'))) {
            $parts = $line.Split('=', 2)
            if ($parts.Length -eq 2) { $dllValues[$parts[0]] = $parts[1] }
        }
        foreach ($key in @('ansi', 'oem', 'userLcid', 'systemLcid', 'timezoneBias', 'timezoneStatus', 'tlsResult', 'exit')) {
            if ($dllValues[$key] -ne $values[$key]) { throw "The game DLL did not preserve $key from its parent." }
        }
        if ($dllValues['patternCases'] -ne $(if ($RegionOff) { '0' } else { '9' }) -or
            -not (Test-Path -LiteralPath ($reportPath + '.dll.tls'))) { throw 'The deferred game DLL TLS did not exercise the region patch.' }
    }
    if ($MockApp) {
        $expectedAllowed = if ($RegionOff) { '0' } else { '1' }
        $mockKeys = if ($Fixture -eq 'static') { @('mockTls', 'mockMain', 'businessDone') } else { @('mockMain', 'businessDone') }
        foreach ($key in $mockKeys) {
            if ($values[$key] -ne $expectedAllowed) { throw "Mock application did not follow its regional restriction at $key." }
        }
        if ($Fixture -ne 'static' -and $values['mockTls'] -ne '-1') { throw 'The deferred user32 fixture unexpectedly ran its region check before main.' }
        if ($Fixture -eq 'dll') {
            foreach ($key in @('mockTls', 'mockMain', 'businessDone')) {
                if ($dllValues[$key] -ne $expectedAllowed) { throw "The game DLL did not enforce its mock region at $key." }
            }
        }
        $resultExists = Test-Path -LiteralPath ($reportPath + '.result')
        if ($RegionOff -and $resultExists) { throw 'The blocked mock application unexpectedly completed its work.' }
        if (-not $RegionOff -and (-not $resultExists -or (Get-Content -LiteralPath ($reportPath + '.result') -Raw) -notmatch 'result=5050')) {
            throw 'The allowed mock application did not produce its actual work result.'
        }
    }
    if ($Redirected) {
        foreach ($key in @('stdinMatch', 'stdoutOk', 'stderrOk')) { if ($values[$key] -ne '1') { throw "Region standard I/O failed: $key" } }
        if ((Get-Content -LiteralPath ($reportPath + '.stdout') -Raw) -notmatch 'region stdout marker' -or
            (Get-Content -LiteralPath ($reportPath + '.stderr') -Raw) -notmatch 'region stderr marker') { throw 'The actual target output streams were not preserved.' }
    }
    Write-Verification 'native-worker-region-scenario'
    Write-Host "PASS region worker fixture=$Fixture locale=$Locale flags=$flags redirected=$Redirected suspended=$Suspended child=$SpawnChild off=$RegionOff mock=$MockApp PID=$targetPid. Evidence: $ReportDirectory"
} finally {
    $timeout.Dispose()
    if ($null -ne $writer) { $writer.Dispose() }
    $pipe.Dispose()
    if ($null -ne $bodyWriter) { $bodyWriter.Dispose() }
    if ($null -ne $bodyStream) { $bodyStream.Dispose() }
    if ($null -ne $target) {
        try { if (-not $target.HasExited -and $target.MainModule.FileName -eq $probeAbsolute) { $target.Kill() } } finally { $target.Dispose() }
    }
    if ($null -ne $process) {
        try { if (-not $process.HasExited) { $process.Kill($true) } } finally { $process.Dispose() }
    }
    foreach ($stream in $redirectFiles) { $stream.Dispose() }
}

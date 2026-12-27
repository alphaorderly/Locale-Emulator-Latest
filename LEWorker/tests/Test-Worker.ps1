param(
    [Parameter(Mandatory = $true)][string]$WorkerPath,
    [Parameter(Mandatory = $true)][string]$ProbePath,
    [uint32]$Flags = 7,
    [ValidateSet('ja-JP','ko-KR','zh-CN','zh-TW')][string]$LocaleName = 'ja-JP',
    [switch]$LegacyUiBehavior,
    [switch]$RequireRealizedCharset,
    [switch]$ExpectHashFailure,
    [switch]$ExpectCapabilityFailure,
    [switch]$DisconnectAfterStart,
    [switch]$ResumeSuspended,
    [switch]$SpawnChild,
    [switch]$Redirected,
    [switch]$InvalidRedirectedHandle
)
$ErrorActionPreference = 'Stop'
$workerAbsolute = (Resolve-Path -LiteralPath $WorkerPath).Path
$probeAbsolute = (Resolve-Path -LiteralPath $ProbePath).Path
$reportPath = Join-Path (Split-Path -Parent $probeAbsolute) ('native-probe-' + [Guid]::NewGuid().ToString('N') + '.txt')
$locale = switch ($LocaleName) {
    'ja-JP' { @{CodePage=932; Lcid=1041; Charset=128; TimeZone='Tokyo Standard Time'; Bias=-540; Unicode=0x3042; UnicodeHex='3042'; BytesHex='82a0'} }
    'ko-KR' { @{CodePage=949; Lcid=1042; Charset=129; TimeZone='Korea Standard Time'; Bias=-540; Unicode=0xac00; UnicodeHex='ac00'; BytesHex='b0a1'} }
    'zh-CN' { @{CodePage=936; Lcid=2052; Charset=134; TimeZone='China Standard Time'; Bias=-480; Unicode=0x4e2d; UnicodeHex='4e2d'; BytesHex='d6d0'} }
    'zh-TW' { @{CodePage=950; Lcid=1028; Charset=136; TimeZone='Taipei Standard Time'; Bias=-480; Unicode=0x4e2d; UnicodeHex='4e2d'; BytesHex='a4a4'} }
}
if ($null -eq ('LEWorkerProbeUi' -as [type])) {
    Add-Type -TypeDefinition @'
using System.Runtime.InteropServices;
public static class LEWorkerProbeUi {
    [DllImport("kernel32.dll")] public static extern ushort GetSystemDefaultUILanguage();
    [DllImport("kernel32.dll")] public static extern ushort GetUserDefaultUILanguage();
}
'@
}
if ($ResumeSuspended) { $Flags = $Flags -bor 8 }
if ($InvalidRedirectedHandle) { $Redirected = $true }
$pipeName = 'LEWorker-Test-' + [Guid]::NewGuid().ToString('N')
$options = [IO.Pipes.PipeOptions]::Asynchronous -bor [IO.Pipes.PipeOptions]::CurrentUserOnly
$pipe = [IO.Pipes.NamedPipeServerStream]::new($pipeName, [IO.Pipes.PipeDirection]::InOut, 1,
    [IO.Pipes.PipeTransmissionMode]::Byte, $options)
$timeout = [Threading.CancellationTokenSource]::new(15000)
$process = $null
$targetPid = 0
$redirectFiles = @()
try {
    $connection = $pipe.WaitForConnectionAsync($timeout.Token)
    $process = Start-Process -FilePath $workerAbsolute -ArgumentList @('--pipe', $pipeName, '--parent-pid', "$PID") -WindowStyle Hidden -PassThru
    $connection.GetAwaiter().GetResult()
    $payloadStream = [IO.MemoryStream]::new()
    $payload = [IO.BinaryWriter]::new($payloadStream, [Text.Encoding]::Unicode, $true)
    foreach ($value in @($locale.CodePage, $locale.CodePage, $locale.Lcid, $locale.Charset, $Flags)) { $payload.Write([uint32]$value) }
    $commandLine = '"' + $probeAbsolute + '" "' + $reportPath + '" ' +
        $(if ($Redirected) { '--io-probe ' } else { '' }) + $(if ($SpawnChild) { '--spawn-child ' } else { '' }) + '"path with spaces" "" "한국어"'
    foreach ($value in @($probeAbsolute, $commandLine, (Split-Path -Parent $probeAbsolute), $LocaleName, $locale.TimeZone)) {
        $bytes = [Text.Encoding]::Unicode.GetBytes($value)
        $payload.Write([uint32]$bytes.Length)
        $payload.Write($bytes)
    }
    $payload.Flush()
    $body = $payloadStream.ToArray()
    $writer = [IO.BinaryWriter]::new($pipe, [Text.Encoding]::Unicode, $true)
    $writer.Write([uint32]0x3157454c)
    $writer.Write([uint16]1)
    $writer.Write([uint16]$(if ($Redirected) { 6 } else { 1 }))
    $writer.Write([uint32]($body.Length + $(if ($Redirected) { 28 } else { 0 })))
    if ($Redirected) {
        $inputFile = [IO.FileStream]::new($reportPath + '.stdin', [IO.FileMode]::Create, [IO.FileAccess]::ReadWrite, [IO.FileShare]::ReadWrite)
        $outputFile = [IO.FileStream]::new($reportPath + '.stdout', [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::ReadWrite)
        $errorFile = [IO.FileStream]::new($reportPath + '.stderr', [IO.FileMode]::Create, [IO.FileAccess]::Write, [IO.FileShare]::ReadWrite)
        $redirectFiles = @($inputFile, $outputFile, $errorFile)
        $inputBytes = [Text.Encoding]::ASCII.GetBytes('native stdin marker')
        $inputFile.Write($inputBytes, 0, $inputBytes.Length)
        $inputFile.Flush(); $inputFile.Position = 0
        for ($streamIndex = 0; $streamIndex -lt 3; $streamIndex++) {
            $value = if ($InvalidRedirectedHandle -and $streamIndex -eq 1) { [uint64]0x6ffffff0 } else {
                [uint64]$redirectFiles[$streamIndex].SafeFileHandle.DangerousGetHandle().ToInt64()
            }
            $writer.Write($value)
        }
        $writer.Write([uint32]0) # All three probe streams are files, not console handles.
    }
    $writer.Write($body)
    $writer.Flush()
    function Read-Exact([int]$Length) {
        $bytes = [byte[]]::new($Length)
        $offset = 0
        $readTimeout = [Threading.CancellationTokenSource]::new(15000)
        try {
            while ($offset -lt $Length) {
                $count = $pipe.ReadAsync($bytes, $offset, $Length - $offset, $readTimeout.Token).GetAwaiter().GetResult()
                if ($count -eq 0) { throw 'The worker disconnected before completing a frame.' }
                $offset += $count
            }
            return ,$bytes
        } finally { $readTimeout.Dispose() }
    }
    function Read-Frame {
        $header = Read-Exact 12
        $magic = [BitConverter]::ToUInt32($header, 0)
        $version = [BitConverter]::ToUInt16($header, 4)
        $kind = [BitConverter]::ToUInt16($header, 6)
        $length = [BitConverter]::ToUInt32($header, 8)
        if ($magic -ne 0x3157454c -or $version -ne 1 -or $length -gt 1048576) { throw 'Invalid response frame.' }
        $response = Read-Exact ([int]$length)
        return [pscustomobject]@{Kind=$kind; Bytes=$response}
    }
    $started = Read-Frame
    if ($ExpectCapabilityFailure) {
        if ($started.Kind -ne 4 -or [BitConverter]::ToUInt32($started.Bytes, 0) -ne 50) {
            throw 'A region request to an unsupported core was not explicitly rejected.'
        }
        if ((Test-Path -LiteralPath $reportPath) -or (Test-Path -LiteralPath ($reportPath + '.tls'))) {
            throw 'The target executed after a core capability failure.'
        }
        'Unsupported core region capability rejected before target creation.'
        return
    }
    if ($InvalidRedirectedHandle) {
        if ($started.Kind -ne 4 -or [BitConverter]::ToUInt32($started.Bytes, 0) -ne 6) {
            throw 'An invalid redirected file handle was not rejected with ERROR_INVALID_HANDLE.'
        }
        if (Test-Path -LiteralPath $reportPath) { throw 'A target was launched after a redirected-handle failure.' }
        'Invalid redirected file handle explicitly rejected before target creation; no console fallback.'
        return
    }
    if ($ExpectHashFailure) {
        if ($started.Kind -ne 4 -or [BitConverter]::ToUInt32($started.Bytes, 0) -ne 23) {
            throw 'A core hash mismatch was not rejected.'
        }
        'Core hash mismatch rejected before native loading.'
        return
    }
    if ($started.Kind -eq 4) {
        $messageLength = [BitConverter]::ToUInt32($started.Bytes, 4)
        throw [Text.Encoding]::Unicode.GetString($started.Bytes, 8, [int]$messageLength)
    }
    if ($started.Kind -ne 2 -or $started.Bytes.Length -ne 8 -or [BitConverter]::ToUInt32($started.Bytes, 0) -ne 0) {
        throw 'Native launch did not report success.'
    }
    $targetPid = [BitConverter]::ToUInt32($started.Bytes, 4)
    if ($ResumeSuspended) {
        Start-Sleep -Milliseconds 200
        if ((Test-Path -LiteralPath $reportPath) -or (Test-Path -LiteralPath ($reportPath + '.tls'))) {
            throw 'The suspended target executed application TLS or its entry point without being resumed.'
        }
        if ($null -eq ('LEWorkerProbeThreads' -as [type])) {
            Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class LEWorkerProbeThreads {
    [DllImport("kernel32.dll", SetLastError=true)] public static extern IntPtr OpenThread(uint access, bool inherit, uint id);
    [DllImport("kernel32.dll", SetLastError=true)] public static extern uint ResumeThread(IntPtr thread);
    [DllImport("kernel32.dll")] public static extern bool CloseHandle(IntPtr handle);
}
'@
        }
        $suspendedTarget = Get-Process -Id $targetPid
        foreach ($targetThread in $suspendedTarget.Threads) {
            $threadHandle = [LEWorkerProbeThreads]::OpenThread(2, $false, [uint32]$targetThread.Id)
            if ($threadHandle -eq [IntPtr]::Zero) { throw 'Could not open the suspended probe thread.' }
            try {
                if ([LEWorkerProbeThreads]::ResumeThread($threadHandle) -eq [uint32]::MaxValue) {
                    throw 'Could not resume the suspended probe thread.'
                }
            } finally { [LEWorkerProbeThreads]::CloseHandle($threadHandle) | Out-Null }
        }
    }
    if ($DisconnectAfterStart) {
        $pipe.Dispose()
    } else {
        $completed = Read-Frame
        if ($completed.Kind -ne 3 -or $completed.Bytes.Length -ne 4 -or [BitConverter]::ToUInt32($completed.Bytes, 0) -ne 0) {
            throw 'The native probe did not exit successfully.'
        }
    }
    if (-not $process.WaitForExit(15000)) { throw 'The worker did not exit after its target.' }
    $values = @{}
    foreach ($line in (Get-Content -LiteralPath $reportPath)) {
        $parts = $line.Split('=', 2)
        if ($parts.Length -eq 2) { $values[$parts[0]] = $parts[1] }
    }
    $expectations = if ($Redirected) {
        @{ansi='932'; oem='932'; userLcid='1041'; systemLcid='1041'; bias='-540'; argc=$(if($SpawnChild){'7'}else{'6'}); stdin='native stdin marker'; stdoutSuccess='1'; stderrSuccess='1'}
    } elseif ($SpawnChild) {
        @{ansi='932'; oem='932'; userLcid='1041'; systemLcid='1041'; bias='-540'; argc='6'; arg1='0070006100740068002000770069007400680020007300700061006300650073'; arg2=''; arg3='d55cad6dc5b4'}
    } else {
        @{ansi='932'; oem='932'; userLcid='1041'; systemLcid='1041'; bias='-540'; argc='5'; arg0='0070006100740068002000770069007400680020007300700061006300650073'; arg1=''; arg2='d55cad6dc5b4'}
    }
    $expectations.ansi = "$($locale.CodePage)"; $expectations.oem = "$($locale.CodePage)"
    $expectations.userLcid = "$($locale.Lcid)"; $expectations.systemLcid = "$($locale.Lcid)"; $expectations.bias = "$($locale.Bias)"
    $fakeUserUi = ($Flags -band 1) -ne 0 -and (-not $LegacyUiBehavior -or ($Flags -band 6) -eq 6)
    $expectations.userUiLanguage = if ($fakeUserUi) { "$($locale.Lcid)" } else { "$([LEWorkerProbeUi]::GetUserDefaultUILanguage())" }
    $expectations.threadUiLanguage = $expectations.userUiLanguage
    $expectations.systemUiLanguage = if (($Flags -band 1) -ne 0) { "$($locale.Lcid)" } else { "$([LEWorkerProbeUi]::GetSystemDefaultUILanguage())" }
    # Fixed encoding vectors test the actual CP_ACP/CP_OEMCP tables, rather than
    # accepting a successful GetACP/GetOEMCP getter as proof of translation.
    $expectations.nlsVectorSupported = '1'
    $expectations.nlsVectorUnicode = "$($locale.Unicode)"
    $expectations.tlsAcpDecoded = "$($locale.Unicode)"
    $expectations.tlsOemDecoded = "$($locale.Unicode)"
    foreach ($prefix in @('acp','oemcp')) {
        $expectations[$prefix+'MbRequired'] = '1'
        $expectations[$prefix+'DecodedCount'] = '1'
        $expectations[$prefix+'Decoded'] = $locale.UnicodeHex
        $expectations[$prefix+'WcRequired'] = '2'
        $expectations[$prefix+'EncodedCount'] = '2'
        $expectations[$prefix+'Encoded'] = $locale.BytesHex
        $expectations[$prefix+'UsedDefault'] = '0'
    }
    $expectations.gdiLoaded = '1'
    foreach ($prefix in @('gdiDefault','gdiAnsi','gdiExplicit')) {
        $expectations[$prefix+'Read'] = '1'
        $expectations[$prefix+'Selected'] = '1'
        $expectations[$prefix+'Measured'] = '1'
        $expectations[$prefix+'Logical'] = if ($prefix -eq 'gdiExplicit') { '2' } else { "$($locale.Charset)" }
        # GetObject reports the logical charset passed through the core's font
        # creation hook, independent of which language fonts are installed.
        # Requiring a particular realized font is explicit because the mapper
        # can substitute when language-specific fonts are absent on a clean VM.
        if ($RequireRealizedCharset) { $expectations[$prefix+'Realized'] = $expectations[$prefix+'Logical'] }
        if ($values[$prefix+'Realized'] -ne $values[$prefix+'Metric']) { throw "GetTextCharset and TEXTMETRIC disagree for $prefix." }
    }
    foreach ($expectation in $expectations.GetEnumerator()) {
        if ($values[$expectation.Key] -ne $expectation.Value) { throw "Probe mismatch for $($expectation.Key): $($values[$expectation.Key])" }
    }
    if ($values['tlsExecuted'] -ne '1' -or $values['tlsAnsi'] -ne "$($locale.CodePage)" -or $values['tlsMarkerWritten'] -ne '1' -or
        -not (Test-Path -LiteralPath ($reportPath + '.tls'))) { throw 'Application TLS did not retain the locale or produce its marker.' }
    if ($SpawnChild) {
        $childValues = @{}
        foreach ($line in (Get-Content -LiteralPath ($reportPath + '.child'))) {
            $parts = $line.Split('=', 2)
            if ($parts.Length -eq 2) { $childValues[$parts[0]] = $parts[1] }
        }
        foreach ($key in @('ansi', 'oem', 'userLcid', 'systemLcid', 'bias', 'tlsAnsi', 'tlsExecuted', 'tlsMarkerWritten',
            'tlsAcpDecoded','tlsOemDecoded','acpDecoded','acpEncoded','oemcpDecoded','oemcpEncoded',
            'gdiDefaultLogical','gdiAnsiLogical','gdiExplicitLogical')) {
            if ($childValues[$key] -ne $values[$key]) { throw "The child did not inherit $key from the emulated parent." }
        }
        if ($Redirected -and ($childValues['stdoutSuccess'] -ne '1' -or $childValues['stderrSuccess'] -ne '1' -or
            $childValues['stdoutConsole'] -ne '0' -or $childValues['stdinSuccess'] -ne '1' -or $childValues['stdinBytes'] -ne '0')) {
            throw 'The child did not retain redirected output handles.'
        }
        if ($Redirected -and ((Get-Content -LiteralPath ($reportPath + '.stdout') -Raw) -notmatch 'native child stdout marker' -or
            (Get-Content -LiteralPath ($reportPath + '.stderr') -Raw) -notmatch 'native child stderr marker')) {
            throw 'The child did not write to the original redirected output and error files.'
        }
    }
    function Utf16Hex([string]$Text) { ($Text.ToCharArray() | ForEach-Object { '{0:x4}' -f [int]$_ }) -join '' }
    if (($Flags -band 2) -ne 0 -and $values['registryACP'] -ne (Utf16Hex "$($locale.CodePage)")) { throw 'Basic registry redirection failed.' }
    if (($Flags -band 6) -eq 6 -and $values['registryLocaleName'] -ne (Utf16Hex $LocaleName)) { throw 'Advanced registry redirection failed.' }
    if ($Redirected) {
        if ((Get-Content -LiteralPath ($reportPath + '.stdout') -Raw) -notmatch 'native stdout marker' -or
            (Get-Content -LiteralPath ($reportPath + '.stderr') -Raw) -notmatch 'native stderr marker') { throw 'Redirected native output was not preserved.' }
    }
    "Native launch, locale=$LocaleName/timezone/UI, TLS, UTF-16 arguments, registry flags=$Flags and target completion verified (PID $targetPid). Evidence: $reportPath"
} finally {
    $timeout.Dispose()
    $pipe.Dispose()
    # Cleanup only the harmless target launched by this probe, never a user's application.
    if ($targetPid -ne 0) {
        $unfinishedProbe = Get-Process -Id $targetPid -ErrorAction SilentlyContinue
        if ($null -ne $unfinishedProbe -and $unfinishedProbe.Path -eq $probeAbsolute) {
            Stop-Process -Id $targetPid -Force
        }
    }
    if ($null -ne $process) { $process.Dispose() }
    foreach ($redirectFile in $redirectFiles) { $redirectFile.Dispose() }
}

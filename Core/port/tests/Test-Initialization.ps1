#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$CoreDirectory,
    [string]$MSBuildPath,
    [string]$NativePlatformToolset='v143',
    [string]$NativeWindowsSdkVersion='10.0.26100.0',
    [string]$OutputDirectory,
    [ValidateRange(1,7)][int[]]$Stages=@(1,2,3,4,5,6,7)
)
$ErrorActionPreference='Stop'
$repo=Split-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) -Parent
$CoreDirectory=(Resolve-Path -LiteralPath $CoreDirectory).Path
if(-not $OutputDirectory){$OutputDirectory=Join-Path $repo ('Core/build/initialization-'+[Guid]::NewGuid().ToString('N'))}
$OutputDirectory=[IO.Path]::GetFullPath($OutputDirectory)
New-Item -ItemType Directory -Path $OutputDirectory -Force|Out-Null
if(-not $MSBuildPath){
    $vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $installation=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $MSBuildPath=Join-Path $installation 'MSBuild/Current/Bin/MSBuild.exe'
}
function Build-Project([string]$Project,[string]$Out,[string[]]$Extra=@()){
    New-Item -ItemType Directory -Path $Out -Force|Out-Null
    $start=[Diagnostics.ProcessStartInfo]::new($MSBuildPath)
    $start.WorkingDirectory=$repo;$start.UseShellExecute=$false;$start.CreateNoWindow=$true
    $start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true;$start.Environment.Clear()
    foreach($kv in [Environment]::GetEnvironmentVariables('Process').GetEnumerator()){$start.Environment[$kv.Key.ToString().ToUpperInvariant()]=$kv.Value.ToString()}
    foreach($arg in (@($Project,'/nologo','/v:minimal','/p:Configuration=Release','/p:Platform=Win32',"/p:PlatformToolset=$NativePlatformToolset","/p:WindowsTargetPlatformVersion=$NativeWindowsSdkVersion",('/p:OutDir='+$Out+'\'),('/p:IntDir='+$Out+'\obj\'))+$Extra)){$start.ArgumentList.Add($arg)}
    $process=[Diagnostics.Process]::Start($start)
    try{
        $outTask=$process.StandardOutput.ReadToEndAsync();$errTask=$process.StandardError.ReadToEndAsync();$process.WaitForExit()
        $log=$outTask.Result+$errTask.Result
        [IO.File]::WriteAllText((Join-Path $Out 'build.log'),$log,[Text.UTF8Encoding]::new($false))
        if($process.ExitCode -ne 0){throw "Initialization fixture build failed: $Project. See $Out/build.log"}
    }finally{$process.Dispose()}
}
$probeDirectory=Join-Path $OutputDirectory 'probe'
Build-Project 'Core/port/tests/InitializationProbe.vcxproj' $probeDirectory
$probe=Join-Path $probeDirectory 'LECore.InitializationProbe.exe'
$rows=@()
function Exercise([string]$Worker,[int]$Stage,[uint32]$Expected,[bool]$Redirected,[bool]$Child){
    $pipeName='LEInit-'+[Guid]::NewGuid().ToString('N')
    $pipe=[IO.Pipes.NamedPipeServerStream]::new($pipeName,[IO.Pipes.PipeDirection]::InOut,1,[IO.Pipes.PipeTransmissionMode]::Byte,[IO.Pipes.PipeOptions]::Asynchronous -bor [IO.Pipes.PipeOptions]::CurrentUserOnly)
    $timeout=[Threading.CancellationTokenSource]::new(30000)
    $report=Join-Path $probeDirectory ('stage-'+$Stage+'-'+[Guid]::NewGuid().ToString('N'))
    $workerProcess=$null;$targetPid=0;$streams=@()
    function Read-Exact([int]$Length){
        $bytes=[byte[]]::new($Length);$offset=0
        while($offset -lt $Length){$count=$pipe.ReadAsync($bytes,$offset,$Length-$offset,$timeout.Token).GetAwaiter().GetResult();if($count -eq 0){throw 'Worker disconnected without the expected result.'};$offset+=$count}
        return ,$bytes
    }
    function Read-Frame{
        $header=Read-Exact 12
        if([BitConverter]::ToUInt32($header,0) -ne 0x3157454c -or [BitConverter]::ToUInt16($header,4) -ne 1){throw 'Invalid response header.'}
        $length=[BitConverter]::ToUInt32($header,8);if($length -gt 1048576){throw 'Oversized response.'}
        return @{Kind=[BitConverter]::ToUInt16($header,6);Bytes=(Read-Exact $length)}
    }
    try{
        $connection=$pipe.WaitForConnectionAsync($timeout.Token)
        $workerProcess=Start-Process -FilePath $Worker -ArgumentList @('--pipe',$pipeName,'--parent-pid',"$PID") -WindowStyle Hidden -PassThru
        $connection.GetAwaiter().GetResult()
        $bodyStream=[IO.MemoryStream]::new();$body=[IO.BinaryWriter]::new($bodyStream,[Text.Encoding]::Unicode,$true)
        foreach($value in @(932,932,1041,128,7)){$body.Write([uint32]$value)}
        $command='"'+$probe+'" "'+$report+'"'+$(if($Child){' --spawn-child'}else{''})
        foreach($value in @($probe,$command,$probeDirectory,'ja-JP','Tokyo Standard Time')){$bytes=[Text.Encoding]::Unicode.GetBytes($value);$body.Write([uint32]$bytes.Length);$body.Write($bytes)}
        $body.Flush();$payload=$bodyStream.ToArray();$body.Dispose();$bodyStream.Dispose()
        $writer=[IO.BinaryWriter]::new($pipe,[Text.Encoding]::Unicode,$true)
        $writer.Write([uint32]0x3157454c);$writer.Write([uint16]1);$writer.Write([uint16]$(if($Redirected){6}else{1}));$writer.Write([uint32]($payload.Length+$(if($Redirected){28}else{0})))
        if($Redirected){
            foreach($suffix in @('stdin','stdout','stderr')){$streams+=[IO.FileStream]::new($report+'.'+$suffix,[IO.FileMode]::Create,[IO.FileAccess]::ReadWrite,[IO.FileShare]::ReadWrite)}
            foreach($stream in $streams){$writer.Write([uint64]$stream.SafeFileHandle.DangerousGetHandle().ToInt64())};$writer.Write([uint32]0)
        }
        $writer.Write($payload);$writer.Flush()
        $first=Read-Frame;$result=$first
        if($first.Kind -eq 2){
            if($first.Bytes.Length -ne 8){throw 'Invalid Started payload.'}
            $status=[BitConverter]::ToUInt32($first.Bytes,0);$targetPid=[BitConverter]::ToUInt32($first.Bytes,4)
            if($status -ne 0){throw "Unexpected pre-start NTSTATUS $status."}
            $result=Read-Frame
        }
        if($Child){
            if($first.Kind -ne 2 -or $result.Kind -ne 3 -or [BitConverter]::ToUInt32($result.Bytes,0) -ne 77){throw "The parent did not receive ERROR_ACCESS_DENIED from rejected child creation: first=$($first.Kind), final=$($result.Kind), value=$([BitConverter]::ToUInt32($result.Bytes,0)); report=$report"}
            if(-not(Test-Path ($report+'.tls')) -or -not(Test-Path ($report+'.main'))){throw 'The child-only fault prevented the parent sentinel from running.'}
            if((Test-Path ($report+'.child.tls')) -or (Test-Path ($report+'.child.main'))){throw 'A child executed after injection failure.'}
            if((Test-Path ($report+'.native-child.tls')) -or (Test-Path ($report+'.native-child.main'))){throw 'A native low-access child executed after injection failure.'}
            if(-not(Test-Path ($report+'.native-status-3221225506')) -or -not(Test-Path ($report+'.error-5')) -or -not(Test-Path ($report+'.native-x64-allowed'))){throw 'Native/Win32 child failure or explicit x64 skip was not verified.'}
            $nativePidFile=@(Get-ChildItem -LiteralPath $probeDirectory -Filter ([IO.Path]::GetFileName($report)+'.native-child-pid-*'))
            if($nativePidFile.Count -ne 1){throw 'Missing native child identity.'}
            $nativePid=[uint32]($nativePidFile[0].Name -replace '^.*\.native-child-pid-','')
            if($nativePid -eq 0 -or (Get-Process -Id $nativePid -ErrorAction SilentlyContinue)){throw 'Rejected low-access child was left alive.'}
        }else{
            if($result.Kind -ne 4 -or $result.Bytes.Length -lt 8 -or [BitConverter]::ToUInt32($result.Bytes,0) -ne $Expected){throw "Expected core initialization Failed $Expected, got kind $($result.Kind)."}
            $textLength=[BitConverter]::ToUInt32($result.Bytes,4)
            if($textLength -ne $result.Bytes.Length-8 -or [Text.Encoding]::Unicode.GetString($result.Bytes,8,$textLength) -notmatch 'core'){throw 'Missing general core error diagnostic.'}
            if((Test-Path ($report+'.tls')) -or (Test-Path ($report+'.main'))){throw 'Application TLS/main executed after initialization failure.'}
        }
        if(-not $workerProcess.WaitForExit(15000)){throw 'Worker did not finish after the injected failure.'}
        if(-not $Child -and $workerProcess.ExitCode -eq 0){throw 'Failed initialization worker returned success.'}
        if($targetPid -ne 0 -and (Get-Process -Id $targetPid -ErrorAction SilentlyContinue)){throw 'The failed target was left running.'}
        return [ordered]@{stage=$Stage;redirected=$Redirected;child=$Child;expectedError=$Expected;firstKind=$first.Kind;finalKind=$result.Kind;workerExitCode=$workerProcess.ExitCode;targetPid=$targetPid;report=$report;applicationTlsAbsent=(-not(Test-Path ($report+'.tls')));applicationMainAbsent=(-not(Test-Path ($report+'.main')));childTlsAbsent=(-not(Test-Path ($report+'.child.tls')));passed=$true}
    }finally{
        $pipe.Dispose();$timeout.Dispose();foreach($stream in $streams){$stream.Dispose()}
        if($null -ne $workerProcess){if(-not $workerProcess.HasExited){$workerProcess.Kill()};$workerProcess.Dispose()}
        if($targetPid -ne 0){$unfinished=Get-Process -Id $targetPid -ErrorAction SilentlyContinue;if($null -ne $unfinished -and $unfinished.Path -eq $probe){Stop-Process -Id $targetPid -Force}}
    }
}
$faults=@(@{Stage=1;Error=8;Name='heap-initialization'},@{Stage=2;Error=2;Name='nls-file'},@{Stage=3;Error=127;Name='kernel32-ui-hook'},@{Stage=4;Error=50;Name='gdi-hook'},@{Stage=5;Error=5;Name='user32-hook'},@{Stage=6;Error=50;Name='ntdll-hook'},@{Stage=7;Error=5;Name='child-injection'})
$binaries=@()
foreach($fault in ($faults | Where-Object {$_.Stage -in $Stages})){
    $dir=Join-Path $OutputDirectory ('fault-'+$fault.Stage)
    Build-Project 'Core/port/LocaleEmulator.vcxproj' $dir @('/p:CoreTestFaultCode='+$fault.Stage)
    Copy-Item -LiteralPath (Join-Path $CoreDirectory 'LoaderDll.dll') -Destination $dir
    $loader=(Get-FileHash (Join-Path $dir 'LoaderDll.dll')).Hash.ToLowerInvariant();$emulator=(Get-FileHash (Join-Path $dir 'LocaleEmulator.dll')).Hash.ToLowerInvariant()
    $pin="#pragma once`nnamespace le::core { inline constexpr char CandidateVersion[] = `"source-initialization-fault-test`"; inline constexpr char LoaderSha256[] = `"$loader`"; inline constexpr char EmulatorSha256[] = `"$emulator`"; }`n"
    [IO.File]::WriteAllText((Join-Path $dir 'core_pin.h'),$pin,[Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $dir 'core.sha256'),("$loader  LoaderDll.dll`n$emulator  LocaleEmulator.dll`n"),[Text.UTF8Encoding]::new($false))
    $workerDir=Join-Path $dir 'worker-build'
    Build-Project 'LEWorker/LEWorker.vcxproj' $workerDir @('/p:CorePinHeader='+(Join-Path $dir 'core_pin.h'))
    Copy-Item -LiteralPath (Join-Path $workerDir 'LEWorker.exe') -Destination $dir
    $worker=Join-Path $dir 'LEWorker.exe'
    if($fault.Stage -eq 7){$rows+=Exercise $worker 7 5 $false $true}else{foreach($redirected in @($false,$true)){$rows+=Exercise $worker $fault.Stage $fault.Error $redirected $false}}
    $binaries += [ordered]@{stage=$fault.Stage;name=$fault.Name;faultInjectionEnabled=$true;loaderSha256=$loader;emulatorSha256=$emulator;workerSha256=(Get-FileHash $worker).Hash.ToLowerInvariant()}
    Write-Host "PASS isolated core failure stage=$($fault.Stage) $($fault.Name)"
}
$evidence=[ordered]@{createdAtUtc=[DateTimeOffset]::UtcNow.ToString('O');scope='Separate test-only core DLLs; no production runtime fault switch';productionFaultInjectionEnabled=$false;productionCore=@(Get-FileHash (Join-Path $CoreDirectory 'LoaderDll.dll'),(Join-Path $CoreDirectory 'LocaleEmulator.dll')|ForEach-Object{@{name=[IO.Path]::GetFileName($_.Path);sha256=$_.Hash.ToLowerInvariant()}});probeSha256=(Get-FileHash $probe).Hash.ToLowerInvariant();passed=$rows.Count;faultBinaries=$binaries;cases=$rows}
[IO.File]::WriteAllText((Join-Path $OutputDirectory 'initialization-evidence.json'),($evidence|ConvertTo-Json -Depth 8),[Text.UTF8Encoding]::new($false))
Write-Host "PASS core initialization failure propagation $($rows.Count)/$($rows.Count). Evidence: $OutputDirectory/initialization-evidence.json"

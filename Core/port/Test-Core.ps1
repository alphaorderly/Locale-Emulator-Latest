#requires -Version 7.0
[CmdletBinding()]
param([string] $NativePlatformToolset='v143', [string] $MSBuildPath, [string] $NativeWindowsSdkVersion='10.0.26100.0', [switch] $Quick)
$ErrorActionPreference='Stop'
$repoRoot=Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$buildRoot=Join-Path $repoRoot 'Core/build'
$directory=Join-Path $buildRoot 'testworker'
$probeDirectory=Join-Path $buildRoot 'probe'
New-Item -ItemType Directory -Path $directory,$probeDirectory -Force | Out-Null
$loader=(Get-FileHash -LiteralPath (Join-Path $buildRoot 'Release/LoaderDll.dll')).Hash.ToLowerInvariant()
$emulator=(Get-FileHash -LiteralPath (Join-Path $buildRoot 'Release/LocaleEmulator.dll')).Hash.ToLowerInvariant()
$pin="#pragma once`nnamespace le::core { inline constexpr char CandidateVersion[] = `"source-port-test`"; inline constexpr char LoaderSha256[] = `"$loader`"; inline constexpr char EmulatorSha256[] = `"$emulator`"; }`n"
[IO.File]::WriteAllText((Join-Path $directory 'core_pin.h'),$pin,[Text.UTF8Encoding]::new($false))
$vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
$installation=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$msbuild=if($MSBuildPath){$MSBuildPath}else{Join-Path $installation 'MSBuild/Current/Bin/MSBuild.exe'}
foreach($item in @(@{project='LEWorker/LEWorker.vcxproj';out=$directory;pin=$true},@{project='LEWorker/tests/NativeProbe.vcxproj';out=$probeDirectory;pin=$false})) {
    $start=[Diagnostics.ProcessStartInfo]::new($msbuild)
    $start.WorkingDirectory=$repoRoot
    $start.UseShellExecute=$false
    $start.CreateNoWindow=$true
    $start.Environment.Clear()
    foreach($kv in [Environment]::GetEnvironmentVariables('Process').GetEnumerator()){$start.Environment[$kv.Key.ToString().ToUpperInvariant()]=$kv.Value.ToString()}
    foreach($arg in @($item.project,'/nologo','/v:minimal','/p:Platform=Win32','/p:Configuration=Release',"/p:PlatformToolset=$NativePlatformToolset","/p:WindowsTargetPlatformVersion=$NativeWindowsSdkVersion",('/p:OutDir='+$item.out+'\'))){$start.ArgumentList.Add($arg)}
    if($item.pin){$start.ArgumentList.Add('/p:CorePinHeader='+(Join-Path $directory 'core_pin.h'))}
    $process=[Diagnostics.Process]::Start($start)
    try {$process.WaitForExit();if($process.ExitCode -ne 0){throw "Test build failed: $($item.project)"}} finally {$process.Dispose()}
}
foreach($name in @('LoaderDll.dll','LocaleEmulator.dll','core.sha256')){Copy-Item -LiteralPath (Join-Path $buildRoot "Release/$name") -Destination $directory}
$script=Join-Path $repoRoot 'LEWorker/tests/Test-Worker.ps1'
$arguments=@{WorkerPath=(Join-Path $directory 'LEWorker.exe');ProbePath=(Join-Path $probeDirectory 'LEWorker.NativeProbe.exe')}
$scenarios=if($Quick){@(@{Flags=7},@{Flags=7;ResumeSuspended=$true},@{Flags=7;SpawnChild=$true})}else{
    @(@{Flags=0},@{Flags=1},@{Flags=2},@{Flags=3},@{Flags=6},@{Flags=7},@{Flags=7;ResumeSuspended=$true},@{Flags=7;SpawnChild=$true},@{Flags=7;Redirected=$true},@{Flags=7;Redirected=$true;ResumeSuspended=$true},@{Flags=7;Redirected=$true;SpawnChild=$true},@{Flags=7;DisconnectAfterStart=$true},@{Flags=7;Redirected=$true;DisconnectAfterStart=$true})
}
foreach($scenario in $scenarios){& $script @arguments @scenario}
$evidence=[ordered]@{createdAtUtc=[DateTimeOffset]::UtcNow.ToString('O');loaderSha256=$loader;emulatorSha256=$emulator;scenarios=@($scenarios);passed=$scenarios.Count;os=[Environment]::OSVersion.VersionString;scope='Local x64 host; synthetic native x86 probe. Not a clean Windows VM or real-game compatibility claim.'}
[IO.File]::WriteAllText((Join-Path $buildRoot 'runtime-evidence.json'),($evidence|ConvertTo-Json -Depth 6),[Text.UTF8Encoding]::new($false))
if(-not $Quick){& (Join-Path $PSScriptRoot 'tests/Test-Abi.ps1') -CoreDirectory (Join-Path $buildRoot 'Release') -ProbePath $arguments.ProbePath -MSBuildPath $msbuild -NativePlatformToolset $NativePlatformToolset -NativeWindowsSdkVersion $NativeWindowsSdkVersion}

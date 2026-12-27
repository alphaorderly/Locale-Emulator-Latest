#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $CoreDirectory,
    [Parameter(Mandatory)] [string] $ProbePath,
    [string] $MSBuildPath,
    [string] $NativePlatformToolset='v143',
    [string] $NativeWindowsSdkVersion='10.0.26100.0',
    [string] $OutputDirectory
)
$ErrorActionPreference='Stop'
$repoRoot=Split-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) -Parent
if(-not $OutputDirectory){$OutputDirectory=Join-Path $repoRoot 'Core/build/abi'}
$OutputDirectory=[IO.Path]::GetFullPath($OutputDirectory)
$CoreDirectory=(Resolve-Path -LiteralPath $CoreDirectory).Path
$ProbePath=(Resolve-Path -LiteralPath $ProbePath).Path
if(-not $MSBuildPath){
    $vswhere=Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $installation=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $MSBuildPath=Join-Path $installation 'MSBuild/Current/Bin/MSBuild.exe'
}
New-Item -ItemType Directory -Path $OutputDirectory -Force | Out-Null
$start=[Diagnostics.ProcessStartInfo]::new($MSBuildPath)
$start.WorkingDirectory=$repoRoot; $start.UseShellExecute=$false; $start.CreateNoWindow=$true
$start.Environment.Clear()
foreach($kv in [Environment]::GetEnvironmentVariables('Process').GetEnumerator()){$start.Environment[$kv.Key.ToString().ToUpperInvariant()]=$kv.Value.ToString()}
foreach($arg in @('Core/port/tests/AbiGuard.vcxproj','/nologo','/v:minimal','/p:Platform=Win32','/p:Configuration=Release',"/p:PlatformToolset=$NativePlatformToolset","/p:WindowsTargetPlatformVersion=$NativeWindowsSdkVersion",('/p:OutDir='+$OutputDirectory+'\'))){$start.ArgumentList.Add($arg)}
$process=[Diagnostics.Process]::Start($start)
try{$process.WaitForExit();if($process.ExitCode -ne 0){throw 'ABI guard probe compilation failed.'}}finally{$process.Dispose()}
$files=@(foreach($name in @('LoaderDll.dll','LocaleEmulator.dll')){
    $source=Join-Path $CoreDirectory $name
    Copy-Item -LiteralPath $source -Destination $OutputDirectory
    [ordered]@{name=$name;sha256=(Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash.ToLowerInvariant()}
})
$outputs=@()
foreach($mode in 0..3){
    $report=Join-Path $OutputDirectory ("report-$mode-"+[Guid]::NewGuid().ToString('N')+'.txt')
    $output=& (Join-Path $OutputDirectory 'LECore.AbiGuard.exe') (Join-Path $OutputDirectory 'LoaderDll.dll') $ProbePath $report $mode
    $exit=$LASTEXITCODE
    Write-Host ($output -join [Environment]::NewLine)
    if($exit -ne 0){throw "ABI guard mode $mode failed with exit $exit."}
    if($mode -lt 2 -and -not (Test-Path -LiteralPath $report)){throw 'ABI guard target produced no execution report.'}
    if($mode -ge 2 -and (Test-Path -LiteralPath $report)){throw 'An invalid LEB executed its target.'}
    $outputs += [ordered]@{mode=$mode;exitCode=$exit;reportPath=$report;output=($output -join [Environment]::NewLine)}
}
$evidence=[ordered]@{createdAtUtc=[DateTimeOffset]::UtcNow.ToString('O');files=$files;passed=4;scenarios=$outputs;scope='Exact-sized LEB immediately before PAGE_NOACCESS; zero/one redirect record; bad data offset and oversized count rejected before process creation.'}
[IO.File]::WriteAllText((Join-Path $OutputDirectory 'abi-evidence.json'),($evidence|ConvertTo-Json -Depth 6),[Text.UTF8Encoding]::new($false))

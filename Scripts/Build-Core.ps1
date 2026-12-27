#requires -Version 7.0
[CmdletBinding()]
param(
    [ValidateSet('Release')] [string] $Configuration = 'Release',
    [string] $MSBuildPath,
    [string] $NativePlatformToolset = 'v143',
    [ValidatePattern('^10\.0\.\d+\.0$')] [string] $NativeWindowsSdkVersion = '10.0.26100.0'
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repoRoot = Split-Path $PSScriptRoot -Parent
if (-not $MSBuildPath) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $installation = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $MSBuildPath = Join-Path $installation 'MSBuild/Current/Bin/MSBuild.exe'
}
if (-not (Test-Path -LiteralPath $MSBuildPath)) { throw 'A standard Microsoft C++ MSBuild installation is required.' }
$buildRoot = Join-Path $repoRoot 'Core/build'
New-Item -ItemType Directory -Path $buildRoot -Force | Out-Null
function Invoke-Native([string] $Program, [string[]] $Arguments, [string] $LogName) {
    # Normalize duplicate Path/PATH entries inherited from mixed Windows hosts.
    $start = [Diagnostics.ProcessStartInfo]::new($Program)
    $start.WorkingDirectory = $repoRoot
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.Environment.Clear()
    foreach ($item in [Environment]::GetEnvironmentVariables('Process').GetEnumerator()) {
        $start.Environment[$item.Key.ToString().ToUpperInvariant()] = $item.Value.ToString()
    }
    $start.Environment['VSLANG']='1033'
    foreach ($arg in $Arguments) { $start.ArgumentList.Add($arg) }
    $process = [Diagnostics.Process]::Start($start)
    try {
        $output = $process.StandardOutput.ReadToEndAsync()
        $errors = $process.StandardError.ReadToEndAsync()
        $process.WaitForExit()
        $text = $output.Result + $errors.Result
        [IO.File]::WriteAllText((Join-Path $buildRoot "$LogName.log"), $text, [Text.UTF8Encoding]::new($false))
        if ($process.ExitCode -ne 0) { Write-Host $text; throw "Source build failed (exit $($process.ExitCode)). See Core/build/$LogName.log." }
        Write-Host "${LogName}: succeeded (Core/build/$LogName.log)"
    } finally { $process.Dispose() }
}
$installationRoot=Split-Path (Split-Path (Split-Path (Split-Path $MSBuildPath -Parent) -Parent) -Parent) -Parent
$toolsDirectory=Get-ChildItem -LiteralPath (Join-Path $installationRoot 'VC/Tools/MSVC') -Directory | Sort-Object Name -Descending | Select-Object -First 1 -ExpandProperty FullName
$libPath=Join-Path $toolsDirectory 'bin/Hostx64/x86/lib.exe'
$dumpbinPath=Join-Path $toolsDirectory 'bin/Hostx64/x86/dumpbin.exe'
if(-not (Test-Path -LiteralPath $libPath)){throw 'The installed Microsoft x86 library tool was not found.'}
$importsDirectory=Join-Path $buildRoot 'imports'
New-Item -ItemType Directory -Path $importsDirectory -Force | Out-Null
foreach($name in @('kernel32-private','ntdll-private')){
    Invoke-Native $libPath @('/nologo','/Brepro',("/def:Core/port/$name.def"),'/machine:x86',("/out:Core/build/imports/$name.lib")) "$name-imports"
}
foreach ($project in @('LoaderDll', 'LocaleEmulator')) {
    Invoke-Native $MSBuildPath @("Core/port/$project.vcxproj", '/nologo', '/v:minimal', "/p:Configuration=$Configuration", '/p:Platform=Win32', '/p:CoreTestFaultCode=0', "/p:PlatformToolset=$NativePlatformToolset", "/p:WindowsTargetPlatformVersion=$NativeWindowsSdkVersion") "$project-build"
    Invoke-Native $dumpbinPath @('/imports',"Core/build/$Configuration/$project.dll") "$project-imports"
}
$emulatorImports=Get-Content -LiteralPath (Join-Path $buildRoot 'LocaleEmulator-imports.log') -Raw
function Assert-NativeImportPolicy([string] $DumpbinOutput) {
    # VSLANG=1033 fixes these headers. Only the ordinary import section runs
    # before the native bootstrap; user32/gdi32/dbghelp below it are delay loads.
    $section=[regex]::Match($DumpbinOutput,'(?ms)^  Section contains the following imports:\r?\n(?<normal>.*?)(?=^  (?:Section contains the following delay load imports:|Summary)\s*$|\z)')
    if(-not $section.Success){throw 'Could not locate the injected core normal import table.'}
    $modules=@([regex]::Matches($section.Groups['normal'].Value,'(?m)^ {4}(?<module>\S[^\r\n]*?)\r?$') | ForEach-Object {$_.Groups['module'].Value.Trim().ToLowerInvariant()})
    if($modules.Count -ne 1 -or $modules[0] -ne 'ntdll.dll'){
        throw "The injected core normal imports must contain only ntdll.dll; found: $($modules -join ', ')."
    }
    return ,$modules
}
$normalImports=Assert-NativeImportPolicy $emulatorImports
$out = Join-Path $buildRoot $Configuration
$files = foreach ($name in @('LoaderDll.dll', 'LocaleEmulator.dll')) {
    $path = Join-Path $out $name
    [ordered]@{ name=$name; sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant(); size=(Get-Item -LiteralPath $path).Length }
}
[IO.File]::WriteAllLines((Join-Path $out 'core.sha256'), @($files | ForEach-Object { "$($_.sha256)  $($_.name)" }), [Text.UTF8Encoding]::new($false))
$inputs=@(Get-ChildItem -LiteralPath (Join-Path $repoRoot 'Core/port') -Recurse -File | Sort-Object FullName | ForEach-Object {
    [ordered]@{path=[IO.Path]::GetRelativePath($repoRoot,$_.FullName).Replace('\','/');sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()}
})
foreach($relative in @('Scripts/Build-Core.ps1','LERegion/RegionPatch.cpp','LERegion/RegionPatch.h')){
    $inputs += [ordered]@{path=$relative;sha256=(Get-FileHash -LiteralPath (Join-Path $repoRoot $relative) -Algorithm SHA256).Hash.ToLowerInvariant()}
}
$inventory=($inputs | ForEach-Object {"$($_.sha256)  $($_.path)"}) -join "`n"
$treeHash=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($inventory))).ToLowerInvariant()
$evidence = [ordered]@{
    schemaVersion=1; createdAtUtc=[DateTimeOffset]::UtcNow.ToString('O'); sourceCommit='ae7160dc5deb97947396abcd784f9b98b6ee38b3';
    sourceArchiveSha256='80040eab31970ec1381bfa57a2c00b507501487efac0220dbd3cd8fb37007941';
    toolset=$NativePlatformToolset; windowsSdk=$NativeWindowsSdkVersion; standardMicrosoftLinker=$true;
    legacyPrebuiltLibrariesUsed=$false; runtimeCompatibilityVerified=$false; files=@($files);
    sourceTreeHash=$treeHash; inputs=$inputs; normalImports=@($normalImports); injectedCoreEarlyImports='ntdll.dll only; user32/gdi32/dbghelp loaded on demand through native loader';
    regionStaticLinked=$true; faultInjectionEnabled=$false; securityOptions=@{aslr=$true;dep=$true;gs=$true;cfg=$false;cfgReason='Explicitly disabled: native probe fast-failed with 0xC0000409 when CFG was enabled on the manual-mapped hook engine.';writableExecutablePeSections=$false;shadowImageSectionProtection=$true;executableTrampolineHeapStillRequired=$true}
}
[IO.File]::WriteAllText((Join-Path $buildRoot 'build-evidence.json'), ($evidence | ConvertTo-Json -Depth 6), [Text.UTF8Encoding]::new($false))
Write-Host "Source-built core: $out"

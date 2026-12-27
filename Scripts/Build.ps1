#requires -Version 7.0
[CmdletBinding()]
param(
    [ValidatePattern('^\d+\.\d+\.\d+(\.\d+)?$')] [string] $Version = '3.1.0',
    [ValidateSet('Debug', 'Release')] [string] $Configuration = 'Release',
    [switch] $AllowCandidateCore,
    [switch] $SourceBuiltCore,
    [switch] $Production,
    [switch] $SkipTests,
    [switch] $SkipInstaller,
    [string] $DotnetPath,
    [string] $MSBuildPath,
    [string] $NativePlatformToolset,
    [ValidatePattern('^10\.0\.\d+\.0$')] [string] $NativeWindowsSdkVersion = '10.0.26100.0',
    [string] $IsccPath
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$repoRoot = Split-Path $PSScriptRoot -Parent
$artifactsRoot = Join-Path $repoRoot 'artifacts'
$buildId = [Guid]::NewGuid().ToString('N')
$stagePath = Join-Path $artifactsRoot "payload-$Version-$buildId"
# Proofs retain the exact fixture paths and hashes. A later build must not
# replace the binaries that an earlier validation record refers to.
$nativeOutput = Join-Path $artifactsRoot "native-$Version-$buildId"
$validationDirectory = $null
$regionEvidence = @()
$nativeLocaleProof = $null
$coreInitializationProof = $null
$managedRegressionProof = $null
$coreManifest = Get-Content -LiteralPath (Join-Path $repoRoot 'Core/manifest.json') -Raw | ConvertFrom-Json

function Invoke-Checked([string] $Program, [string[]] $Arguments) {
    if ([IO.Path]::GetFileName($Program) -eq 'MSBuild.exe') {
        # ToolTask treats environment names case-insensitively. Mixed Windows
        # hosts can provide both Path and PATH; normalize only this child.
        $start = [Diagnostics.ProcessStartInfo]::new($Program)
        $start.UseShellExecute = $false
        $start.CreateNoWindow = $true
        $start.WorkingDirectory = $repoRoot
        $start.RedirectStandardOutput = $true
        $start.RedirectStandardError = $true
        $start.Environment.Clear()
        foreach ($item in [Environment]::GetEnvironmentVariables('Process').GetEnumerator()) {
            $start.Environment[$item.Key.ToString().ToUpperInvariant()] = $item.Value.ToString()
        }
        foreach ($argument in $Arguments) { $start.ArgumentList.Add($argument) }
        $process = [Diagnostics.Process]::Start($start)
        try {
            $output = $process.StandardOutput.ReadToEndAsync()
            $errors = $process.StandardError.ReadToEndAsync()
            $process.WaitForExit()
            Write-Host ($output.Result + $errors.Result)
            if ($process.ExitCode -ne 0) { throw "$Program failed with exit code $($process.ExitCode)." }
        } finally { $process.Dispose() }
        return
    }
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE." }
}

if ($SourceBuiltCore -and $AllowCandidateCore) { throw 'Choose either -SourceBuiltCore or -AllowCandidateCore; source build failures must not fall back to candidate binaries.' }
if ($SourceBuiltCore -and $Configuration -ne 'Release') { throw 'The source-built core currently supports only the Release configuration.' }

if ($Production) {
    if ($AllowCandidateCore) { throw 'Production packages cannot use the development core candidate.' }
    if ($SkipTests -or $SkipInstaller) { throw 'Production packages require tests and an installer.' }
    if ($coreManifest.requiredBaseline.status -ne 'verified') { throw 'Production gate: the exact original core baseline is not verified.' }
    $validation = Get-Content -LiteralPath (Join-Path $repoRoot 'docs/release-validation.json') -Raw | ConvertFrom-Json
    if ($validation.version -ne $Version -or -not $validation.complete) { throw 'Production gate: version-matched Windows VM validation is incomplete.' }
    if (-not $env:LE_SIGN_CERT_SHA1) { throw 'Production gate: LE_SIGN_CERT_SHA1 signing credential is unavailable.' }
} elseif (-not $SourceBuiltCore -and -not $AllowCandidateCore -and $coreManifest.requiredBaseline.status -ne 'verified') {
    throw 'The exact core baseline is unavailable. Use -SourceBuiltCore or -AllowCandidateCore explicitly for development builds.'
}

if (-not $DotnetPath) {
    $DotnetPath = & (Join-Path $PSScriptRoot 'Get-Dotnet.ps1')
}
if (-not (Test-Path -LiteralPath $DotnetPath)) { throw 'Install the .NET SDK pinned by global.json.' }
if (-not $MSBuildPath) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio C++ tools and Windows SDK are required.' }
    $installation = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $installation) { throw 'Visual Studio C++ x86/x64 tools were not found.' }
    $MSBuildPath = Join-Path $installation 'MSBuild/Current/Bin/MSBuild.exe'
}
if (-not (Test-Path -LiteralPath $MSBuildPath)) { throw 'MSBuild.exe was not found.' }
$windowsSdkLib = Join-Path ${env:ProgramFiles(x86)} "Windows Kits/10/Lib/$NativeWindowsSdkVersion/um"
foreach ($architecture in @('x86', 'x64')) {
    if (-not (Test-Path -LiteralPath (Join-Path $windowsSdkLib "$architecture/kernel32.lib"))) {
        throw "Windows SDK $NativeWindowsSdkVersion with $architecture libraries is required."
    }
}
if (-not $NativePlatformToolset) {
    $msbuildRoot = Split-Path (Split-Path (Split-Path $MSBuildPath -Parent) -Parent) -Parent
    $vcTargets = Join-Path $msbuildRoot 'Microsoft/VC'
    $NativePlatformToolset = Get-ChildItem -LiteralPath $vcTargets -Directory |
        Sort-Object Name -Descending | ForEach-Object {
            Get-ChildItem -LiteralPath (Join-Path $_.FullName 'Platforms/x64/PlatformToolsets') -Directory -ErrorAction SilentlyContinue
        } | Sort-Object Name -Descending | Select-Object -First 1 -ExpandProperty Name
    if (-not $NativePlatformToolset) { throw 'No installed native platform toolset was found.' }
}

$processEnvironment = @{}
$taskEnvironment = @{
    DOTNET_CLI_HOME = (Join-Path $repoRoot '.tools/dotnet-cli')
    DOTNET_CLI_TELEMETRY_OPTOUT = '1'
    DOTNET_GENERATE_ASPNET_CERTIFICATE = 'false'
    DOTNET_ADD_GLOBAL_TOOLS_TO_PATH = 'false'
    NUGET_PACKAGES = (Join-Path $repoRoot '.tools/nuget')
}
foreach ($name in $taskEnvironment.Keys) {
    $processEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
    [Environment]::SetEnvironmentVariable($name, $taskEnvironment[$name], 'Process')
}
New-Item -ItemType Directory -Path $taskEnvironment.DOTNET_CLI_HOME, $taskEnvironment.NUGET_PACKAGES -Force | Out-Null

Push-Location $repoRoot
try {
    if ($SourceBuiltCore) {
        & (Join-Path $PSScriptRoot 'Build-Core.ps1') -Configuration $Configuration -MSBuildPath $MSBuildPath -NativePlatformToolset $NativePlatformToolset -NativeWindowsSdkVersion $NativeWindowsSdkVersion
        $sourceCoreEvidence = Get-Content -LiteralPath (Join-Path $repoRoot 'Core/build/build-evidence.json') -Raw | ConvertFrom-Json
        if ($sourceCoreEvidence.faultInjectionEnabled -ne $false) { throw 'The packaged core must be built with test fault injection disabled.' }
        $coreDirectory = Join-Path $repoRoot "Core/build/$Configuration"
        $coreFiles = @('LoaderDll.dll', 'LocaleEmulator.dll') | ForEach-Object {
            $corePath = Join-Path $coreDirectory $_
            if (-not (Test-Path -LiteralPath $corePath -PathType Leaf)) { throw "Source-built core output missing: $corePath" }
            [PSCustomObject]@{name=$_; sha256=(Get-FileHash -LiteralPath $corePath -Algorithm SHA256).Hash.ToLowerInvariant()}
        }
        $coreKind = 'source-built'
        $coreTag = 'source-' + $coreManifest.requiredBaseline.sourceCommit
        if ($Production) {
            # Preserve the reproducible unsigned build and its evidence. Signing
            # changes DLL bytes; pin and package separately signed copies.
            $signedCoreDirectory = Join-Path $artifactsRoot ('signed-core-' + [Guid]::NewGuid().ToString('N'))
            New-Item -ItemType Directory -Path $signedCoreDirectory -Force | Out-Null
            foreach ($file in $coreFiles) { Copy-Item -LiteralPath (Join-Path $coreDirectory $file.name) -Destination $signedCoreDirectory }
            $coreDirectory = $signedCoreDirectory
            & (Join-Path $PSScriptRoot 'sign-package.ps1') -Files @($coreFiles | ForEach-Object { Join-Path $coreDirectory $_.name })
            foreach ($file in $coreFiles) { $file.sha256 = (Get-FileHash -LiteralPath (Join-Path $coreDirectory $file.name) -Algorithm SHA256).Hash.ToLowerInvariant() }
        }
    } elseif ($AllowCandidateCore) {
        $coreDirectory = Join-Path $repoRoot ('Core/' + $coreManifest.developmentCandidate.directory)
        & (Join-Path $PSScriptRoot 'Get-Core.ps1') -AllowCandidateCore
        $coreFiles = $coreManifest.developmentCandidate.files
        $coreKind = 'official-development-candidate'
        $coreTag = $coreManifest.developmentCandidate.releaseTag
    } else {
        $coreDirectory = Join-Path $repoRoot 'Core/baseline-2.5.0.0'
        $coreFiles = $coreManifest.requiredBaseline.files
        $coreKind = 'original-verified-baseline'
        $coreTag = $coreManifest.requiredBaseline.releaseTag
    }
    foreach ($file in $coreFiles) {
        $path = Join-Path $coreDirectory $file.name
        if ((Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash -ne $file.sha256) { throw "Core hash mismatch: $($file.name)" }
    }
    $coreBinaryInfo = @(& (Join-Path $PSScriptRoot 'Inspect-Core.ps1') -Directory $coreDirectory -RequireRegionSupport:$SourceBuiltCore)
    New-Item -ItemType Directory -Path $stagePath, $nativeOutput -Force | Out-Null
    # Compile the exact selected binary hashes into the native worker. A writable
    # sidecar manifest cannot authorize an arbitrary replacement DLL.
    $corePinDirectory = Join-Path $artifactsRoot ('core-pins-' + [Guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $corePinDirectory -Force | Out-Null
    $loaderHash = @($coreFiles | Where-Object name -EQ 'LoaderDll.dll')[0].sha256.ToLowerInvariant()
    $emulatorHash = @($coreFiles | Where-Object name -EQ 'LocaleEmulator.dll')[0].sha256.ToLowerInvariant()
    $corePinHeader = Join-Path $corePinDirectory 'selected_core_pin.h'
    $pinText = @"
#pragma once
namespace le::core {
inline constexpr char CandidateVersion[] = "$coreTag";
inline constexpr char LoaderSha256[] = "$loaderHash";
inline constexpr char EmulatorSha256[] = "$emulatorHash";
}
"@
    [IO.File]::WriteAllText($corePinHeader, $pinText, [Text.UTF8Encoding]::new($false))
    foreach ($project in @('LEGUI', 'LEProc', 'LEUpdater')) {
        $publishPath = Join-Path $artifactsRoot ("publish/$project-$Version-" + [Guid]::NewGuid().ToString('N'))
        # A single shared payload needs the same desktop framework in all
        # apps; mixing Microsoft.NETCore.App's WindowsBase facade with WPF's
        # implementation creates an actual binary conflict.
        Invoke-Checked $DotnetPath @('publish', "$project/$project.csproj", '-c', $Configuration, '-r', 'win-x64', '--self-contained', 'true', '-p:Platform=x64', "-p:Version=$Version", '-p:RuntimeFrameworkVersion=10.0.13', '-p:UseWPF=true', '-p:UseWindowsForms=true', '-p:PublishSingleFile=false', '-p:PublishTrimmed=false', '-o', $publishPath)
        foreach ($sourceFile in Get-ChildItem -LiteralPath $publishPath -Recurse -File) {
            $relativePath = [IO.Path]::GetRelativePath($publishPath, $sourceFile.FullName)
            $destinationPath = Join-Path $stagePath $relativePath
            if (Test-Path -LiteralPath $destinationPath) {
                if ((Get-FileHash -LiteralPath $sourceFile.FullName).Hash -ne (Get-FileHash -LiteralPath $destinationPath).Hash) {
                    throw "Managed publish conflict: $relativePath. Shared runtime files must be identical."
                }
            } else {
                New-Item -ItemType Directory -Path (Split-Path $destinationPath -Parent) -Force | Out-Null
                Copy-Item -LiteralPath $sourceFile.FullName -Destination $destinationPath
            }
        }
    }
    foreach ($app in @('LEGUI', 'LEProc', 'LEUpdater')) {
        $runtimeConfig = Get-Content -LiteralPath (Join-Path $stagePath "$app.runtimeconfig.json") -Raw | ConvertFrom-Json
        foreach ($framework in $runtimeConfig.runtimeOptions.includedFrameworks) {
            if ($framework.version -ne '10.0.13') { throw "Unexpected self-contained runtime version: $($framework.name) $($framework.version)" }
        }
    }
    $workerOutput = Join-Path $nativeOutput 'worker'
    $shellOutput = Join-Path $nativeOutput 'shell'
    Invoke-Checked $MSBuildPath @('LEWorker/LEWorker.vcxproj', '/m', '/nologo', '/verbosity:minimal', "/p:Configuration=$Configuration", '/p:Platform=Win32', "/p:PlatformToolset=$NativePlatformToolset", "/p:WindowsTargetPlatformVersion=$NativeWindowsSdkVersion", "/p:CorePinHeader=$corePinHeader", ('/p:OutDir=' + $workerOutput + '\'))
    Invoke-Checked $MSBuildPath @('LEContextMenuNative/LEContextMenuNative.vcxproj', '/m', '/nologo', '/verbosity:minimal', "/p:Configuration=$Configuration", '/p:Platform=x64', "/p:PlatformToolset=$NativePlatformToolset", "/p:WindowsTargetPlatformVersion=$NativeWindowsSdkVersion", ('/p:OutDir=' + $shellOutput + '\'))
    $stageWorker = Join-Path $stagePath 'x86'
    $stageShell = Join-Path $stagePath "shell/$Version"
    New-Item -ItemType Directory -Path $stageWorker, $stageShell -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $workerOutput 'LEWorker.exe') -Destination $stageWorker
    Copy-Item -LiteralPath (Join-Path $shellOutput 'LEContextMenuHandler.dll') -Destination $stageShell
    foreach ($file in $coreFiles) { Copy-Item -LiteralPath (Join-Path $coreDirectory $file.name) -Destination $stageWorker }
    [IO.File]::WriteAllLines((Join-Path $stageWorker 'core.sha256'), @($coreFiles | ForEach-Object { "$($_.sha256)  $($_.name)" }), [Text.UTF8Encoding]::new($false))
    foreach ($license in @('COPYING', 'COPYING.LESSER')) { Copy-Item -LiteralPath (Join-Path $repoRoot $license) -Destination $stagePath }
    Copy-Item -LiteralPath (Join-Path $repoRoot 'Core/manifest.json') -Destination (Join-Path $stageWorker 'core-manifest.json')
    [IO.File]::WriteAllText((Join-Path $stageWorker 'core-inspection.json'), ($coreBinaryInfo | ConvertTo-Json -Depth 5), [Text.UTF8Encoding]::new($false))
    if ($SourceBuiltCore) { Copy-Item -LiteralPath (Join-Path $repoRoot 'Core/build/build-evidence.json') -Destination (Join-Path $stageWorker 'core-build-evidence.json') }
    foreach ($license in @('LICENSE-GPL.txt', 'LICENSE-LGPL.txt')) {
        Copy-Item -LiteralPath (Join-Path $repoRoot "Core/source-evidence/$license") -Destination $stageWorker
    }
    $languageDirectory = Join-Path $stagePath 'Lang'
    New-Item -ItemType Directory -Path $languageDirectory -Force | Out-Null
    Get-ChildItem -LiteralPath (Join-Path $repoRoot 'LEContextMenuHandler/Lang') -Filter '*.xml' -File |
        ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $languageDirectory }
    if ($Production) {
        $ownedBinaries = @('LEGUI.exe', 'LEProc.exe', 'LEUpdater.exe', 'LEGUI.dll', 'LEProc.dll', 'LEUpdater.dll', 'LECommonLibrary.dll', 'x86/LEWorker.exe', "shell/$Version/LEContextMenuHandler.dll") |
            ForEach-Object { Join-Path $stagePath $_ }
        & (Join-Path $PSScriptRoot 'sign-package.ps1') -Files $ownedBinaries
    }
    if (-not $SkipTests) {
        $validationDirectory = Join-Path $artifactsRoot ("validation-$Version-" + [Guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Path $validationDirectory -Force | Out-Null
        Invoke-Checked $MSBuildPath @('LEContextMenuNative/LEContextMenuTests.vcxproj', '/m', '/nologo', '/verbosity:minimal', "/p:Configuration=$Configuration", '/p:Platform=x64', "/p:PlatformToolset=$NativePlatformToolset", "/p:WindowsTargetPlatformVersion=$NativeWindowsSdkVersion", ('/p:OutDir=' + $shellOutput + '\'))
        Invoke-Checked (Join-Path $shellOutput 'LEContextMenuTests.exe') @((Join-Path $stageShell 'LEContextMenuHandler.dll'))
        $regionOutput = Join-Path $nativeOutput 'region-tests'
        foreach ($regionProject in @('RegionTests', 'RegionProbe', 'RegionDynamicProbe', 'RegionPayload')) {
            Invoke-Checked $MSBuildPath @("LERegion/tests/$regionProject.vcxproj", '/m', '/nologo', '/verbosity:minimal', "/p:Configuration=$Configuration", '/p:Platform=Win32', "/p:PlatformToolset=$NativePlatformToolset", "/p:WindowsTargetPlatformVersion=$NativeWindowsSdkVersion", ('/p:OutDir=' + $regionOutput + '\'))
        }
        Invoke-Checked (Join-Path $regionOutput 'LERegion.Tests.exe') @((Join-Path $regionOutput 'LERegion.Probe.exe'))
        $probeOutput = Join-Path $nativeOutput 'probe'
        Invoke-Checked $MSBuildPath @('LEWorker/tests/NativeProbe.vcxproj', '/m', '/nologo', '/verbosity:minimal', '/p:Configuration=Release', '/p:Platform=Win32', "/p:PlatformToolset=$NativePlatformToolset", "/p:WindowsTargetPlatformVersion=$NativeWindowsSdkVersion", ('/p:OutDir=' + $probeOutput + '\'))
        if ($SourceBuiltCore) {
            & (Join-Path $repoRoot 'Core/port/tests/Test-Abi.ps1') -CoreDirectory $stageWorker -ProbePath (Join-Path $probeOutput 'LEWorker.NativeProbe.exe') -MSBuildPath $MSBuildPath -NativePlatformToolset $NativePlatformToolset -NativeWindowsSdkVersion $NativeWindowsSdkVersion -OutputDirectory (Join-Path $validationDirectory 'core-abi')
            $abiEvidence = Get-Content -LiteralPath (Join-Path $validationDirectory 'core-abi/abi-evidence.json') -Raw | ConvertFrom-Json
            if ($abiEvidence.passed -ne 4) { throw 'The source core ABI guard tests did not all pass.' }
            $initializationDirectory = Join-Path $validationDirectory 'core-initialization'
            & (Join-Path $repoRoot 'Core/port/tests/Test-Initialization.ps1') -CoreDirectory $stageWorker -MSBuildPath $MSBuildPath -NativePlatformToolset $NativePlatformToolset -NativeWindowsSdkVersion $NativeWindowsSdkVersion -OutputDirectory $initializationDirectory
            $coreInitializationProof = Join-Path $initializationDirectory 'initialization-evidence.json'
            $initializationEvidence = Get-Content -LiteralPath $coreInitializationProof -Raw | ConvertFrom-Json
            if ($initializationEvidence.passed -ne 13 -or $initializationEvidence.cases.Count -ne 13 -or $initializationEvidence.productionCore.Count -ne 2 -or
                @($initializationEvidence.cases | Where-Object { -not $_.passed }).Count -ne 0 -or
                $initializationEvidence.productionFaultInjectionEnabled -ne $false) {
                throw 'The source core initialization failure tests did not all pass in isolated fault builds.'
            }
            foreach ($testedFile in $initializationEvidence.productionCore) {
                $selectedFile = @($coreFiles | Where-Object name -EQ $testedFile.name)
                if ($selectedFile.Count -ne 1 -or $selectedFile[0].sha256 -ne $testedFile.sha256) {
                    throw 'Core initialization proofs do not match the selected production DLLs.'
                }
            }
        }
        $managedOutput = @(Invoke-Checked $DotnetPath @('run', '--project', 'Tests/LocaleEmulator.Tests.csproj', '-c', $Configuration, '--', '--integration', $stageWorker, (Join-Path $probeOutput 'LEWorker.NativeProbe.exe')))
        foreach ($line in $managedOutput) { Write-Host $line }
        [IO.File]::WriteAllLines((Join-Path $validationDirectory 'managed-regression.log'), @($managedOutput | ForEach-Object { $_.ToString() }), [Text.UTF8Encoding]::new($false))
        $managedSummaryLines = @($managedOutput | Where-Object { $_ -is [string] -and $_ -match '^(\d+)/(\d+) managed regression scenarios passed\. Evidence: (.+)$' })
        if ($managedSummaryLines.Count -ne 1) { throw 'Missing managed regression summary.' }
        $managedSummary = [regex]::Match($managedSummaryLines[0], '^(\d+)/(\d+) managed regression scenarios passed\. Evidence: (.+)$')
        if ($managedSummary.Groups[1].Value -ne $managedSummary.Groups[2].Value) { throw 'Not all managed regression scenarios passed.' }
        $managedScratch = [IO.Path]::GetFullPath($managedSummary.Groups[3].Value)
        $managedScratchPrefix = Join-Path ([IO.Path]::GetTempPath()) 'locale-modern-tests-'
        if (-not $managedScratch.StartsWith($managedScratchPrefix, [StringComparison]::OrdinalIgnoreCase)) { throw 'Unexpected managed evidence directory.' }
        Copy-Item -LiteralPath $managedScratch -Destination (Join-Path $validationDirectory 'managed-tests') -Recurse
        $managedRuntime = Join-Path $validationDirectory 'managed-runtime'
        Copy-Item -LiteralPath (Join-Path $repoRoot "Tests/bin/$Configuration/net10.0-windows") -Destination $managedRuntime -Recurse
        $managedRegressionProof = Join-Path $validationDirectory 'managed-verification.json'
        $managedProof = [ordered]@{
            schemaVersion=1; completedUtc=[DateTimeOffset]::UtcNow.ToString('O'); passed=$true
            caseCount=[int]$managedSummary.Groups[1].Value; coreKind=$coreKind; originalEvidenceDirectory=$managedScratch
            preservedEvidenceDirectory=(Join-Path $validationDirectory 'managed-tests'); preservedRuntimeDirectory=$managedRuntime
            runtimeFiles=@(Get-ChildItem -LiteralPath $managedRuntime -Recurse -File | Sort-Object FullName | ForEach-Object {
                [ordered]@{path=[IO.Path]::GetRelativePath($managedRuntime, $_.FullName).Replace('\','/');sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()}
            })
            worker=(Join-Path $stageWorker 'LEWorker.exe'); workerSha256=(Get-FileHash -LiteralPath (Join-Path $stageWorker 'LEWorker.exe') -Algorithm SHA256).Hash.ToLowerInvariant()
            coreFiles=@($coreFiles | Select-Object name, sha256)
        }
        [IO.File]::WriteAllText($managedRegressionProof, ($managedProof | ConvertTo-Json -Depth 8), [Text.UTF8Encoding]::new($false))
        $workerPath = Join-Path $stageWorker 'LEWorker.exe'
        $probePath = Join-Path $probeOutput 'LEWorker.NativeProbe.exe'
        $workerTestScript = Join-Path $repoRoot 'LEWorker/tests/Test-Worker.ps1'
        $workerCompatibility = @{ LegacyUiBehavior = (-not [bool]$SourceBuiltCore) }
        $selfTest = Start-Process -FilePath $workerPath -ArgumentList '--self-test' -WindowStyle Hidden -PassThru
        try {
            if (-not $selfTest.WaitForExit(30000)) { $selfTest.Kill(); throw 'Native worker ABI/protocol self-test timed out.' }
            if ($selfTest.ExitCode -ne 0) { throw 'Native worker ABI/protocol self-test failed.' }
        } finally { $selfTest.Dispose() }
        Write-Host 'PASS native worker ABI/protocol self-test'
        function Invoke-NativeLocaleCase([string] $LocaleName, [uint32] $Flags, [string] $Scenario, [hashtable] $Options = @{}) {
            $caseOutput = @(& $workerTestScript @workerCompatibility -WorkerPath $workerPath -ProbePath $probePath -LocaleName $LocaleName -Flags $Flags @Options)
            foreach ($line in $caseOutput) { Write-Host $line }
            $reportLine = @($caseOutput | Where-Object { $_ -is [string] -and $_ -match 'Evidence: (.+)$' })
            if ($reportLine.Count -ne 1) { throw "Missing native locale report: $LocaleName $Scenario" }
            $reportPath = [regex]::Match($reportLine[0], 'Evidence: (.+)$').Groups[1].Value
            $reportFiles = @('', '.tls', '.child', '.child.tls', '.stdout', '.stderr', '.stdin') | ForEach-Object {
                $path = $reportPath + $_
                if (Test-Path -LiteralPath $path -PathType Leaf) {
                    [ordered]@{path=$path; sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()}
                }
            }
            [PSCustomObject]@{locale=$LocaleName; flags=$Flags; scenario=$Scenario; passed=$true; report=$reportPath; reportFiles=@($reportFiles)}
        }
        $nativeLocaleCases = @()
        foreach ($flags in @(1, 2, 3, 6)) {
            $nativeLocaleCases += Invoke-NativeLocaleCase 'ja-JP' $flags 'independent-flags'
        }
        foreach ($localeName in @('ja-JP', 'ko-KR', 'zh-CN', 'zh-TW')) {
            foreach ($flags in @(0, 7)) {
                $nativeLocaleCases += Invoke-NativeLocaleCase $localeName $flags $(if ($flags -eq 0) { 'ui-off' } else { 'ui-on' })
            }
            $nativeLocaleCases += Invoke-NativeLocaleCase $localeName 7 'child' @{SpawnChild=$true}
            $nativeLocaleCases += Invoke-NativeLocaleCase $localeName 7 'redirected-child' @{Redirected=$true; SpawnChild=$true}
            $nativeLocaleCases += Invoke-NativeLocaleCase $localeName 7 'redirected-suspended' @{Redirected=$true; ResumeSuspended=$true}
        }
        if ($nativeLocaleCases.Count -ne 24) { throw 'Incomplete native NLS/GDI matrix.' }
        $nativeLocaleProof = Join-Path $validationDirectory 'nls-verification.json'
        $nativeLocaleSummary = [ordered]@{
            schemaVersion=1; passed=$true; completedUtc=[DateTimeOffset]::UtcNow.ToString('O'); caseCount=$nativeLocaleCases.Count
            coreKind=$coreKind; legacyUiBehavior=[bool]$workerCompatibility.LegacyUiBehavior; cases=$nativeLocaleCases
            binaries=@(@($workerPath, $probePath) + @($coreFiles | ForEach-Object { Join-Path $stageWorker $_.name }) | ForEach-Object {
                [ordered]@{path=$_; sha256=(Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash.ToLowerInvariant()}
            })
            physicalFontCharsetRequired=$false; fontCharsetScope='Configured logical charset is required; clean machines may substitute a realized font when matching language fonts are absent.'
        }
        if ($SourceBuiltCore) {
            $negativeOutput = Join-Path $nativeOutput 'probe-negative'
            Invoke-Checked $MSBuildPath @('LEWorker/tests/NativeProbe.vcxproj', '/nologo', '/verbosity:minimal', '/p:Configuration=Release', '/p:Platform=Win32', '/p:ProbeFaultInjection=true', "/p:PlatformToolset=$NativePlatformToolset", "/p:WindowsTargetPlatformVersion=$NativeWindowsSdkVersion", ('/p:OutDir=' + $negativeOutput + '\'), ('/p:IntDir=' + $negativeOutput + '/obj/'))
            $negativeProbe = Join-Path $negativeOutput 'LEWorker.NativeProbe.exe'
            $rejection = $null
            try { & $workerTestScript @workerCompatibility -WorkerPath $workerPath -ProbePath $negativeProbe -LocaleName 'ja-JP' -Flags 7 | Out-Null }
            catch { $rejection = $_.Exception.Message }
            if ($rejection -notmatch '^Probe mismatch for acp(MbRequired|DecodedCount|Decoded|WcRequired|EncodedCount|Encoded|UsedDefault):') {
                throw "The deliberately incorrect ACP conversion did not produce the expected assertion: $rejection"
            }
            $negativeReports = @(Get-ChildItem -LiteralPath $negativeOutput -File -Filter 'native-probe-*.txt')
            if ($negativeReports.Count -ne 1 -or (Get-Content -LiteralPath $negativeReports[0].FullName -Raw) -notmatch '(?m)^ansi=932\r?$') {
                throw 'The negative oracle must retain GetACP=932 while its actual ACP conversion fails.'
            }
            $nativeLocaleSummary.negativeOracle = [ordered]@{
                passed=$true; rejection=$rejection; report=$negativeReports[0].FullName
                reportSha256=(Get-FileHash -LiteralPath $negativeReports[0].FullName -Algorithm SHA256).Hash.ToLowerInvariant()
                probe=$negativeProbe; probeSha256=(Get-FileHash -LiteralPath $negativeProbe -Algorithm SHA256).Hash.ToLowerInvariant()
                testOnlyFaultInjection=$true; productionPayloadContainsFaultProbe=$false
            }
            Write-Host 'PASS native NLS negative oracle (wrong ACP conversion detected with GetACP=932)'
        }
        [IO.File]::WriteAllText($nativeLocaleProof, ($nativeLocaleSummary | ConvertTo-Json -Depth 10), [Text.UTF8Encoding]::new($false))
        & $workerTestScript @workerCompatibility -WorkerPath $workerPath -ProbePath $probePath -ResumeSuspended
        & $workerTestScript @workerCompatibility -WorkerPath $workerPath -ProbePath $probePath -DisconnectAfterStart
        & $workerTestScript @workerCompatibility -WorkerPath $workerPath -ProbePath $probePath -Redirected
        & $workerTestScript @workerCompatibility -WorkerPath $workerPath -ProbePath $probePath -Redirected -DisconnectAfterStart
        & $workerTestScript @workerCompatibility -WorkerPath $workerPath -ProbePath $probePath -InvalidRedirectedHandle
        if ($SourceBuiltCore) {
            $regionScript = Join-Path $repoRoot 'LERegion/tests/Test-RegionWorker.ps1'
            foreach ($fixture in @('static', 'dynamic', 'dll')) {
                $regionProbe = Join-Path $regionOutput $(if ($fixture -eq 'static') { 'LERegion.Probe.exe' } else { 'LERegion.DynamicProbe.exe' })
                $reportDirectory = Join-Path $validationDirectory "region-$fixture"
                & $regionScript -WorkerPath $workerPath -ProbePath $regionProbe -Fixture $fixture -RunMatrix -ReportDirectory $reportDirectory
                $proofPath = Join-Path $reportDirectory 'matrix-verification.json'
                $proof = Get-Content -LiteralPath $proofPath -Raw | ConvertFrom-Json
                $expectedCases = if ($fixture -eq 'static') { 32 } else { 36 }
                if (-not $proof.passed -or $proof.caseCount -ne $expectedCases) { throw "Incomplete region matrix: $fixture" }
                $regionEvidence += [PSCustomObject]@{fixture=$fixture; kind='matrix'; caseCount=$proof.caseCount; proof=$proofPath}
            }
            foreach ($fixture in @('dynamic', 'dll')) {
                foreach ($redirected in @($false, $true)) {
                    $reportDirectory = Join-Path $validationDirectory ("region-failure-$fixture-" + $(if ($redirected) { 'redirected' } else { 'direct' }))
                    & $regionScript -WorkerPath $workerPath -ProbePath (Join-Path $regionOutput 'LERegion.DynamicProbe.exe') -Fixture $fixture -UnsupportedEntry -Redirected:$redirected -ReportDirectory $reportDirectory
                    $proofPath = Join-Path $reportDirectory 'verification.json'
                    $proof = Get-Content -LiteralPath $proofPath -Raw | ConvertFrom-Json
                    if (-not $proof.passed) { throw "Incomplete region failure test: $fixture redirected=$redirected" }
                    $regionEvidence += [PSCustomObject]@{fixture=$fixture; kind='unsupported-entry'; caseCount=1; proof=$proofPath}
                }
            }
            $unicodeProbeDirectory = Join-Path $validationDirectory '리전 목 프로그램 path with spaces'
            New-Item -ItemType Directory -Path $unicodeProbeDirectory -Force | Out-Null
            $unicodeProbe = Join-Path $unicodeProbeDirectory '목 프로그램.exe'
            Copy-Item -LiteralPath (Join-Path $regionOutput 'LERegion.DynamicProbe.exe') -Destination $unicodeProbe
            Copy-Item -LiteralPath (Join-Path $regionOutput 'LERegion.Payload.dll') -Destination $unicodeProbeDirectory
            foreach ($fixture in @('dynamic', 'dll')) {
                $reportDirectory = Join-Path $validationDirectory "region-unicode-$fixture"
                & $regionScript -WorkerPath $workerPath -ProbePath $unicodeProbe -Fixture $fixture -ReloadUser32 -MockApp -Redirected -Suspended -ReportDirectory $reportDirectory
                $proofPath = Join-Path $reportDirectory 'verification.json'
                $proof = Get-Content -LiteralPath $proofPath -Raw | ConvertFrom-Json
                if (-not $proof.passed) { throw "Incomplete Unicode-path region test: $fixture" }
                $regionEvidence += [PSCustomObject]@{fixture=$fixture; kind='unicode-space-path-reload-suspend'; caseCount=1; proof=$proofPath}
            }
            foreach ($fixture in @('static', 'dynamic', 'dll')) {
                $regionProbe = Join-Path $regionOutput $(if ($fixture -eq 'static') { 'LERegion.Probe.exe' } else { 'LERegion.DynamicProbe.exe' })
                foreach ($localeName in @('zh-CN', 'zh-TW')) {
                    foreach ($redirected in @($false, $true)) {
                        $reportDirectory = Join-Path $validationDirectory ("region-chinese-$fixture-$localeName-" + $(if ($redirected) { 'redirected' } else { 'direct' }))
                        & $regionScript -WorkerPath $workerPath -ProbePath $regionProbe -Fixture $fixture -Locale $localeName -MockApp -Redirected:$redirected -ReportDirectory $reportDirectory
                        $proofPath = Join-Path $reportDirectory 'verification.json'
                        $proof = Get-Content -LiteralPath $proofPath -Raw | ConvertFrom-Json
                        if (-not $proof.passed) { throw "Incomplete Chinese profile region test: $fixture $localeName redirected=$redirected" }
                        $regionEvidence += [PSCustomObject]@{fixture=$fixture; kind='chinese-profile-mock'; caseCount=1; proof=$proofPath}
                    }
                }
            }
        } else {
            & $workerTestScript @workerCompatibility -WorkerPath $workerPath -ProbePath $probePath -Flags 16 -ExpectCapabilityFailure
            & $workerTestScript @workerCompatibility -WorkerPath $workerPath -ProbePath $probePath -Flags 16 -ExpectCapabilityFailure -Redirected
        }
        $corruptDirectory = Join-Path $artifactsRoot ('tests/core-corruption-' + [Guid]::NewGuid().ToString('N'))
        New-Item -ItemType Directory -Path $corruptDirectory -Force | Out-Null
        foreach ($fileName in @('LEWorker.exe', 'LoaderDll.dll', 'LocaleEmulator.dll', 'core.sha256')) {
            Copy-Item -LiteralPath (Join-Path $stageWorker $fileName) -Destination $corruptDirectory
        }
        [IO.File]::WriteAllText((Join-Path $corruptDirectory 'LocaleEmulator.dll'), 'Intentional core hash mismatch fixture.')
        & $workerTestScript @workerCompatibility -WorkerPath (Join-Path $corruptDirectory 'LEWorker.exe') -ProbePath $probePath -ExpectHashFailure
        # A replacement sidecar must not authorize a replacement DLL either.
        $tamperedLines = @('LoaderDll.dll', 'LocaleEmulator.dll') | ForEach-Object {
            (Get-FileHash -LiteralPath (Join-Path $corruptDirectory $_) -Algorithm SHA256).Hash.ToLowerInvariant() + '  ' + $_
        }
        [IO.File]::WriteAllLines((Join-Path $corruptDirectory 'core.sha256'), @($tamperedLines), [Text.UTF8Encoding]::new($false))
        & $workerTestScript @workerCompatibility -WorkerPath (Join-Path $corruptDirectory 'LEWorker.exe') -ProbePath $probePath -ExpectHashFailure
    }
    $selectedCore = [ordered]@{
        schemaVersion=1; packageVersion=$Version; kind=$coreKind; tag=$coreTag
        sourceBuilt=[bool]$SourceBuiltCore; sourceCommit=$(if ($SourceBuiltCore) { $coreManifest.requiredBaseline.sourceCommit } else { $null })
        files=@($coreFiles | Select-Object name, sha256); automatedHostTestsPassed=(-not $SkipTests)
        regionCapabilityVerified=([bool]$SourceBuiltCore -and -not $SkipTests)
        regionTestCases=$(if ($regionEvidence.Count -eq 0) { 0 } else { [int]($regionEvidence | Measure-Object -Property caseCount -Sum).Sum })
        initializationFailurePropagationVerified=([bool]$coreInitializationProof)
        initializationFailureTestCases=$(if ($coreInitializationProof) { 13 } else { 0 })
        faultInjectionEnabled=$(if ($SourceBuiltCore) { [bool]$sourceCoreEvidence.faultInjectionEnabled } else { $null })
        exactOriginalBaselineVerified=($coreManifest.requiredBaseline.status -eq 'verified'); productionReleaseValidated=[bool]$Production
    }
    [IO.File]::WriteAllText((Join-Path $stageWorker 'core-selection.json'), ($selectedCore | ConvertTo-Json -Depth 5), [Text.UTF8Encoding]::new($false))
    $hashLines = Get-ChildItem -LiteralPath $stagePath -Recurse -File | Sort-Object FullName | ForEach-Object {
        (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant() + '  ' + [IO.Path]::GetRelativePath($stagePath, $_.FullName).Replace('\', '/')
    }
    [IO.File]::WriteAllLines((Join-Path $stagePath 'payload.sha256'), @($hashLines), [Text.UTF8Encoding]::new($false))
    if (-not $SkipInstaller) {
        if (-not $IsccPath) { $IsccPath = & (Join-Path $PSScriptRoot 'Get-InnoSetup.ps1') }
        if (-not $SkipTests) {
            & (Join-Path $repoRoot 'Tests/Test-InstallerTransaction.ps1') -IsccPath $IsccPath -OutputDirectory (Join-Path $validationDirectory 'installer-transaction')
            & (Join-Path $PSScriptRoot 'Test-RegistryTransaction.ps1') -IsccPath $IsccPath -OutputDirectory (Join-Path $validationDirectory 'registry-transaction')
        }
        $installerDirectory = Join-Path $artifactsRoot 'installer'
        & (Join-Path $PSScriptRoot 'Export-Source.ps1') -Version $Version -OutputDirectory $installerDirectory
        $suffix = if ($Production) { '' } else { '-dev-unsigned' }
        $compilerArguments = @('/Q', "/DAppVersion=$Version", "/DPayloadDir=$stagePath", "/DOutputDir=$installerDirectory", "/DPackageSuffix=$suffix")
        if ($Production) {
            $pwshPath = (Get-Process -Id $PID).Path
            $signScript = Join-Path $PSScriptRoot 'sign-package.ps1'
            # ISCC expands its own $q and $f tokens. The command receives only
            # the generated output file; credentials stay in the process env.
            $signCommand = '$q' + $pwshPath + '$q -NoProfile -File $q' + $signScript + '$q -Files $f'
            $compilerArguments += @('/DProductionPackage=1', ('/SProductionSign=' + $signCommand))
        }
        $compilerArguments += 'Installer/LocaleEmulator.iss'
        Invoke-Checked $IsccPath $compilerArguments
        $installerPath = Join-Path $installerDirectory "LocaleEmulator-$Version-win-x64$suffix.exe"
        if ($Production -and (Get-AuthenticodeSignature -LiteralPath $installerPath).Status -ne 'Valid') { throw 'Signed installer verification failed.' }
        $hash = (Get-FileHash -LiteralPath $installerPath -Algorithm SHA256).Hash.ToLowerInvariant()
        [IO.File]::WriteAllText(($installerPath + '.sha256'), ($hash + '  ' + [IO.Path]::GetFileName($installerPath) + [Environment]::NewLine), [Text.UTF8Encoding]::new($false))
        $buildEvidence = [ordered]@{
            schemaVersion = 1
            version = $Version
            createdAtUtc = [DateTimeOffset]::UtcNow.ToString('O')
            sdkVersion = (& $DotnetPath --version)
            runtimeVersion = '10.0.13'
            nativePlatformToolset = $NativePlatformToolset
            nativeWindowsSdkVersion = $NativeWindowsSdkVersion
            installer = [IO.Path]::GetFileName($installerPath)
            installerSha256 = $hash
            installerBytes = (Get-Item -LiteralPath $installerPath).Length
            automatedTestsRun = (-not $SkipTests)
            coreReleaseTag = $coreTag
            coreKind = $coreKind
            coreFiles = @($coreFiles | Select-Object name, sha256)
            coreInspection = $coreBinaryInfo
            regionPatch = 'optional-profile-feature'
            validationDirectory = $validationDirectory
            regionTests = $regionEvidence
            nativeNlsGdiProof = $nativeLocaleProof
            coreInitializationProof = $coreInitializationProof
            managedRegressionProof = $managedRegressionProof
            exactBaselineVerified = ($coreManifest.requiredBaseline.status -eq 'verified')
            signedProductionPackage = [bool]$Production
            cleanWindowsVmValidation = [bool]$Production
        }
        [IO.File]::WriteAllText((Join-Path $installerDirectory 'build-evidence.json'), ($buildEvidence | ConvertTo-Json -Depth 6), [Text.UTF8Encoding]::new($false))
        Write-Host "Installer: $installerPath"
    }
    Write-Host "Verified staged payload: $stagePath"
} finally {
    Pop-Location
    foreach ($name in $processEnvironment.Keys) {
        [Environment]::SetEnvironmentVariable($name, $processEnvironment[$name], 'Process')
    }
}

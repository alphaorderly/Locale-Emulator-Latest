#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string] $IsccPath,
    [string] $OutputDirectory
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
if (-not $OutputDirectory) { $OutputDirectory = Join-Path $repoRoot ('artifacts/installer-tests/' + [Guid]::NewGuid().ToString('N')) }
$evidenceRoot = [IO.Path]::GetFullPath($OutputDirectory)
New-Item -ItemType Directory -Path $evidenceRoot -Force | Out-Null
$source = Join-Path $evidenceRoot 'source.txt'
[IO.File]::WriteAllText($source, 'Isolated installer transaction fixture.', [Text.UTF8Encoding]::new($false))
foreach ($testCase in @('success', 'failure')) {
    $destination = Join-Path $evidenceRoot $testCase
    $compilerArguments = @('/Q', ('/O' + $evidenceRoot), "/DFixtureSource=$source", "/DFixtureDestination=$destination", "/DFixtureCase=$testCase")
    if ($testCase -eq 'failure') { $compilerArguments += '/DInjectFailure=1' }
    $compilerArguments += (Join-Path $PSScriptRoot 'InstallerTransaction.iss')
    & $IsccPath @compilerArguments
    if ($LASTEXITCODE -ne 0) { throw "Installer fixture compilation failed: $testCase" }
    $executable = Join-Path $evidenceRoot "installer-transaction-$testCase.exe"
    $log = Join-Path $evidenceRoot "$testCase.log"
    # A local uninstaller is required to exercise the finalization directive.
    # The directive returns False in the control case: no Add/Remove Programs
    # entry, shortcut, restart, UAC, or real application registration is created.
    $process = Start-Process -FilePath $executable -ArgumentList @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/NOICONS', ('/LOG="' + $log + '"')) -WindowStyle Hidden -PassThru
    try {
        if (-not $process.WaitForExit(30000)) { $process.Kill($true); throw 'The installer transaction fixture timed out.' }
        $payload = Join-Path $destination 'payload.txt'
        if ($testCase -eq 'success') {
            if ($process.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $payload)) { throw 'The control installation did not succeed.' }
            if ((Get-FileHash -LiteralPath $payload).Hash -ne (Get-FileHash -LiteralPath $source).Hash) { throw 'The control payload bytes changed.' }
        } else {
            if ($process.ExitCode -eq 0 -or (Test-Path -LiteralPath $payload)) { throw 'A failing commit was reported as success or its payload was not rolled back.' }
            $failureLog = Get-Content -LiteralPath $log -Raw
            if ($failureLog -notmatch 'LE_TEST_EXPECTED_REGISTRATION_FAILURE') { throw 'The fault-injected commit failure was not recorded.' }
            if ($failureLog -notmatch 'Rolling back changes\.' -or $failureLog -match '\bInstallation process succeeded\.') {
                throw 'The finalization failure did not take the fatal rollback path.'
            }
        }
        Write-Host "PASS Inno file transaction $testCase (exit $($process.ExitCode))"
    } finally { $process.Dispose() }
}
Write-Host "Installer transaction evidence: $evidenceRoot"

#requires -Version 7.0
[CmdletBinding()]
param([Parameter(Mandatory)] [string] $IsccPath, [string] $OutputDirectory)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
$id = [Guid]::NewGuid().ToString('N')
if (-not $OutputDirectory) { $OutputDirectory = Join-Path $repoRoot "artifacts/registry-tests/$id" }
$evidenceRoot = [IO.Path]::GetFullPath($OutputDirectory)
New-Item -ItemType Directory -Path $evidenceRoot -Force | Out-Null
$source = Join-Path $evidenceRoot 'source.txt'
[IO.File]::WriteAllText($source, 'Isolated registry transaction fixture.', [Text.UTF8Encoding]::new($false))
$registryKey = "Software\LocaleEmulator.TestFixture\$id"
$fixture = Join-Path $repoRoot 'Installer/tests/RegistryTransactionFixture.iss'
& $IsccPath /Q ('/O' + $evidenceRoot) "/DFixtureSource=$source" "/DFixtureDestination=$evidenceRoot/installed" "/DFixtureRegistryKey=$registryKey" $fixture
if ($LASTEXITCODE -ne 0) { throw 'Registry transaction fixture compilation failed.' }
$log = Join-Path $evidenceRoot 'fixture.log'
$process = Start-Process -FilePath (Join-Path $evidenceRoot 'registry-transaction-fixture.exe') -ArgumentList @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/NOICONS', ('/LOG="' + $log + '"')) -WindowStyle Hidden -PassThru
try {
    if (-not $process.WaitForExit(30000)) { $process.Kill($true); throw 'Registry transaction fixture timed out.' }
    if ($process.ExitCode -ne 0) { throw "Registry transaction fixture failed with exit $($process.ExitCode); see $log." }
} finally { $process.Dispose() }
$text = Get-Content -LiteralPath $log -Raw
$required = @('string-and-absent-value-rollback', 'preserve-existing-empty-key-and-remove-new-key', 'expandable-string-type-and-data', 'preserve-unrelated-values-and-subkeys', 'partial-removal-rollback', 'failed-write-restores-prior-values', 'unsupported-type-preserved', 'registry-fixture-cleanup')
foreach ($name in $required) {
    if ($text -notmatch [regex]::Escape("LE_TEST_PASS $name")) { throw "Missing registry transaction result: $name" }
    Write-Host "PASS Inno registry transaction $name"
}
$view = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::CurrentUser, [Microsoft.Win32.RegistryView]::Registry64)
try {
    $remaining = $view.OpenSubKey($registryKey)
    if ($remaining) { $remaining.Dispose(); throw 'The isolated fixture registry key was not removed.' }
} finally { $view.Dispose() }
[IO.File]::WriteAllText((Join-Path $evidenceRoot 'results.json'), ([ordered]@{createdAtUtc=[DateTimeOffset]::UtcNow.ToString('O');passedScenarios=$required.Count;results=$required;registryScope=$registryKey;registryKeyRemoved=$true;applicationOrExplorerRegistrationPerformed=$false} | ConvertTo-Json), [Text.UTF8Encoding]::new($false))
Write-Host "Registry transaction evidence: $evidenceRoot"

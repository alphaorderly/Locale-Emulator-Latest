#requires -Version 7.0
[CmdletBinding()]
param([switch] $AllowCandidateCore)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
$manifest = Get-Content -LiteralPath (Join-Path $repoRoot 'Core/manifest.json') -Raw | ConvertFrom-Json
if (-not $AllowCandidateCore) {
    throw "Exact $($manifest.requiredBaseline.releaseTag) baseline unavailable: $($manifest.requiredBaseline.reason) Use -AllowCandidateCore only for development; production packages remain gated."
}

$candidate = $manifest.developmentCandidate
$destination = Join-Path $repoRoot ('Core/' + $candidate.directory)
$downloadDirectory = Join-Path $repoRoot '.tools/downloads'
New-Item -ItemType Directory -Path $destination, $downloadDirectory -Force | Out-Null
$archivePath = Join-Path $downloadDirectory 'Locale.Emulator.2.5.0.1.zip'
if (-not (Test-Path -LiteralPath $archivePath)) {
    Invoke-WebRequest -Uri $candidate.assetUrl -OutFile $archivePath
}
if ((Get-FileHash -LiteralPath $archivePath -Algorithm SHA256).Hash -ne $candidate.archiveSha256) {
    throw 'Official candidate archive SHA-256 does not match the reviewed manifest.'
}

# Read only the two intended entries. Do not extract or execute upstream EXEs.
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = [IO.Compression.ZipFile]::OpenRead($archivePath)
try {
    foreach ($file in $candidate.files) {
        $entries = @($archive.Entries | Where-Object { $_.Name -eq $file.name })
        if ($entries.Count -ne 1) { throw "Ambiguous or missing archive entry: $($file.name)" }
        $filePath = Join-Path $destination $file.name
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entries[0], $filePath, $true)
        if ((Get-FileHash -LiteralPath $filePath -Algorithm SHA256).Hash -ne $file.sha256) {
            throw "Candidate hash mismatch: $($file.name)"
        }
        $bytes = [IO.File]::ReadAllBytes($filePath)
        $peOffset = [BitConverter]::ToInt32($bytes, 0x3c)
        if ([BitConverter]::ToUInt32($bytes, $peOffset) -ne 0x4550 -or
            [BitConverter]::ToUInt16($bytes, $peOffset + 4) -ne 0x14c) {
            throw "Candidate is not a PE32 x86 DLL: $($file.name)"
        }
    }
} finally { $archive.Dispose() }
$null = & (Join-Path $PSScriptRoot 'Inspect-Core.ps1') -Directory $destination
$hashLines = @($candidate.files | ForEach-Object { "$($_.sha256)  $($_.name)" })
[IO.File]::WriteAllLines((Join-Path $destination 'core.sha256'), $hashLines, [Text.UTF8Encoding]::new($false))
Write-Host "Verified official development candidate at $destination. Exact baseline and release validation remain outstanding."

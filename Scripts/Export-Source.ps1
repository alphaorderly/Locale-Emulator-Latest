#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Version,
    [Parameter(Mandatory)] [string] $OutputDirectory
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
$manifest = Get-Content -LiteralPath (Join-Path $repoRoot 'Core/manifest.json') -Raw | ConvertFrom-Json
$baseline = $manifest.requiredBaseline
$downloads = Join-Path $repoRoot '.tools/downloads'
New-Item -ItemType Directory -Path $downloads, $OutputDirectory -Force | Out-Null
$coreArchive = Join-Path $downloads ("Locale-Emulator-Core-$($baseline.sourceCommit).zip")
if (-not (Test-Path -LiteralPath $coreArchive)) {
    Invoke-WebRequest -Uri $baseline.sourceArchiveUrl -OutFile $coreArchive
}
if ((Get-FileHash -LiteralPath $coreArchive -Algorithm SHA256).Hash -ne $baseline.sourceArchiveSha256) {
    throw 'Pinned upstream source archive hash mismatch.'
}
Copy-Item -LiteralPath $coreArchive -Destination $OutputDirectory -Force
# Do not unpack or run the original archived compiler, WDK or libraries.
Add-Type -AssemblyName System.IO.Compression.FileSystem
$modernArchive = Join-Path $OutputDirectory "LocaleEmulator-$Version-source.zip"
$archive = [IO.Compression.ZipArchive]::new([IO.File]::Create($modernArchive), [IO.Compression.ZipArchiveMode]::Create)
Push-Location $repoRoot
try {
    # Include the actual worktree source, including not-yet-committed files.
    # git archive HEAD would silently package the pre-modernization code.
    $listed = (& git ls-files --cached --others --exclude-standard -z) -join "`n"
    if ($LASTEXITCODE -ne 0) { throw 'Source export requires a Git checkout.' }
    $files = $listed.Split([char]0, [StringSplitOptions]::RemoveEmptyEntries) | Sort-Object -Unique
    foreach ($relativePath in $files) {
        # Generated native outputs and the unmodified extraction are not port
        # source. The complete, hash-pinned upstream archive is supplied beside
        # this archive, while Core/port and LERegion remain in this one.
        if ($relativePath.Replace('\', '/') -match '^Core/(build|upstream)/') { continue }
        $sourcePath = Join-Path $repoRoot $relativePath
        if (Test-Path -LiteralPath $sourcePath -PathType Leaf) {
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $sourcePath, $relativePath.Replace('\', '/'), [IO.Compression.CompressionLevel]::Optimal) | Out-Null
        }
    }
} finally { Pop-Location; $archive.Dispose() }
foreach ($file in @($modernArchive, (Join-Path $OutputDirectory ([IO.Path]::GetFileName($coreArchive))))) {
    $hash = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant()
    [IO.File]::WriteAllText(($file + '.sha256'), ($hash + '  ' + [IO.Path]::GetFileName($file) + [Environment]::NewLine), [Text.UTF8Encoding]::new($false))
}
Write-Host "Source archives: $OutputDirectory"

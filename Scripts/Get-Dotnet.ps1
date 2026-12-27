#requires -Version 7.0
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
$sdkVersion = '10.0.402'
$toolDirectory = Join-Path $repoRoot ".tools/dotnet-$sdkVersion"
$dotnetPath = Join-Path $toolDirectory 'dotnet.exe'
if (Test-Path -LiteralPath $dotnetPath) { Write-Output $dotnetPath; return }
$downloadDirectory = Join-Path $repoRoot '.tools/downloads'
New-Item -ItemType Directory -Path $downloadDirectory, $toolDirectory -Force | Out-Null
$downloadPath = Join-Path $downloadDirectory "dotnet-sdk-$sdkVersion-win-x64.zip"
# Microsoft release metadata for the October 13, 2026 security update:
# https://builds.dotnet.microsoft.com/dotnet/release-metadata/10.0/releases.json
$expectedHash = 'ae4fd528cb7e9f6af6aaf7de36715a69f761f183744f1bb3025d19f5a92447090ec561410e46266c1d10a63781ed6f3de771760bc76c876d87daabc367b898cd'
if (-not (Test-Path -LiteralPath $downloadPath)) {
    Invoke-WebRequest -Uri "https://builds.dotnet.microsoft.com/dotnet/Sdk/$sdkVersion/dotnet-sdk-$sdkVersion-win-x64.zip" -OutFile $downloadPath
}
if ((Get-FileHash -LiteralPath $downloadPath -Algorithm SHA512).Hash -ne $expectedHash) { throw 'Microsoft portable SDK SHA-512 mismatch.' }
Expand-Archive -LiteralPath $downloadPath -DestinationPath $toolDirectory -Force
if (-not (Test-Path -LiteralPath $dotnetPath)) { throw 'Portable SDK extraction did not produce dotnet.exe.' }
Write-Output $dotnetPath

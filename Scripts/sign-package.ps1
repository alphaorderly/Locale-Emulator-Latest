#requires -Version 7.0
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string[]] $Files,
    [string] $CertificateThumbprint = $env:LE_SIGN_CERT_SHA1,
    [string] $TimestampUrl = 'https://timestamp.digicert.com',
    [string] $SignToolPath
)

$ErrorActionPreference = 'Stop'
if ([string]::IsNullOrWhiteSpace($CertificateThumbprint)) {
    throw 'Production signing requires LE_SIGN_CERT_SHA1 or -CertificateThumbprint. No certificate is chosen implicitly.'
}
if ($TimestampUrl -notmatch '^https://') { throw 'The RFC 3161 timestamp URL must use HTTPS.' }
if (-not $SignToolPath) {
    $sdkBin = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits/10/bin'
    $SignToolPath = Get-ChildItem -LiteralPath $sdkBin -Directory |
        Sort-Object Name -Descending |
        ForEach-Object { Join-Path $_.FullName 'x64/signtool.exe' } |
        Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
}
if (-not $SignToolPath -or -not (Test-Path -LiteralPath $SignToolPath)) { throw 'Windows SDK signtool.exe was not found.' }

foreach ($filePath in $Files) {
    if (-not (Test-Path -LiteralPath $filePath -PathType Leaf)) { throw "Signing input not found: $filePath" }
    & $SignToolPath sign /sha1 $CertificateThumbprint /fd SHA256 /tr $TimestampUrl /td SHA256 $filePath
    if ($LASTEXITCODE -ne 0) { throw "Authenticode signing failed: $filePath" }
    & $SignToolPath verify /pa /all $filePath
    if ($LASTEXITCODE -ne 0) { throw "Authenticode verification failed: $filePath" }
}

#requires -Version 7.0
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
$toolDirectory = Join-Path $repoRoot '.tools/inno-6.7.3'
$compilerPath = Join-Path $toolDirectory 'ISCC.exe'
if (Test-Path -LiteralPath $compilerPath) { Write-Output $compilerPath; return }
$downloadDirectory = Join-Path $repoRoot '.tools/downloads'
New-Item -ItemType Directory -Path $downloadDirectory -Force | Out-Null
$downloadPath = Join-Path $downloadDirectory 'innosetup-6.7.3.exe'
$expectedHash = '9c73c3bae7ed48d44112a0f48e66742c00090bdb5bef71d9d3c056c66e97b732'
if (-not (Test-Path -LiteralPath $downloadPath)) {
    Invoke-WebRequest -Uri 'https://github.com/jrsoftware/issrc/releases/download/is-6_7_3/innosetup-6.7.3.exe' -OutFile $downloadPath
}
if ((Get-FileHash -LiteralPath $downloadPath -Algorithm SHA256).Hash -ne $expectedHash) { throw 'Inno Setup installer hash mismatch.' }
$signature = Get-AuthenticodeSignature -LiteralPath $downloadPath
if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch 'Pyrsys B.V.') {
    throw 'Inno Setup installer publisher signature is not valid.'
}
# Vendor-supported portable mode disables association registration and the
# uninstaller. No system installation or shell extension registration occurs.
$arguments = @('/PORTABLE=1', '/CURRENTUSER', '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/NOICONS', ('/DIR="' + $toolDirectory + '"'))
$process = Start-Process -FilePath $downloadPath -ArgumentList $arguments -WindowStyle Hidden -Wait -PassThru
if ($process.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $compilerPath)) { throw 'Inno Setup portable extraction failed.' }
Write-Output $compilerPath

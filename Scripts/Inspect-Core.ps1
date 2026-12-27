#requires -Version 7.0
[CmdletBinding()]
param([Parameter(Mandatory)] [string] $Directory, [switch] $RequireRegionSupport)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

# Inspect PE metadata without loading or executing either DLL. Every offset is
# bounded before access, including RVAs that refer to absent virtual-only bytes.
function Read-Bytes([byte[]] $Bytes, [long] $Offset, [int] $Length) {
    if ($Offset -lt 0 -or $Length -lt 0 -or $Offset -gt $Bytes.LongLength - $Length) { throw 'Invalid PE file offset.' }
    if ($Length -eq 0) { return ,[byte[]]::new(0) }
    return ,$Bytes[[int]$Offset..([int]$Offset + $Length - 1)]
}
function Read-U16([byte[]] $Bytes, [long] $Offset) { [BitConverter]::ToUInt16((Read-Bytes $Bytes $Offset 2), 0) }
function Read-U32([byte[]] $Bytes, [long] $Offset) { [BitConverter]::ToUInt32((Read-Bytes $Bytes $Offset 4), 0) }
function Convert-Rva([byte[]] $Bytes, [uint32] $Rva, [object[]] $Sections, [uint32] $HeaderSize) {
    if ($Rva -lt $HeaderSize) { return [long]$Rva }
    foreach ($section in $Sections) {
        if ($Rva -ge $section.rva -and [long]$Rva -lt [long]$section.rva + $section.rawSize) {
            return [long]$section.rawOffset + ([long]$Rva - $section.rva)
        }
    }
    throw 'PE RVA does not refer to file-backed bytes.'
}

foreach ($dll in @(@{name='LoaderDll.dll';export='LeCreateProcess'}, @{name='LocaleEmulator.dll';export='GetFileAttributesA'})) {
    $path = Join-Path $Directory $dll.name
    $bytes = [IO.File]::ReadAllBytes($path)
    if ((Read-U16 $bytes 0) -ne 0x5a4d) { throw "Invalid DOS header: $($dll.name)" }
    $pe = [long](Read-U32 $bytes 0x3c)
    if ((Read-U32 $bytes $pe) -ne 0x4550 -or (Read-U16 $bytes ($pe + 4)) -ne 0x14c) { throw "Core must be PE32 x86: $($dll.name)" }
    $sectionCount = Read-U16 $bytes ($pe + 6)
    $optionalSize = Read-U16 $bytes ($pe + 20)
    if ($sectionCount -eq 0 -or $sectionCount -gt 96 -or $optionalSize -lt 104 -or ((Read-U16 $bytes ($pe + 22)) -band 0x2000) -eq 0) { throw "Invalid core DLL header: $($dll.name)" }
    $optional = $pe + 24
    if ((Read-U16 $bytes $optional) -ne 0x10b) { throw "Expected PE32 optional header: $($dll.name)" }
    $headerSize = Read-U32 $bytes ($optional + 60)
    $dllFlags = Read-U16 $bytes ($optional + 70)
    $sections = @(for ($index=0; $index -lt $sectionCount; $index++) {
        $offset = $optional + $optionalSize + $index * 40
        $name = [Text.Encoding]::ASCII.GetString((Read-Bytes $bytes $offset 8)).TrimEnd([char]0)
        $flags = Read-U32 $bytes ($offset + 36)
        [PSCustomObject]@{
            name=$name; rva=(Read-U32 $bytes ($offset+12)); rawSize=(Read-U32 $bytes ($offset+16)); rawOffset=(Read-U32 $bytes ($offset+20))
            writableExecutable=(($flags -band 0xa0000000L) -eq 0xa0000000L)
        }
    })
    if ((Read-U32 $bytes ($optional+92)) -lt 1) { throw "Missing core export directory: $($dll.name)" }
    $exportsRva = Read-U32 $bytes ($optional+96)
    $exportOffset = Convert-Rva $bytes $exportsRva $sections $headerSize
    $nameCount = Read-U32 $bytes ($exportOffset+24)
    if ($nameCount -gt 65536) { throw "Unbounded core export list: $($dll.name)" }
    $namesOffset = Convert-Rva $bytes (Read-U32 $bytes ($exportOffset+32)) $sections $headerSize
    $exports = @(for ($index=0; $index -lt $nameCount; $index++) {
        $nameOffset = Convert-Rva $bytes (Read-U32 $bytes ($namesOffset+4*$index)) $sections $headerSize
        $length=0
        while ($length -lt 4096 -and $nameOffset + $length -lt $bytes.LongLength -and $bytes[$nameOffset+$length] -ne 0) { $length++ }
        if ($length -eq 4096 -or $nameOffset + $length -ge $bytes.LongLength) { throw 'Unterminated core export name.' }
        [Text.Encoding]::ASCII.GetString((Read-Bytes $bytes $nameOffset $length))
    })
    if ($dll.export -cnotin $exports) { throw "Required export $($dll.export) missing from $($dll.name)." }
    if ($RequireRegionSupport -and $dll.name -eq 'LoaderDll.dll' -and 'LeGetCoreCapabilities' -cnotin $exports) { throw 'Source-built LoaderDll.dll lacks the explicit region/strict-suspend capability export.' }
    [PSCustomObject]@{
        name=$dll.name; sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant(); size=$bytes.LongLength
        architecture='x86'; exports=$exports; authenticodeStatus=(Get-AuthenticodeSignature -LiteralPath $path).Status.ToString()
        dynamicBase=(($dllFlags -band 0x40) -ne 0); nxCompatible=(($dllFlags -band 0x100) -ne 0)
        controlFlowGuard=(($dllFlags -band 0x4000) -ne 0); writableExecutableSections=@($sections | Where-Object writableExecutable | Select-Object -ExpandProperty name)
    }
}

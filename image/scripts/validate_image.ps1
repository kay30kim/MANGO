# Validates artifacts\disk.img (called by build-image.ps1 -Validate, and before -Flash): the MBR, both
# partitions against the images they were made from, the QNX6 superblock, the FAT file system down to
# EFI\BOOT\BOOTX64.EFI, and that file against the built EFI application. Writes artifacts\image.json
# (size, partitions, FAT type, EFI size and the image's SHA-256, which flash_usb.ps1 checks).
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$out = Join-Path $root 'artifacts'
$base = Join-Path $root 'bsp\images\generic-uefi'
$diskPath = Join-Path $out 'disk.img'
function Require([bool]$ok, [string]$what) { if (!$ok) { throw "validate_image: $what" } }
function Get-Sha256([IO.Stream]$stream, [int64]$start, [int64]$length) {
    $sha = [Security.Cryptography.SHA256]::Create()
    $buffer = New-Object byte[] 1048576
    [void]$stream.Seek($start, 'Begin')
    while ($length -gt 0) {
        $n = $stream.Read($buffer, 0, [int][Math]::Min($buffer.Length, $length))
        Require ($n -gt 0) 'short read'
        [void]$sha.TransformBlock($buffer, 0, $n, $null, 0)
        $length -= $n
    }
    [void]$sha.TransformFinalBlock($buffer, 0, 0)
    -join ($sha.Hash | ForEach-Object { $_.ToString('x2') })
}
function Read-At([IO.Stream]$stream, [int64]$start, [int]$length) {
    $b = New-Object byte[] $length
    [void]$stream.Seek($start, 'Begin')
    $got = 0
    while ($got -lt $length) { $n = $stream.Read($b, $got, $length - $got); if ($n -le 0) { break }; $got += $n }
    if ($got -lt $length) { $b = $b[0..($got - 1)] }
    , $b
}
function U16([byte[]]$b, [int64]$i) { [int][BitConverter]::ToUInt16($b, $i) }
function U32([byte[]]$b, [int64]$i) { [int64][BitConverter]::ToUInt32($b, $i) }

$d = [IO.File]::OpenRead($diskPath)
try {
    $size = $d.Length
    $mbr = Read-At $d 0 512
    Require ($mbr[510] -eq 0x55 -and $mbr[511] -eq 0xaa) 'MBR signature'
    $entries = @(for ($i = 0; $i -lt 4; $i++) {
            $p = 446 + 16 * $i
            if ($mbr[$p + 4]) { , @([int]$mbr[$p + 4], (512 * (U32 $mbr ($p + 8))), (512 * (U32 $mbr ($p + 12)))) }
        })
    Require ($entries.Count -eq 2 -and $entries[0][0] -eq 239 -and $entries[1][0] -eq 179) 'Unexpected partition types'
    Require ($entries[0][1] -ge 512 -and $entries[0][1] + $entries[0][2] -le $entries[1][1] -and $entries[1][1] + $entries[1][2] -le $size) 'Partition bounds'
    $names = 'part_uefi_boot.img', 'part_qnx_data.img'
    for ($k = 0; $k -lt 2; $k++) {
        $part = Join-Path $base $names[$k]
        Require ((Get-Item $part).Length -eq $entries[$k][2]) 'Partition length'
        Require ((Get-Sha256 $d $entries[$k][1] $entries[$k][2]) -eq (Get-FileHash $part -Algorithm SHA256).Hash.ToLowerInvariant()) "$($names[$k]) content"
    }
    $latin1 = [Text.Encoding]::GetEncoding(28591)
    Require ($latin1.GetString((Read-At $d $entries[1][1] 65536)).Contains($latin1.GetString([BitConverter]::GetBytes([uint32]0x68191122)))) 'QNX6 superblock'

    # The FAT partition, in memory: boot sector, FAT, root directory, cluster chains.
    $fs = Read-At $d $entries[0][1] ([int]$entries[0][2])
    $sector = U16 $fs 11; $spc = [int]$fs[13]; $reserved = U16 $fs 14; $fats = [int]$fs[16]
    $roots = U16 $fs 17; $fatsecs = U16 $fs 22; if (!$fatsecs) { $fatsecs = U32 $fs 36 }
    Require ($sector -eq 512 -and $spc -gt 0 -and $fs[510] -eq 0x55 -and $fs[511] -eq 0xaa) 'FAT BPB'
    $fat = $reserved * $sector
    $fixedroot = $fat + $fats * $fatsecs * $sector
    $data = $fixedroot + [Math]::Floor(($roots * 32 + 511) / 512) * 512
    $clusterBytes = $spc * $sector
    $clusters = [Math]::Floor(($fs.Length - $data) / $clusterBytes)
    $bits = if ($clusters -ge 65525) { 32 } elseif ($clusters -ge 4085) { 16 } else { 12 }
    Require ($bits -eq 16 -or $bits -eq 32) 'Expected FAT16/32'
    function Read-Chain([int64]$c) {
        $seen = New-Object 'Collections.Generic.HashSet[int64]'
        $ms = New-Object IO.MemoryStream
        while (2 -le $c -and $c -lt $clusters + 2) {
            Require ($seen.Add($c)) 'FAT loop'
            $ms.Write($fs, [int]($data + ($c - 2) * $clusterBytes), $clusterBytes)
            $c = if ($bits -eq 32) { (U32 $fs ($fat + 4 * $c)) -band 0xfffffff } else { U16 $fs ($fat + 2 * $c) }
        }
        Require ($c -ge $(if ($bits -eq 32) { 0xffffff8 } else { 0xfff8 })) 'Invalid FAT chain terminator'
        , $ms.ToArray()
    }
    $directory = if ($roots) { , $fs[$fixedroot..($data - 1)] } else { Read-Chain (U32 $fs 44) }
    foreach ($name in 'EFI        ', 'BOOT       ', 'BOOTX64 EFI') {
        $entry = $null
        for ($i = 0; $i + 32 -le $directory.Length; $i += 32) {
            if ($latin1.GetString($directory, $i, 11) -ceq $name) { $entry = New-Object byte[] 32; [Array]::Copy($directory, $i, $entry, 0, 32); break }
        }
        Require ($null -ne $entry) "Missing '$name'"
        $directory = Read-Chain (((U16 $entry 20) -shl 16) -bor (U16 $entry 26))
    }
    $efiBytes = [int](U32 $entry 28)
    $image = New-Object byte[] $efiBytes
    [Array]::Copy($directory, $image, $efiBytes)
    $pe = [int](U32 $image 60)
    Require ($image[0] -eq 0x4d -and $image[1] -eq 0x5a -and $latin1.GetString($image, $pe, 4) -eq "PE`0`0" -and (U16 $image ($pe + 4)) -eq 0x8664 -and (U16 $image ($pe + 24 + 68)) -eq 10) 'EFI application header'
    $built = [IO.File]::ReadAllBytes((Join-Path $base 'x86_64-generic-uefi.efi'))
    $h = [Security.Cryptography.SHA256]::Create()
    Require ($built.Length -eq $image.Length -and [Convert]::ToBase64String($h.ComputeHash($built)) -eq [Convert]::ToBase64String($h.ComputeHash($image))) 'EFI payload mismatch'
    $sha = Get-Sha256 $d 0 $size
} finally { $d.Dispose() }

$parts = ($entries | ForEach-Object { "[$($_ -join ', ')]" }) -join ', '
$indented = ($entries | ForEach-Object { "    [`n" + (($_ | ForEach-Object { "      $_" }) -join ",`n") + "`n    ]" }) -join ",`n"
$json = "{`n  `"bytes`": $size,`n  `"partitions`": [`n$indented`n  ],`n  `"fat`": $bits,`n  `"efi_bytes`": $efiBytes,`n  `"sha256`": `"$sha`"`n}`n"
[IO.File]::WriteAllText((Join-Path $out 'image.json'), $json.Replace("`n", "`r`n"))  # as Python wrote it on Windows
Write-Output "{`"bytes`": $size, `"partitions`": [$parts], `"fat`": $bits, `"efi_bytes`": $efiBytes, `"sha256`": `"$sha`"}"

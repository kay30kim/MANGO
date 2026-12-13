# Audits the packed image file system (called by build-image.ps1 -Validate): the boot commands, the files
# the target needs, the packed copies of the repository's scripts and configs, and every packed ELF's
# DT_NEEDED libraries (each must be packed too). Reads logs\ifs.txt (dumpifs listing) and unpacks the
# EFI image with the SDP's dumpifs.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$sdp = if ($env:QNX_SDP_DIR) { $env:QNX_SDP_DIR } else { Join-Path $HOME 'qnx800' }
$efi = Join-Path $root 'bsp\images\generic-uefi\x86_64-generic-uefi.efi'
$latin1 = [Text.Encoding]::GetEncoding(28591)  # one char per byte: exact byte searches on strings
function Fail([string]$what) { throw "audit_elf: $what" }

$listing = [IO.File]::ReadAllLines((Join-Path $root 'logs\ifs.txt'))
$items = [ordered]@{}
foreach ($line in $listing) {
    $m = [regex]::Match($line, '^\s*(\w+|----)\s+([\da-f]+)\s+----\s+([^ ]+)(?: -> (.*))?$')
    if ($m.Success) { $items[$m.Groups[3].Value] = $(if ($m.Groups[4].Success) { $m.Groups[4].Value } else { $null }) }
}
$files = New-Object 'Collections.Generic.HashSet[string]'
$names = New-Object 'Collections.Generic.HashSet[string]'
foreach ($p in $items.Keys) {
    if ($null -eq $items[$p] -and ($p.StartsWith('bin/') -or $p.StartsWith('sbin/') -or $p.StartsWith('lib/') -or $p.StartsWith('usr/') -or $p.StartsWith('proc/boot/'))) { [void]$files.Add($p) }
    [void]$names.Add(($p -split '[/\\]' | Where-Object { $_ })[-1])
}

$temp = Join-Path ([IO.Path]::GetTempPath()) ('audit-elf-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory $temp | Out-Null
try {
    $flat = Join-Path $temp 'unpacked.bin'
    & (Join-Path $sdp 'host\win64\x86_64\usr\bin\dumpifs.exe') -u $flat $efi | Out-Null
    if ($LASTEXITCODE -ne 0) { Fail "dumpifs exited with $LASTEXITCODE" }
    $data = [IO.File]::ReadAllBytes($flat)
} finally { Remove-Item -Recurse -Force $temp -ErrorAction SilentlyContinue }
$base = [Convert]::ToInt64(($listing[1].Trim() -split '\s+')[0], 16)
$packed = @{}  # path -> [start, length] in $data
foreach ($line in $listing) {
    $c = $line.Trim() -split '\s+'
    if ($c.Count -eq 4 -and $c[0] -match '^[0-9a-f]+$' -and $c[2] -eq '----') {
        $start = [Convert]::ToInt64($c[0], 16) - $base
        $packed[$c[3]] = @($start, [Math]::Min([Convert]::ToInt64($c[1], 16), $data.Length - $start))
    }
}
function Get-Packed([string]$path) { $r = $packed[$path]; $latin1.GetString($data, [int]$r[0], [int]$r[1]) }
function Get-Lines([string]$text) {  # bytes.splitlines(), joined
    $l = [Collections.Generic.List[string]]([regex]::Split($text, "\r\n|\r|\n"))
    if ($l[$l.Count - 1] -eq '') { $l.RemoveAt($l.Count - 1) }
    $l -join "`n"
}

$startup = Get-Packed 'proc/boot/startup-script'
foreach ($expected in 'pci_hw-AMD_x86.so', 'io-usb-otg', 'devb-umass', 'io-sock', "-d`0ure`0-d`0urndis`0", "hostname`0qnx-amd`0", 'devb-ahci', 'dhcpcd', 'mdnsd') {
    if (!$startup.Contains($expected)) { Fail ("Missing boot command " + $expected.Replace("`0", '\0')) }
}
foreach ($unwanted in 'devb-nvme', 'blk-start.sh', 'pci_hw-Intel_x86.so') { if ($startup.Contains($unwanted)) { Fail "Unexpected storage/PCI startup $unwanted" } }
foreach ($path in 'usr/sbin/qconn', 'usr/sbin/sshd', 'usr/libexec/sftp-server', 'lib/dll/devu-hcd-xhci.so', 'lib/dll/devs-ure.so', 'lib/dll/devs-urndis.so', 'usr/sbin/mdnsd',
    'usr/bin/dns-sd', 'usr/bin/awk', 'sbin/devb-ahci', 'sbin/dhcpcd-hooks/10-mdnsd', 'etc/qnx-sshd-volatile.conf', 'proc/boot/procnto-smp-instr', 'lib/dll/pci/pci_hw-AMD_x86.so.3.0') {
    if (!$packed.ContainsKey($path)) { Fail "Missing $path" }
}
foreach ($pair in @(@('usr/bin/validate_target.sh', 'scripts\validate_target.sh'), @('etc/qnx-sshd.conf', 'config\sshd_config'), @('etc/qnx-authorized-key', 'config\operator.pub'))) {
    $a = Get-Lines (Get-Packed $pair[0]); $b = Get-Lines ($latin1.GetString([IO.File]::ReadAllBytes((Join-Path $root $pair[1]))))
    if ($a -cne $b) { Fail "Packed content mismatch: $($pair[0])" }
}
$storage = Get-Packed 'proc/boot/.storage-server.sh'
foreach ($x in '/dev/umass0t179', '/dev/hd0t179', '-o sync=optional') { if (!$storage.Contains($x)) { Fail 'Unexpected USB mount script' } }

# DT_NEEDED of every packed ELF (64-bit little-endian): PT_DYNAMIC entries, names in DT_STRTAB's PT_LOAD segment.
$missing = New-Object Collections.ArrayList
$checked = 0
foreach ($line in $listing) {
    $f = $line.Trim() -split '\s+'
    if ($f.Count -ne 4 -or $f[0] -eq '----' -or !$files.Contains($f[3])) { continue }
    $o = [int]([Convert]::ToInt64($f[0], 16) - $base)
    if ($data[$o] -ne 0x7f -or $data[$o + 1] -ne 0x45 -or $data[$o + 2] -ne 0x4c -or $data[$o + 3] -ne 0x46) { continue }
    $phoff = [BitConverter]::ToUInt64($data, $o + 32)
    $ents = [BitConverter]::ToUInt16($data, $o + 54); $count = [BitConverter]::ToUInt16($data, $o + 56)
    $segments = @(for ($i = 0; $i -lt $count; $i++) {
        $h = $o + [int]$phoff + $i * $ents
        , @([BitConverter]::ToUInt32($data, $h), [BitConverter]::ToUInt64($data, $h + 8), [BitConverter]::ToUInt64($data, $h + 16), [BitConverter]::ToUInt64($data, $h + 32))  # type, offset, vaddr, filesz
    })
    $checked++
    $dynamic = $segments | Where-Object { $_[0] -eq 2 } | Select-Object -First 1
    if ($null -eq $dynamic) { continue }
    $needed = @(); $table = $null
    for ($pos = [int64]$dynamic[1]; $pos -lt [int64]$dynamic[1] + [int64]$dynamic[3]; $pos += 16) {
        $tag = [BitConverter]::ToUInt64($data, $o + [int]$pos); $value = [BitConverter]::ToUInt64($data, $o + [int]$pos + 8)
        if ($tag -eq 0) { break }
        if ($tag -eq 1) { $needed += $value } elseif ($tag -eq 5 -and $null -eq $table) { $table = $value }
    }
    if (!$needed) { continue }
    $seg = $segments | Where-Object { $_[0] -eq 1 -and $_[2] -le $table -and $table -lt $_[2] + $_[3] } | Select-Object -First 1
    foreach ($v in $needed) {
        $i = $o + [int]($seg[1] + $table - $seg[2] + $v)
        $lib = [Text.Encoding]::UTF8.GetString($data, $i, [Array]::IndexOf($data, [byte]0, $i) - $i)
        if (!$names.Contains($lib)) { [void]$missing.Add("$($f[3]) requires $lib") }
    }
}
if ($checked -lt 100) { Fail 'Incomplete ELF audit' }
Write-Output "Packed ELF files inspected: $checked"
$missing | ForEach-Object { Write-Output $_ }
if ($missing.Count) { exit 1 }

# Writes the image build file and the disk layout from the QNX x86_64 BSP (called by build-image.ps1 -Configure).
# bsp\images\generic-uefi\x86_64-generic-uefi.build   the BSP's generic UEFI build file, adapted to the AMD laptop:
#     AMD PCI module, USB stick and SATA storage, /persist, SSH with the operator key, mDNS (qnx-amd.local),
#     USB Ethernet fallback (ure, urndis), a local console, and the validation tools
# config\operator.pub, part_uefi_boot.build, part_qnx_data.build, disk.cfg
# The SSH key is $env:MEMGOV_SSH_PUBKEY, else ~\.ssh\id_ed25519.pub.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$sdp = if ($env:QNX_SDP_DIR) { $env:QNX_SDP_DIR } else { Join-Path $HOME 'qnx800' }
$lf = "`n"
function Lf([string]$text) { $text.Replace("`r`n", "`n") }
function Assert-That([bool]$ok, [string]$what) { if (!$ok) { throw "configure: $what" } }
function Count-Of([string]$s, [string]$x) { [regex]::Matches($s, [regex]::Escape($x)).Count }
function Write-Bytes([string]$path, [string]$text) { [IO.File]::WriteAllBytes($path, (New-Object Text.UTF8Encoding($false)).GetBytes($text)) }
$M = [Text.RegularExpressions.RegexOptions]::Multiline
$MS = $M -bor [Text.RegularExpressions.RegexOptions]::Singleline

$archive = @(Get-ChildItem (Join-Path $sdp 'bsp') -Filter '*JBN836.zip')
Assert-That ($archive.Count -eq 1) "expected one *JBN836.zip in $sdp\bsp"
$p = 'images/generic-uefi/x86_64-generic-uefi.build'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead($archive[0].FullName)
try {
    $entry = $zip.GetEntry($p)
    Assert-That ($null -ne $entry) "$p is not in the BSP"
    $reader = New-Object IO.StreamReader($entry.Open(), (New-Object Text.UTF8Encoding($false)))
    try { $source = Lf $reader.ReadToEnd() } finally { $reader.Dispose() }
} finally { $zip.Dispose() }

$s = $source.Replace('PCI_HW_MODULE=/lib/dll/pci/pci_hw-Intel_x86.so', 'PCI_HW_MODULE=/lib/dll/pci/pci_hw-AMD_x86.so')
# No BSP storage startup, qconn, NVMe/AHCI/IDE/SD drivers or Intel PCI module from the generic image.
$s = [regex]::Replace($s, '^.*(?:ksh /proc/boot/(?:blk-start|customize_startup).sh|Starting qconn daemon|^    qconn$|^/sbin/devb-(?:nvme|ahci|eide|sdmmc)=|^/lib/dll/pci/pci_hw-Intel).*\n', '', $M)
$s = [regex]::Replace($s, 'blk-start.sh=\{.*?^\}', '', $MS)
$storage = Lf @'
#!/bin/ksh
dev=
i=0
while [ -z "$dev" ] && [ $i -lt 12 ]; do
    for d in /dev/umass0t179 /dev/hd0t179; do
        if [ -e $d ]; then dev=$d; break; fi
    done
    if [ -z "$dev" ]; then sleep 1; fi
    i=$((i+1))
done
[ -n "$dev" ] || exit 1
mount -t qnx6 -o sync=optional $dev /persist || exit 1
if [ ! -f /persist/qnx-amd-volume ]; then umount /persist; exit 1; fi
umask 077
mkdir -p /persist/ssh /persist/reports /persist/home /persist/root
chown qnxuser:qnxuser /persist/home
slog2info > /persist/reports/boot-$(date +%Y%m%d-%H%M%S).log

'@
$s = [regex]::Replace($s, '(\.storage-server.sh = \{\n).*?^\}', [Text.RegularExpressions.MatchEvaluator] { param($m) $m.Groups[1].Value + $storage + '}' }, $MS)
$ssh = Lf @'
#!/bin/ksh
conf=/etc/qnx-sshd.conf
key=/persist/ssh/host_ed25519
if [ ! -f /persist/qnx-amd-volume ]; then
    echo "SSH: /persist unavailable, using a temporary host key for this boot"
    conf=/etc/qnx-sshd-volatile.conf
    key=/dev/shmem/ssh_host_ed25519
fi
[ -s $key ] || ssh-keygen -q -t ed25519 -N "" -f $key || exit 1
echo "SSH host key: $(ssh-keygen -l -f $key.pub)"
/usr/sbin/sshd -t -f $conf && /usr/sbin/sshd -f $conf

'@
$s = [regex]::Replace($s, '(\.ssh-server.sh=\{\n).*?^\}', [Text.RegularExpressions.MatchEvaluator] { param($m) $m.Groups[1].Value + $ssh + '}' }, $MS)
$s = $s.Replace('/home/qnxuser:/bin/sh', '/persist/home:/bin/sh')
# memgov runs as root from /data/home/root/memgov; root's files stay apart from qnxuser's home.
Assert-That ((Count-Of $s 'root:x:0:0:Superuser:/root:/bin/sh') -eq 1) 'root passwd entry'
$s = $s.Replace('root:x:0:0:Superuser:/root:/bin/sh', 'root:x:0:0:Superuser:/data/home/root:/bin/sh')
# QEMU q35 exposes its disk through AHCI. The AMD laptop target has no AHCI controller, and the NVMe driver stays out.
$umass = "    devb-umass cam pnp dos exe=all disk name=umass$lf"
Assert-That ((Count-Of $s $umass) -eq 1) 'devb-umass line'
$s = $s.Replace($umass, $umass + "    display_msg `"Starting devb-ahci ...`"$lf    devb-ahci$lf")
$s = $s.Replace('    dhcpcd -bqq', "    ksh /proc/boot/runtime.sh$lf    dhcpcd -bqq$lf    mdnsd &")
# Fixed host name: sent to the DHCP server and announced as qnx-amd.local over mDNS.
$s = $s.Replace('    display_msg "Starting networking ..."', "    hostname qnx-amd$lf    display_msg `"Starting networking ...`"")
Assert-That ((Count-Of $s 'hostname qnx-amd') -eq 1 -and (Count-Of $s 'mdnsd &') -eq 1) 'host name and mdnsd'
$dhcpcd = @([IO.File]::ReadAllLines((Join-Path $sdp 'target\qnx\etc\dhcpcd.conf')) | Where-Object { $_.Trim() -and !$_.TrimStart().StartsWith('#') })
Assert-That (!($dhcpcd | Where-Object { $_.Contains('{') -or $_.Contains('}') })) 'braces in dhcpcd.conf'
$s = $s.Replace('/etc/dhcpcd.conf=${QNX_TARGET}/etc/dhcpcd.conf' + $lf, "/etc/dhcpcd.conf={$lf" + (($dhcpcd + 'hostname') -join $lf) + "$lf}$lf")
Assert-That ($s.Contains("${lf}hostname$lf}")) 'dhcpcd.conf block'
$s = $s.Replace('    reopen /dev/ser1', (Lf @'
    devc-con -n 1
    ksh -c "waitfor /dev/con1 2 && on -t /dev/con1 /bin/ksh" &
    reopen /dev/ser1
'@))
$s = $s.Replace('chown qnxuser:qnxuser /persist/home', 'chown qnxuser:qnxuser /persist/home /persist/reports')
$s = $s.Replace("$lf/sbin/dhcpcd-run-hooks=", "$lf[perms=0555] /sbin/dhcpcd-run-hooks=")
# USB Ethernet fallback: Realtek RTL8152/8153/8156 adapters (ure) and phone USB tethering (urndis; NCM/ECM uses cdce).
$usb = '^(    io-sock .*-m usb .*-d smsc)[ \t]*$'
Assert-That ([regex]::Matches($s, $usb, $M).Count -eq 1) 'io-sock USB line'
$s = [regex]::Replace($s, $usb, '$1 -d ure -d urndis', $M)
$s = $s.Replace("/lib/dll/devs-smsc.so=devs-smsc.so$lf", "/lib/dll/devs-smsc.so=devs-smsc.so$lf/lib/dll/devs-ure.so=devs-ure.so$lf/lib/dll/devs-urndis.so=devs-urndis.so$lf")
Assert-That ($s.Contains('devs-ure.so=devs-ure.so')) 'devs-ure'
$s += $lf + (Lf @'
/sbin/devc-con=devc-con
/usr/lib/libunwind-nto.so=libunwind-nto.so
/usr/lib/libunwind-x86_64.so=libunwind-x86_64.so
/usr/lib/libunwind.so=libunwind.so
/usr/lib/liblzma.so=liblzma.so
[type=dir] /persist
[type=link] /data/home/root=/persist/root
[type=link] /data/home/qnxuser=/persist/home
/usr/bin/awk=awk
/sbin/devb-ahci=devb-ahci
[type=dir] /runtime
[type=link] /var/run=/runtime/run
[type=link] /var/db=/runtime/db
[perms=0555] runtime.sh={
#!/bin/ksh
devf-ram -i 9,0 -s0,16m
waitfor /dev/fs9p0 || exit 1
flashctl -p /dev/fs9p0 -e -f -n /runtime -m || exit 1
mkdir -p /runtime/run/mdnsd /runtime/db
}

/usr/sbin/mdnsd=mdnsd
/usr/bin/dns-sd=dns-sd
/usr/lib/libdns_sd.so.1=libdns_sd.so.1
[perms=0444] /sbin/dhcpcd-hooks/10-mdnsd={
# Runs before 20-resolv.conf. On a new IPv4 lease: show the address on the local
# console, restart mdnsd and publish qnx-amd.local plus the SSH service. This mdnsd
# build does not advertise the host name by itself, so dns-sd -P registers it.
case "$reason" in
BOUND|REBOOT|STATIC)
    echo "qnx-amd: $interface $new_ip_address  (ssh qnx-amd)" 2>/dev/null >/dev/con1
    /bin/slay -f -Q dns-sd >/dev/null 2>&1
    /bin/slay -f -Q mdnsd >/dev/null 2>&1
    /usr/sbin/mdnsd </dev/null >/dev/null 2>&1 &
    (sleep 2; exec /usr/bin/dns-sd -P qnx-amd _ssh._tcp local 22 qnx-amd.local "$new_ip_address") </dev/null >/dev/null 2>&1 & ;;
esac
}

[perms=0444 uid=0 gid=0] /etc/qnx-authorized-key=../../../config/operator.pub
[perms=0444 uid=0 gid=0] /etc/qnx-sshd.conf=../../../config/sshd_config
[perms=0555] /usr/bin/smoke_test=../../../artifacts/smoke_test
[perms=0555] /usr/bin/validate_target.sh=../../../scripts/validate_target.sh
'@) + $lf

$keyFile = if ($env:MEMGOV_SSH_PUBKEY) { $env:MEMGOV_SSH_PUBKEY } else { Join-Path $HOME '.ssh\id_ed25519.pub' }
$key = @([IO.File]::ReadAllText($keyFile).Split([char[]]" `t`r`n", [StringSplitOptions]::RemoveEmptyEntries))
Assert-That ($key.Count -ge 2 -and $key[0] -eq 'ssh-ed25519') "$keyFile is not an ed25519 public key"
Write-Bytes (Join-Path $root 'config\operator.pub') ($key[0] + ' ' + $key[1] + "`r`n")
# Same SSH policy with a RAM host key, used only when /persist does not mount.
$sshdConf = Lf ([IO.File]::ReadAllText((Join-Path $root 'config\sshd_config')))
Assert-That ($sshdConf.Contains("HostKey /persist/ssh/host_ed25519$lf") -and !$sshdConf.Contains('{') -and !$sshdConf.Contains('}')) 'config\sshd_config'
$s += "[perms=0444 uid=0 gid=0] /etc/qnx-sshd-volatile.conf={$lf" + $sshdConf.Replace('HostKey /persist/ssh/host_ed25519', 'HostKey /dev/shmem/ssh_host_ed25519') + "}$lf"
Write-Bytes (Join-Path $root ('bsp\' + $p.Replace('/', '\'))) $s

Write-Bytes (Join-Path $root 'config\part_uefi_boot.build') "[num_sectors=131072 sec_per_clus=1]${lf}EFI/BOOT/BOOTX64.EFI=x86_64-generic-uefi.efi$lf"
Write-Bytes (Join-Path $root 'config\part_qnx_data.build') "[num_sectors=819200]$lf[blksize=4096]$lf/qnx-amd-volume={${lf}QNX AMD bring-up USB$lf}$lf"
Write-Bytes (Join-Path $root 'config\disk.cfg') ((@('[heads=64]', '[sectors_per_track=32]', '[sector_size=512]', '[start_at_cylinder=1]', '[cylinders=465]',
            '[partition=1 type=239] "part_uefi_boot.img"', '[partition=2 type=179] "part_qnx_data.img"') -join $lf) + $lf)
Write-Output "Configured $p and config\ (operator key $($key[1].Substring(0, 12))...)"

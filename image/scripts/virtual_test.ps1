# Boots artifacts\disk.img in QEMU and checks the image as a target (build-image.ps1 -Virtual). The guest
# runs on a private copy of the image (scripts\qemu-target.ps1, attached as a SATA disk so /persist mounts),
# so artifacts\disk.img is never modified; its SSH host key is accepted only if it matches the console.
# Checks: the console's QNX banner; qnxuser and root key logins; a program copied with scp and run;
# root's home on /persist (/dev/hd0t179); awk and pidin; the packed smoke test; validate_target.sh
# against the QEMU gateway, which writes a report into /persist/reports.
#   image\scripts\virtual_test.ps1 [-TestMemoryMiB 2048] [-TestIdentityFile <private key>] [-Keep]
param([int]$TestMemoryMiB = 2048, [string]$TestIdentityFile = '', [switch]$Keep)
$ErrorActionPreference = 'Stop'
$image = Split-Path $PSScriptRoot -Parent
. (Join-Path (Split-Path $image -Parent) 'scripts\qemu-target.ps1') -MemoryMiB $TestMemoryMiB -IdentityFile $TestIdentityFile -ImageRepo $image

$results = [ordered]@{}
function Check([string]$name, [bool]$ok, [string]$detail) {
    $results[$name] = $ok
    Write-Host ("{0,-6} {1}{2}" -f $(if ($ok) { 'ok' } else { 'FAIL' }), $name, $(if ($detail) { ": $detail" }))
}

$t = Start-QemuTarget -Name ('image-test-' + (Get-Date -Format 'yyyyMMdd-HHmmss')) -MemoryMiB $TestMemoryMiB -IdentityFile $TestIdentityFile -ImageRepo $image
Write-Host "QEMU $($t.qemu_version): SSH on 127.0.0.1:$($t.port), state in $($t.dir)"
try {
    $w = Wait-QemuTarget $t
    Write-Host "console host key after $($w.console_s) s, root SSH after $($w.ssh_s) s"
    Check 'boot' ((Get-Content -Raw $t.serial_log) -match 'Welcome to QNX') $w.uname

    $r = Invoke-QemuTarget $t 'qnxuser' 'echo SSH_LOGIN_OK; id; hostname'
    Check 'qnxuser login' ($r.out -match 'SSH_LOGIN_OK') ($r.out -replace "`n", '; ')
    $ErrorActionPreference = 'Continue'
    & scp -F $t.ssh_config -q (Join-Path $image 'artifacts\smoke_test') "qnxuser@$($t.alias):/tmp/copied_test" 2>&1 | Out-Null
    $copied = $LASTEXITCODE -eq 0
    $ErrorActionPreference = 'Stop'
    $r = Invoke-QemuTarget $t 'qnxuser' 'chmod +x /tmp/copied_test && /tmp/copied_test; echo RUN_RC=$?'
    Check 'scp and run' ($copied -and $r.out -match 'RUN_RC=0') ($r.out -replace "`n", '; ')

    # no double quotes in remote commands: Windows PowerShell 5.1 does not escape them for ssh.exe
    $r = Invoke-QemuTarget $t 'root' ('echo ROOT_LOGIN_OK; echo HOME=$HOME; mkdir -p /data/home/root/memgov && echo DATA_OK; df /persist; ' +
        'echo | awk -v ok=AWK_OK ''{print ok}''; pidin -F ''%a %N'' | awk -v ok=PIDIN_OK ''$2 ~ /^sshd$/ {print ok, $1}''')
    foreach ($x in 'ROOT_LOGIN_OK', 'HOME=/data/home/root', 'DATA_OK', '/dev/hd0t179', 'AWK_OK', 'PIDIN_OK') { Check "root: $x" ($r.out.Contains($x)) '' }

    $r = Invoke-QemuTarget $t 'root' '/usr/bin/smoke_test' 120
    Check 'smoke test' ($r.code -eq 0 -and $r.out -match 'FIFO: ok') ($r.out -replace "`n", '; ')
    $r = Invoke-QemuTarget $t 'root' 'validate_target.sh 10.0.2.2; echo VALIDATION_STATUS=$?; grep -E ''FAILED|unavailable'' /persist/reports/validation*.txt' 300
    $failed = ($r.out -split "`n" | Where-Object { $_ -match 'FAILED \(|reports unavailable' }) -join '; '
    Check 'validate_target.sh' ($r.out -match 'VALIDATION_STATUS=0') $failed
} finally {
    if ($Keep) { Write-Host "guest left running: scripts\qemu-target.ps1 stop -Name $($t.name) -RemoveDisk" } else { Stop-QemuTarget $t -RemoveDisk }
}
$bad = @($results.Keys | Where-Object { !$results[$_] })
Write-Host $(if ($bad) { "RESULT FAILED: $($bad -join ', ') (console: $($t.serial_log))" } else { "RESULT OK: $($results.Count) checks" })
if ($bad) { exit 1 }

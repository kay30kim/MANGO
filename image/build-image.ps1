# Builds the bootable QNX 8.0 image for the AMD laptop from the x86_64 BSP (see README.md).
#   -Inspect    host hardware and disks, a qcc smoke compile (the default)
#   -Configure  the image build file and disk layout (scripts\configure.ps1)
#   -Build      the BSP, the IFS/EFI loader, both partitions and artifacts\disk.img
#   -Validate   the packed files and ELF dependencies (scripts\audit_elf.ps1), the disk layout (scripts\validate_image.ps1)
#   -Virtual    boot the image in QEMU and check it over SSH (scripts\virtual_test.ps1)
#   -Flash -DiskNumber <n>   validate, then write and read back a removable USB disk
param([switch]$Inspect,[switch]$Configure,[switch]$Build,[switch]$Validate,[switch]$Virtual,[switch]$Flash,[switch]$All,[int]$DiskNumber=-1)
$ErrorActionPreference='Stop'
# SDP location: $env:QNX_SDP_DIR, else %USERPROFILE%\qnx800 (the QNX Software Center default)
$Sdp = if ($env:QNX_SDP_DIR) { $env:QNX_SDP_DIR } else { Join-Path $env:USERPROFILE 'qnx800' }
$env:QNX_SDP_DIR = $Sdp
Push-Location $PSScriptRoot
try {
    $stamp=Get-Date -Format yyyyMMdd-HHmmss
    New-Item -ItemType Directory -Force logs,artifacts,bsp | Out-Null
    Start-Transcript -Path "logs/setup-$stamp.txt" | Out-Null
    function Checked([scriptblock]$Command) {
        & $Command
        if ($LASTEXITCODE -ne 0) { throw "Exit $LASTEXITCODE from $Command" }
    }
    if (!$PSBoundParameters.Count) { $Inspect=$true }
    if ($Inspect -or $All) {
        & ./scripts/inspect_target_hardware.ps1 -OutputPath "logs/host-$stamp.json"
        Get-Disk | Format-Table Number,FriendlyName,BusType,Size,IsBoot,IsSystem
        Checked { cmd /d /c 'call "%QNX_SDP_DIR%\qnxsdp-env.bat" >nul && qcc -Vgcc_ntox86_64 tests/minimal.c -o artifacts/minimal && ntox86_64-readelf -h artifacts/minimal' }
    }
    if ($Configure -or $All -or $Build) {
        $archive=Join-Path $Sdp 'bsp/BSP_x86_64_be-800_SVN1032634_JBN836.zip'
        if (!(Test-Path $archive)) { throw "Install com.qnx.qnx800.bsp.hw.x86_64/0.5.0.00836T202610301504L into qnx800 with QNX Software Center" }
        if ((Get-FileHash $archive).Hash -ne 'EEDA94056565F2ADE76CB67D2F1EFEA96F32A68E0F3555D20B2A5E37A3B1C12F') { throw 'Unexpected BSP archive digest' }
        if (!(Test-Path bsp/Makefile)) { Checked { & (Join-Path $env:SystemRoot 'System32\tar.exe') -xf $archive -C bsp } }
        & ./scripts/configure.ps1
    }
    if ($Build -or $All) {
        Checked { cmd /d /c 'call "%QNX_SDP_DIR%\qnxsdp-env.bat" >nul && qcc -Vgcc_ntox86_64 -std=gnu11 -O2 -Wall -Wextra tests/smoke_test.c -o artifacts/smoke_test && make -C bsp install' }
        Checked { cmd /d /c scripts\image.cmd }
    }
    if ($Validate -or $All -or $Flash) { Checked { & ./scripts/audit_elf.ps1 }; & ./scripts/validate_image.ps1 }
    if ($Virtual) { Checked { & ./scripts/virtual_test.ps1 } }
    if ($Flash) {
        if ($DiskNumber -lt 0) { throw 'Identify the removable disk and specify -DiskNumber.' }
        & ./scripts/flash_usb.ps1 -DiskNumber $DiskNumber
    }
} finally { Stop-Transcript -ErrorAction SilentlyContinue | Out-Null; Pop-Location }

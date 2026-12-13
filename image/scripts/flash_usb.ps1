param([Parameter(Mandatory)][int]$DiskNumber,[string]$Confirmation)
$ErrorActionPreference = 'Stop'
function Candidate {
    $disk = Get-Disk -Number $DiskNumber
    $parts = @(Get-Partition -DiskNumber $DiskNumber -ErrorAction SilentlyContinue)
    $device = Get-CimInstance Win32_DiskDrive -Filter "Index=$DiskNumber"
    if ($disk.BusType -ne 'USB' -or $disk.IsBoot -or $disk.IsSystem -or $disk.IsReadOnly -or
        $disk.IsOffline -or $disk.IsClustered -or $disk.LogicalSectorSize -ne 512 -or
        !$disk.SerialNumber.Trim() -or !$disk.UniqueId -or !$device -or
        $device.Capabilities -notcontains 7 -or ($parts | Where-Object { $_.IsBoot -or $_.IsSystem })) {
        throw 'Destination must be an online, writable, uniquely identified removable USB disk with 512-byte sectors.'
    }
    $disk
}
$d = Candidate
$d | Format-List Number,Manufacturer,Model,FriendlyName,SerialNumber,UniqueId,Size,BusType,IsBoot,IsSystem
Get-Partition -DiskNumber $DiskNumber -ErrorAction SilentlyContinue | Format-Table DiskNumber,PartitionNumber,DriveLetter,Size,Type
$image = (Resolve-Path "$PSScriptRoot/../artifacts/disk.img").Path
$record = Get-Content "$PSScriptRoot/../artifacts/image.json" -Raw | ConvertFrom-Json
if ((Get-FileHash $image).Hash -ne $record.sha256 -or $d.Size -lt (Get-Item $image).Length) { throw 'Image checksum or capacity check failed.' }
$phrase = "ERASE USB $DiskNumber $($d.SerialNumber.Trim())"
if (!$Confirmation) { $Confirmation=Read-Host "All existing partitions on this USB will be overwritten. Type $phrase" }
if ($Confirmation -cne $phrase) { throw 'Cancelled' }
$again = Candidate
if ($again.UniqueId -ne $d.UniqueId -or $again.Size -ne $d.Size -or $again.SerialNumber -ne $d.SerialNumber) { throw 'Destination changed' }
# The PnP device interface path stays bound to the selected device across disk-number reuse.
$path = $again.Path
if (!$path.StartsWith('\\?\')) { throw 'Storage provider did not return a device interface path' }
$volumes = @(foreach ($part in @(Get-Partition -DiskNumber $DiskNumber -ErrorAction Stop)) {
    $paths = @($part.AccessPaths | Where-Object { $_ -and $_.StartsWith('\\?\Volume{') })
    if (!$paths.Count -and $part.DriveLetter) { throw 'Mounted partition has no identifiable volume path' }
    foreach ($v in $paths) { $v.TrimEnd('\') }
})
# The writer (usb_writer.cpp, built here with MinGW-w64 g++) re-checks on the handle it writes that the
# device is removable USB storage with this disk number, that every volume lies on it, then locks and
# dismounts them, writes, flushes, reads the image back and compares the SHA-256.
$source = Join-Path $PSScriptRoot 'usb_writer.cpp'
$writer = Join-Path $PSScriptRoot '..\artifacts\usb-writer.exe'
if (!(Test-Path $writer) -or (Get-Item $writer).LastWriteTime -lt (Get-Item $source).LastWriteTime) {
    $choco = 'C:\ProgramData\mingw64\mingw64\bin'
    if (!(Get-Command g++ -ErrorAction SilentlyContinue) -and (Test-Path "$choco\g++.exe")) { $env:Path = "$choco;$env:Path" }
    & g++ -std=c++17 -O2 -Wall -Wextra -Werror -municode -static $source -o $writer -lbcrypt
    if ($LASTEXITCODE) { throw 'Cannot build the USB writer (needs MinGW-w64 g++).' }
}
& $writer $image $record.sha256 $path $DiskNumber @volumes | Out-Host
if ($LASTEXITCODE) { throw 'USB write or readback failed. Do not boot this medium.' }



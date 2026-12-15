# Builds and installs the QNX programs (and, without -Standalone, the host programs and the studio).
#   scripts\deploy.ps1 [-HostAddress <host-or-name>] [-NoBuild] [-Arch x86_64|aarch64le] [-Standalone]
# -Standalone installs MANGO to /data/home/root/mango or a named local target's directory.
# Without -Standalone, install the separate demo/test payload below.
# root:    /data/home/root/memgov   memgov, memgovctl, memgov-guard, memgov-agent, memgov-supervisor, the tests, configs
#          /data/home/root/memgov/kb   the target's knowledge base (created empty, never overwritten here)
# qnxuser: ~/memgov-demo            the workloads, installed under their use-case names:
#   cluster, nav-cache                          (their own programs)
#   media-indexer, ota-update                   (copies of mem-hog)
#   camera-pipeline, voice-assistant, hmi-app, telemetry-logger, browser, map-updater, plugin-host, ipc-broker
#                                               (copies of memload; the pattern comes from the arguments)
param([string]$HostAddress = '', [switch]$NoBuild, [ValidateSet('x86_64', 'aarch64le')][string]$Arch = 'x86_64', [switch]$Standalone)

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'vm-common.ps1')
$HostAddress = Resolve-VmAddress $Root $HostAddress

if (-not $NoBuild) {
    Write-Host '== Build (qcc for QNX 8.0, MinGW-w64 + CMake for the host programs and the studio)' -ForegroundColor Cyan
    $buildArgs = @('-Arch', $Arch)
    if ($Standalone) { $buildArgs += '-Standalone' }
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build-qnx.ps1') @buildArgs | Select-Object -Last 1
    if ($LASTEXITCODE -ne 0) { throw 'QNX build failed' }
    if (-not $Standalone) {
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build-host.ps1') -NoTest | Select-Object -Last 1
        if ($LASTEXITCODE -ne 0) { throw 'host build failed' }
    }
}

Write-Host "== Deploy to $HostAddress" -ForegroundColor Cyan
if ($Standalone) {
    $bundle = Join-Path $Root ".build/standalone-$Arch/mango"
    $programs = @('mango', 'memgov-session', 'memgov', 'memgovctl', 'memgov-identify', 'memgov-guard', 'memgov-agent', 'memgov-supervisor', 'memory_workload')
    $configs = @('memgov-standalone.conf', 'memgov-supervisor.conf')
    $assets = @('web/index.html')
    foreach ($name in ($programs + $configs + $assets)) {
        if (-not (Test-Path -LiteralPath (Join-Path $bundle $name) -PathType Leaf)) {
            throw "Missing bundle file: $bundle/$name. Run build-qnx.ps1 -Standalone -Arch $Arch."
        }
    }
    $dir = '/data/home/root/mango'
    # A local standalone profile binds the SSH endpoint and install directory together.
    # Ignore a leftover QEMU -F file only when this specific target has a profile.
    $localConfig = Join-Path $Root 'qnx.local.json'
    if (Test-Path -LiteralPath $localConfig -PathType Leaf) {
        $targets = (Get-Content -LiteralPath $localConfig -Raw | ConvertFrom-Json).StandaloneTargets
        if ($null -ne $targets -and $null -ne $targets.PSObject.Properties[$HostAddress]) {
            $target = $targets.PSObject.Properties[$HostAddress].Value
            $remoteHost = [string]$target.HostName
            $port = [string]$target.Port
            $dir = [string]$target.Directory
            # The directory is interpolated directly into both shell and scp commands.
            if ($remoteHost -notmatch '\A[A-Za-z0-9][A-Za-z0-9.-]*\z' -or
                $port -notmatch '\A[1-9][0-9]{0,4}\z' -or [int]$port -gt 65535 -or
                $dir -notmatch '\A(?:/[A-Za-z0-9_][A-Za-z0-9_.-]*)+\z') {
                throw "Invalid standalone target '$HostAddress' in qnx.local.json. Check HostName, Port and Directory."
            }
            $script:Ssh = @('-o', "HostName=$remoteHost", '-o', "Port=$port", '-o', 'StrictHostKeyChecking=yes') + $script:BaseSsh
            Write-Host "Standalone directory: $dir"
        }
    }
    $prepare = 'set -e; if test -e /dev/memgov || test -e /dev/name/local/memgov-run; then ' +
        'echo Stop the existing memgov runtime before deploying.; exit 1; fi; ' +
        "mkdir -p $dir/web; chmod 700 $dir"
    $result = Invoke-Vm $HostAddress 'root' $prepare
    if ($LASTEXITCODE -ne 0) { throw "Cannot prepare standalone deployment: $result" }
    Copy-ToVm $HostAddress 'root' @($programs | ForEach-Object { Join-Path $bundle $_ }) "$dir/"
    Copy-ToVm $HostAddress 'root' @($assets | ForEach-Object { Join-Path $bundle $_ }) "$dir/web/"
    foreach ($name in $configs) {
        Copy-ToVm $HostAddress 'root' @((Join-Path $bundle $name)) "$dir/$name.dist"
    }
    # Keep the target's settings and runtime data; ship new defaults separately.
    $install = "set -e; cd $dir; chmod 755 " + ($programs -join ' ') + '; for f in ' + ($configs -join ' ') +
        '; do if ! test -e $f; then cp $f.dist $f; fi; done'
    $result = Invoke-Vm $HostAddress 'root' $install
    if ($LASTEXITCODE -ne 0) { throw "Installing standalone runtime failed: $result" }
    Write-Host "MANGO installed in $dir"
    Write-Host "On QNX as root, run: cd $dir && ./mango"
    return
}
$qnx = Join-Path $Root $(if ($Arch -eq 'x86_64') { '.build\qnx' } else { ".build\qnx-$Arch" })
$dir = '/data/home/root/memgov'
$rootPrograms = @('memgov', 'memgovctl', 'memgov-identify', 'memgov-guard', 'memgov_policy_test', 'memgov-agent', 'memgov-supervisor', 'memgov_rules_test', 'memgov_agent_test')
$rootFiles = @($rootPrograms | ForEach-Object { Join-Path $qnx $_ }) +
    @('memgov-cockpit.conf', 'memgov-battery.conf', 'memgov-static.conf', 'memgov-elastic.conf', 'memgov-learned.conf', 'memgov-sdv.conf', 'memgov-cockpit-live.conf', 'memgov-multi.conf' |
      ForEach-Object { Join-Path $Root "config\$_" })
$supervisorConfig = Join-Path $Root 'config/memgov-supervisor.conf'
foreach ($file in $rootFiles + @($supervisorConfig)) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing demo file: $file" }
}
$prepare = 'set -e; if test -e /dev/memgov || test -e /dev/name/local/memgov-run; then ' +
    'echo Stop the existing memgov runtime before deploying.; exit 1; fi; ' +
    "mkdir -p $dir/kb; chmod 700 $dir $dir/kb"
$result = Invoke-Vm $HostAddress 'root' $prepare
if ($LASTEXITCODE -ne 0) { throw "Cannot prepare demo deployment: $result" }
Copy-ToVm $HostAddress 'root' $rootFiles "$dir/"
Copy-ToVm $HostAddress 'root' @($supervisorConfig) "$dir/memgov-supervisor.conf.dist"
$install = "set -e; cd $dir; chmod 755 " + ($rootPrograms -join ' ') +
    '; if ! test -e memgov-supervisor.conf; then cp memgov-supervisor.conf.dist memgov-supervisor.conf; fi'
$result = Invoke-Vm $HostAddress 'root' $install
if ($LASTEXITCODE -ne 0) { throw "Installing demo runtime failed: $result" }
Invoke-Vm $HostAddress 'qnxuser' 'mkdir -p memgov-demo' | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'Cannot prepare workload directory' }
# Deterministic 8 MiB + 37 byte fixture, with a partial final chunk.
$imagePath = Join-Path $qnx 'ota-fixture.bin'
$block = New-Object byte[] 65536
for ($i = 0; $i -lt $block.Length; $i++) { $block[$i] = $i -band 255 }
$file = [IO.File]::Create($imagePath)
try {
    for ($i = 0; $i -lt 128; $i++) { $file.Write($block, 0, $block.Length) }
    $file.Write($block, 0, 37)
} finally { $file.Dispose() }
Copy-ToVm $HostAddress 'qnxuser' @((Join-Path $qnx 'cluster'), (Join-Path $qnx 'nav-cache'), (Join-Path $qnx 'mem-hog'), (Join-Path $qnx 'memload'), (Join-Path $qnx 'ota-verify'),
    (Join-Path $qnx 'tile-service'), $imagePath, (Join-Path $Root 'scripts\target\burst-scenario.sh')) 'memgov-demo/'
# The delivery-van cockpit workloads (src/sdv, docs/sdv-experiment.md)
Copy-ToVm $HostAddress 'qnxuser' @((Join-Path $qnx 'surround-view'), (Join-Path $qnx 'nav-maps'), (Join-Path $qnx 'assistant'), (Join-Path $qnx 'fleet-sync'),
    (Join-Path $qnx 'ota-agent'), (Join-Path $Root 'scripts\target\sdv-drive.sh')) 'memgov-demo/'
$install = 'set -e; cd memgov-demo; chmod 755 cluster nav-cache memload mem-hog ota-verify tile-service surround-view nav-maps assistant fleet-sync ota-agent; chmod 644 ota-fixture.bin; ' +
    'link_as() { if ! test $1 -ef $2; then ln -f $1 $2; fi; }; ' +
    'for n in ota-whole ota-stream ota-adaptive; do link_as ota-verify $n; done; for n in media-indexer ota-update; do link_as mem-hog $n; done; for n in map-tiles media-thumbs; do link_as tile-service $n; done; ' +
    'for n in camera-pipeline voice-assistant hmi-app telemetry-logger browser map-updater plugin-host ipc-broker soc-carveout; do link_as memload $n; done; ls'
$listing = Invoke-Vm $HostAddress 'qnxuser' $install
if ($LASTEXITCODE -ne 0) { throw "Installing workloads failed: $listing" }
Write-Host ("installed workloads: " + (($listing -split "`n") -join ' '))
# The manual cache lab (docs/manual-demo.md): cache applications that report their health
if (Test-Path (Join-Path $qnx 'memory_workload')) {
    Invoke-Vm $HostAddress 'qnxuser' 'mkdir -p memgov-lab' | Out-Null
    Copy-ToVm $HostAddress 'qnxuser' @((Join-Path $qnx 'memory_workload'), (Join-Path $qnx 'memload'), (Join-Path $Root 'scripts\target\manual-lab.sh')) 'memgov-lab/'
    $lab = Invoke-Vm $HostAddress 'qnxuser' ('set -e; cd memgov-lab; chmod 755 memory_workload memload manual-lab.sh; ' +
        'for n in safety-ui nav-cache media-cache; do if ! test memory_workload -ef $n; then ln -f memory_workload $n; fi; done; ' +
        'if ! test memload -ef pressure-load; then ln -f memload pressure-load; fi; ls')
    if ($LASTEXITCODE -ne 0) { throw "Installing the manual lab failed: $lab" }
    Write-Host ("installed manual lab: " + (($lab -split "`n") -join ' '))
}

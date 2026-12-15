# Exercise the deployment boundary without a real target, SDK, or network.
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$fixture = Join-Path ([IO.Path]::GetTempPath()) ('memgov-deploy-' + [guid]::NewGuid().ToString('N'))
$programs = @('mango', 'memgov-session', 'memgov', 'memgovctl', 'memgov-identify', 'memgov-guard', 'memgov-agent', 'memgov-supervisor', 'memory_workload')
$configs = @('memgov-standalone.conf', 'memgov-supervisor.conf')
$calls = New-Object System.Collections.ArrayList
$sshCalls = 0
$sshFailAt = 0
$scpExit = 0

function Assert($Condition, [string]$Message) { if (-not $Condition) { throw $Message } }
function ssh {
    [void]$calls.Add(@('ssh') + $args)
    $script:sshCalls++
    $global:LASTEXITCODE = if ($sshCalls -eq $sshFailAt) { 1 } else { 0 }
    if ($LASTEXITCODE) { 'simulated remote refusal' }
}
function scp {
    [void]$calls.Add(@('scp') + $args)
    $global:LASTEXITCODE = $scpExit
}
function powershell { throw 'Unexpected build: -NoBuild must not run a compiler.' }

try {
    $scripts = New-Item -ItemType Directory -Path (Join-Path $fixture 'scripts')
    Copy-Item (Join-Path $repo 'scripts/deploy.ps1'), (Join-Path $repo 'scripts/vm-common.ps1') $scripts.FullName
    foreach ($arch in @('x86_64', 'aarch64le')) {
        $bundle = New-Item -ItemType Directory -Path (Join-Path $fixture ".build/standalone-$arch/mango") -Force
        foreach ($name in ($programs + $configs)) { Set-Content -LiteralPath (Join-Path $bundle.FullName $name) -Value "fixture $arch" }
        $web = New-Item -ItemType Directory -Path (Join-Path $bundle.FullName 'web')
        foreach ($name in @('index.html')) { Set-Content -LiteralPath (Join-Path $web.FullName $name) -Value 'screen fixture' }
        # An unrelated/stale bundle file must not be shipped.
        Set-Content -LiteralPath (Join-Path $bundle.FullName 'unrelated.exe') -Value 'not runtime'
        $calls.Clear()
        & (Join-Path $scripts.FullName 'deploy.ps1') -Standalone -NoBuild -Arch $arch -HostAddress test-target
        $transfers = @($calls | Where-Object { $_[0] -eq 'scp' })
        Assert ($transfers.Count -eq 4) 'Expected programs, shared screen assets and two default-config transfers.'
        Assert ($transfers[1][-1] -eq 'root@test-target:/data/home/root/mango/web/') 'Wrong screen destination.'
        foreach ($name in @('index.html')) {
            Assert ($transfers[1] -contains (Join-Path $web.FullName $name)) "Missing screen file: $name"
        }
        Assert ($transfers[0][-1] -eq 'root@test-target:/data/home/root/mango/') 'Wrong runtime destination.'
        foreach ($name in $programs) {
            Assert ($transfers[0] -contains (Join-Path $bundle.FullName $name)) "Missing $arch program: $name"
        }
        Assert (-not (($transfers | ForEach-Object { $_ }) -match 'unrelated.exe|qnxuser|ota-fixture')) 'Standalone shipped non-runtime files.'
        foreach ($name in $configs) {
            Assert (@($transfers | Where-Object { $_[-1] -eq "root@test-target:/data/home/root/mango/$name.dist" }).Count -eq 1) 'Default config could overwrite target settings.'
        }
        Assert ($calls[0][0] -eq 'ssh' -and $calls[-1][0] -eq 'ssh') 'Deployment must prepare before copying and check installation afterward.'
    }
    Write-Output 'PASS: both architectures deploy only the C runtime and separate default configs.'

    $config = Join-Path $fixture 'qnx.local.json'
    $profileJson = '{"Host":"127.0.0.1","StandaloneTargets":{"demo-board":{"HostName":"192.0.2.8","Port":2222,"Directory":"/persist/root/demo-app"}}}'
    Set-Content -LiteralPath $config -Value $profileJson -Encoding ASCII
    $originalConfig = $env:MEMGOV_SSH_CONFIG
    try {
        $env:MEMGOV_SSH_CONFIG = Join-Path $fixture 'previous-vm-config'
        $calls.Clear()
        & (Join-Path $scripts.FullName 'deploy.ps1') -Standalone -NoBuild -HostAddress demo-board
        Assert ($calls.Count -eq 6) 'Expected two SSH commands and four SCP transfers.'
        foreach ($call in $calls) {
            Assert (($call -contains 'HostName=192.0.2.8') -and ($call -contains 'Port=2222')) 'Profile endpoint missing.'
            Assert (($call -contains 'StrictHostKeyChecking=yes') -and ($call -notcontains '-F')) 'Unexpected SSH configuration.'
            Assert ($call[-1] -like '*/persist/root/demo-app*') 'Wrong profile directory.'
            Assert ($call[-1] -notlike '*/data/home/root/mango*') 'Default directory leaked into profile.'
        }
        Assert ($calls[1][-1] -eq 'root@demo-board:/persist/root/demo-app/') 'Wrong program destination.'
        Assert ($calls[2][-1] -eq 'root@demo-board:/persist/root/demo-app/web/') 'Wrong web destination.'
        $calls.Clear()
        & (Join-Path $scripts.FullName 'deploy.ps1') -Standalone -NoBuild -HostAddress test-target
        Assert ($calls[0] -contains $env:MEMGOV_SSH_CONFIG) 'Other hosts lost their SSH config.'
        Assert ($calls[1][-1] -eq 'root@test-target:/data/home/root/mango/') 'Another host used the local profile.'
    } finally {
        $env:MEMGOV_SSH_CONFIG = $originalConfig
    }
    foreach ($invalid in @($profileJson.Replace('2222','65536'), $profileJson.Replace('demo-app','../other'), $profileJson.Replace('demo-app','demo;id'))) {
        Set-Content -LiteralPath $config -Value $invalid -Encoding ASCII
        $calls.Clear()
        $failed = $false
        try { & (Join-Path $scripts.FullName 'deploy.ps1') -Standalone -NoBuild -HostAddress demo-board }
        catch { $failed = $_.Exception.Message -like 'Invalid standalone target*' }
        Assert ($failed -and $calls.Count -eq 0) 'Unsafe profile reached the network.'
    }
    Write-Output 'PASS: standalone profiles use one endpoint and directory for SSH and SCP, with isolated defaults.'

    foreach ($case in @('missing-file', 'missing-screen', 'remote-refusal', 'copy-failure', 'install-failure')) {
        $calls.Clear()
        $sshCalls = 0; $sshFailAt = 0; $scpExit = 0
        if ($case -eq 'missing-file') { Remove-Item -LiteralPath (Join-Path $bundle.FullName 'mango') }
        if ($case -eq 'missing-screen') { Remove-Item -LiteralPath (Join-Path $web.FullName 'index.html') }
        if ($case -eq 'remote-refusal') { $sshFailAt = 1 }
        if ($case -eq 'copy-failure') { $scpExit = 1 }
        if ($case -eq 'install-failure') { $sshFailAt = 2 }
        $failed = $false
        try { & (Join-Path $scripts.FullName 'deploy.ps1') -Standalone -NoBuild -Arch aarch64le -HostAddress test-target }
        catch { $failed = $true }
        Assert $failed "Expected deployment to fail: $case"
        $expected = switch ($case) { 'missing-file' { 0 }; 'missing-screen' { 0 }; 'remote-refusal' { 1 }; 'copy-failure' { 2 }; 'install-failure' { 6 } }
        Assert ($calls.Count -eq $expected) "Deployment continued after $case"
        Set-Content -LiteralPath (Join-Path $bundle.FullName 'mango') -Value 'fixture aarch64le'
        Set-Content -LiteralPath (Join-Path $web.FullName 'index.html') -Value 'screen fixture'
        Write-Output "PASS: $case stops before further target changes."
    }
    # Stop after the root install. A demo deploy must also preserve the
    # operator's supervisor config, even if the workload stage never runs.
    $qnx = New-Item -ItemType Directory -Path (Join-Path $fixture '.build/qnx')
    Copy-Item -LiteralPath (Join-Path $repo 'config') -Destination $fixture -Recurse
    foreach ($name in ($programs + @('memgov_policy_test','memgov_agent_test','memgov_rules_test'))) {
        Set-Content -LiteralPath (Join-Path $qnx.FullName $name) -Value 'demo'
    }
    $calls.Clear()
    $sshCalls = 0; $sshFailAt = 2; $scpExit = 0
    $failed = $false
    try { & (Join-Path $scripts.FullName 'deploy.ps1') -NoBuild -HostAddress test-target }
    catch { $failed = $_.Exception.Message -like 'Installing demo runtime failed*' }
    Assert ($failed -and $calls.Count -eq 4) 'Demo deployment continued after root installation failed.'
    Assert ($calls[1] -notcontains (Join-Path $fixture 'config/memgov-supervisor.conf')) 'Demo payload overwrites supervisor settings.'
    Assert ($calls[2][-1] -eq 'root@test-target:/data/home/root/memgov/memgov-supervisor.conf.dist') 'Missing demo supervisor defaults.'
    Assert ($calls[3][-1] -like '*if ! test -e memgov-supervisor.conf*') 'Demo config installation is unconditional.'
    Write-Output 'PASS: demo preserves supervisor settings and stops on install failure.'
} finally {
    $resolved = [IO.Path]::GetFullPath($fixture)
    $tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\') + '\'
    if (-not $resolved.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase) -or (Split-Path $resolved -Leaf) -notlike 'memgov-deploy-*') {
        throw 'Refusing to remove a fixture outside the temporary directory.'
    }
    if (Test-Path -LiteralPath $resolved) { Remove-Item -LiteralPath $resolved -Recurse -Force }
}

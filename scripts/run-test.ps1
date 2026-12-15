# Generic QNX test runner. No Studio, VM or preinstalled governor required.
# Workload scripts use MANGO_MODE, MANGO_TEST_DIR, MANGO_PAYLOAD_DIR and MANGO_TRIAL.
[CmdletBinding()]
param(
    [Alias('HostAddress')][string]$Target = '',
    [Alias('Mode')][ValidateSet('both','off','on')][string]$MangoMode = 'both',
    [ValidateRange(1,50)][int]$Trials = 1,
    [ValidateSet('auto','x86_64','aarch64le')][string]$Arch = 'auto',
    [Parameter(Mandatory=$true)][Alias('TestScripts')][string[]]$TestScript,
    [string[]]$Programs = @(),
    [string[]]$Payload = @(),
    [string[]]$TestArgs = @(),
    [string]$Policy = '',
    [string]$SupervisorConfig = '',
    [ValidateRange(0,65535)][int]$Port = 0,
    [string]$SshConfig = '',
    [string]$RemoteBase = '/data/home/root'
)
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'vm-common.ps1')
$MangoMode = $MangoMode.ToLowerInvariant()
$Target = Resolve-VmAddress $Root $Target
# Accept native PowerShell arrays and comma-separated arguments from powershell.exe -File.
$paths = @($TestScript | ForEach-Object {
    if (Test-Path -LiteralPath $_ -PathType Leaf) { $_ }
    else { $_ -split ',' | ForEach-Object { $_.Trim() } }
})
if ($paths.Count -lt 1 -or $paths.Count -gt 50) { throw 'Select between 1 and 50 test scripts.' }
$tests = @()
for ($i = 0; $i -lt $paths.Count; $i++) {
    if (-not (Test-Path -LiteralPath $paths[$i] -PathType Leaf)) { throw "Missing test script: $($paths[$i])" }
    $id = '{0:D3}' -f ($i + 1)
    $source = (Resolve-Path -LiteralPath $paths[$i]).Path
    $deps = @()
    foreach ($line in (Get-Content -LiteralPath $source)) {
        if ($line -match '^\s*#\s*@requires\s*:\s*(.*?)\s*$') {
            $declared = $Matches[1]
            if ($declared -and $declared -ne 'none') {
                $deps += @($declared -split '[,\s]+' | Where-Object { $_ })
            }
        }
    }
    $deps = @($deps | Select-Object -Unique)
    $tests += [pscustomobject]@{ id=$id; source=$source; file="workload-$id.sh"; result_dir="results/$id"; requires=$deps }
}
if ($Target -notmatch '\A[A-Za-z0-9][A-Za-z0-9_.-]*\z') { throw 'Use a hostname, IPv4 address, or SSH alias (including aliases for IPv6 targets).' }
if ($SshConfig) { $script:Ssh = @('-F', (Resolve-Path -LiteralPath $SshConfig).Path) + $script:BaseSsh }
if ($Port) { $script:Ssh = @('-o', "Port=$Port") + $script:Ssh }
$script:Ssh = @('-o', 'StrictHostKeyChecking=yes') + $script:Ssh
$declaredPrograms = @($tests | ForEach-Object { $_.requires })
$Programs = @( @($Programs | ForEach-Object { $_ -split ',' | ForEach-Object { $_.Trim() } }) + $declaredPrograms | Where-Object { $_ } | Select-Object -Unique)
foreach ($p in $Programs) {
    if ($p -notmatch '\A[A-Za-z0-9_][A-Za-z0-9_.-]*\z') { throw "Invalid program name: $p" }
}
foreach ($a in $TestArgs) {
    if ($a -notmatch '\A[A-Za-z0-9_./:=,+@%+-]+\z') { throw 'TestArgs accepts simple shell-safe tokens; put complex arguments in the workload script.' }
}
if (-not $Policy) { $Policy = Join-Path $Root 'config/memgov-standalone.conf' }
if (-not $SupervisorConfig) { $SupervisorConfig = Join-Path $Root 'config/memgov-supervisor.conf' }
$runtime = @()
if ($MangoMode -ne 'off') { $runtime = @('mango','memgov','memgovctl','memgov-identify','memgov-guard','memgov-agent','memgov-supervisor') }
# Build the independent platform probe in every mode, even for shell-only tests.
$build = @(@('memgov-identify') + $runtime + $Programs | Select-Object -Unique)
$remoteUser = "root@$Target"
function Remote([string]$Command) {
    & ssh -n @script:Ssh $remoteUser $Command
    if ($LASTEXITCODE -ne 0) { throw "Remote command failed (exit $LASTEXITCODE): $Command" }
}
function Transfer([string[]]$Files, [string]$Dest) {
    & scp -O @script:Ssh @Files $Dest
    if ($LASTEXITCODE -ne 0) { throw "SCP failed: $Dest" }
}
# Read-only platform check, before builds or deployment. QNX reports x86pc for x86-64 images.
$platform = (& ssh -n @script:Ssh $remoteUser 'uname -s; uname -m') -join ' '
if ($LASTEXITCODE -ne 0 -or $platform -notmatch '^QNX\s') { throw "Target is unreachable or not QNX: $platform" }
if ($Arch -eq 'auto') {
    if ($platform -match 'x86pc|x86_64|amd64') { $Arch = 'x86_64' } elseif ($platform -match 'aarch64|arm64') { $Arch = 'aarch64le' } else { throw "Unknown QNX architecture: $platform" }
}
if (($Arch -eq 'x86_64' -and $platform -notmatch 'x86pc|x86_64|amd64') -or
    ($Arch -eq 'aarch64le' -and $platform -notmatch 'aarch64|arm64')) { throw "Architecture $Arch does not match $platform" }
$tag = [guid]::NewGuid().ToString('N').Substring(0,8)
$stamp = (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + $tag
$out = Join-Path $Root ".build/test-runs/$stamp"
$stage = Join-Path $out 'payload'
New-Item -ItemType Directory -Path $stage -Force | Out-Null
if ($RemoteBase -notmatch '\A(?:/[A-Za-z0-9_][A-Za-z0-9_.-]*)+\z' -or $RemoteBase.Length -gt 45) { throw 'RemoteBase must be a short absolute path without spaces or parent traversal.' }
$remote = "$RemoteBase/mt-$tag"
# Refuse an occupied governor now; the target runner checks again before every trial.
Remote 'test ! -e /dev/memgov && test ! -e /dev/name/local/memgov-run'
# Fresh output for every invocation; all modes and trials reuse this one build.
$bin = Join-Path $out 'bin'
Write-Host "Cross-compiling for $($Arch): $($build -join ', ')"
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build-qnx.ps1') -Arch $Arch -Target ($build -join ',') -OutputDirectory $bin
if ($LASTEXITCODE -ne 0) { throw 'QNX build failed' }
function Stage([string]$Source,[string]$Name,[bool]$Shell=$false) {
    if (-not (Test-Path -LiteralPath $Source -PathType Leaf)) { throw "Missing file: $Source" }
    $dest = Join-Path $stage $Name
    if (Test-Path -LiteralPath $dest) { throw "Duplicate payload name: $Name" }
    if ($Shell) {
        [IO.File]::WriteAllText($dest, ((Get-Content -Raw -LiteralPath $Source) -replace "`r`n","`n"), (New-Object Text.UTF8Encoding($false)))
    } else { Copy-Item -LiteralPath $Source -Destination $dest }
}
foreach ($p in $build) { Stage (Join-Path $bin $p) $p }
Stage (Join-Path $PSScriptRoot 'target/run-test.sh') 'run-test.sh' $true
foreach ($test in $tests) { Stage $test.source $test.file $true }
if ($runtime.Count) {
    Stage $Policy 'policy.conf'
    Stage $SupervisorConfig 'supervisor.conf'
}
foreach ($p in $Payload) {
    $name = Split-Path $p -Leaf
    if ($name -notmatch '\A[A-Za-z0-9_][A-Za-z0-9_.-]*\z' -or $name -eq 'results') { throw "Invalid payload filename: $name" }
    Stage $p $name ($name.EndsWith('.sh'))
}
$commit = (& git -C $Root rev-parse HEAD) -join ''
$dirty = [bool](& git -C $Root status --porcelain)
$hashes = @(Get-ChildItem -LiteralPath $stage -File | ForEach-Object { @{name=$_.Name; sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash} })
@{target=$Target; platform=$platform; arch=$Arch; mode=$MangoMode; trials=$Trials; remote=$remote; source_commit=$commit; source_dirty=$dirty; build_targets=$build; files=$hashes; tests=$tests; test_args=$TestArgs} |
    ConvertTo-Json -Depth 6 | Set-Content -Encoding UTF8 (Join-Path $out 'manifest.json')
# Unique remote workspace, never overwrite installed MANGO or its knowledge base.
Remote "umask 077; mkdir $remote && mkdir $remote/results"
$files = @(Get-ChildItem -LiteralPath $stage -File | ForEach-Object { $_.FullName })
Transfer $files "${remoteUser}:$remote/"
$exe = @($build + 'run-test.sh' + @($tests | ForEach-Object { $_.file }))
Remote "cd $remote && chmod 700 $($exe -join ' ')"
# Probe outside the measured region and without launching a governor.
Remote "cd $remote && ./memgov-identify --json > results/platform.json"
$runtimeArg = if ($runtime.Count) { $remote } else { '-' }
$argString = ($TestArgs | ForEach-Object { "'$_'" }) -join ' '
Write-Host "Target: $Target ($platform); MANGO mode=$MangoMode; trials=$Trials; scripts=$($tests.Count)"
Write-Host "Remote workspace: $remote"
$suite = @($tests | ForEach-Object {
    [pscustomobject]@{ Id=$_.id; TestScript=$_.source; ResultDir=$_.result_dir; ExitCode=$null; Result='NOT_RUN' }
})
$suitePath = Join-Path $out 'suite.csv'
$suite | Export-Csv -LiteralPath $suitePath -NoTypeInformation -Encoding UTF8
$code = 0
$ErrorActionPreference = 'Continue'
for ($i = 0; $i -lt $tests.Count; $i++) {
    $test = $tests[$i]
    $command = "cd $remote && export MANGO_PAYLOAD_DIR=$remote && exec sh ./run-test.sh $MangoMode $Trials $runtimeArg $remote/$($test.result_dir) sh $remote/$($test.file) $argString"
    Write-Host "== Test $($test.id): $($test.source)"
    & ssh -n @script:Ssh $remoteUser $command 2>&1 | ForEach-Object { "$_" } | Tee-Object -FilePath (Join-Path $out "runner-$($test.id).log")
    $testCode = $LASTEXITCODE
    $suite[$i].ExitCode = $testCode
    $suite[$i].Result = if ($testCode -eq 0) { 'PASS' } elseif ($testCode -eq 1) { 'FAIL' } else { 'ERROR' }
    $suite | Export-Csv -LiteralPath $suitePath -NoTypeInformation -Encoding UTF8
    # A workload failure is evidence, not a reason to skip the rest of the suite.
    # Infrastructure/cleanup/transport errors abort to avoid testing an unsafe target.
    if ($testCode -eq 1) { $code = 1 }
    elseif ($testCode -ne 0) { $code = $testCode; break }
}
& scp -O -r @script:Ssh "${remoteUser}:$remote/results" "$out"
$copyCode = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
$suite | Format-Table Id,Result,ExitCode,TestScript -AutoSize | Out-Host
Write-Host "Results: $out"
if ($copyCode -ne 0) {
    if ($code -ne 0) { Write-Warning "Runner failed with exit $code; see suite.csv and runner-*.log. Remote workspace: $remote"; exit $code }
    throw "Result download failed; remote evidence remains at $remote"
}
exit $code

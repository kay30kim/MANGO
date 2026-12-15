# Builds and copies the C target tests and their fixtures, then runs them on QNX as root:
#   memgov_integration_test   the integration checks (in /data/home/root/memgov)
#   memgov-run-test           the standalone runtime memgov-run, its helpers and the C solver
#   memgov-advisor-test       the supervisor's advisor: contract, providers, mocked API exchanges
#   memgov_session_test       C recording, replay, reports and live HTTP/Studio delivery
# The last three run in /data/home/root/memgov/runtime-test, with their own copies of the runtime and its
# default configs, so the target's own memgov-supervisor.conf is never replaced.
# Needs an idle QNX target (no memgov running), root SSH and the qnxuser account; no image rebuild.
#   scripts\test-memgov.ps1 [-HostAddress <ip>] [-NoBuild] [-Arch x86_64|aarch64le] [-IntegrationOnly]
param([string]$HostAddress = '', [switch]$NoBuild, [ValidateSet('x86_64', 'aarch64le')][string]$Arch = 'x86_64', [switch]$IntegrationOnly)

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'vm-common.ps1')
$HostAddress = Resolve-VmAddress $Root $HostAddress
$programs = @('memgov', 'memgovctl', 'memgov-identify', 'memgov-guard', 'memgov_policy_test',
              'memgov_integration_test', 'memgov-agent', 'memgov_rules_test', 'memgov_agent_test',
              'mem-hog', 'ota-verify', 'tile-service')
$runtime = @('memgov-run', 'memgov', 'memgovctl', 'memgov-identify', 'memgov-guard', 'memgov-agent', 'memgov-supervisor',
             'memory_workload', 'memgov-run-test', 'memgov-advisor-test', 'memgov-session', 'memgov_session_test', 'cluster', 'memgov-status-bench')
$build = @($programs + $(if ($IntegrationOnly) { @() } else { $runtime })) | Select-Object -Unique
if (-not $NoBuild) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build-qnx.ps1') -Arch $Arch -Target ($build -join ',')
    if ($LASTEXITCODE -ne 0) { throw 'QNX test build failed' }
}
$qnx = Join-Path $Root $(if ($Arch -eq 'x86_64') { '.build/qnx' } else { ".build/qnx-$Arch" })
$files = @($programs | ForEach-Object { Join-Path $qnx $_ }) +
    @('memgov-cockpit.conf', 'memgov-battery.conf', 'memgov-test-limits.conf', 'memgov-test-grants.conf' |
      ForEach-Object { Join-Path $Root "config/$_" })
$runtimeFiles = @($runtime | ForEach-Object { Join-Path $qnx $_ }) +
    @((Join-Path $Root 'scripts/target/measure-runtime.sh')) +
    @('memgov-standalone.conf', 'memgov-supervisor.conf' | ForEach-Object { Join-Path $Root "config/$_" })
$screen = Join-Path $Root 'host/memgov-studio/web/index.html'
if (-not $IntegrationOnly -and -not (Test-Path -LiteralPath $screen -PathType Leaf)) { throw "Missing screen: $screen" }
foreach ($file in $files + $(if ($IntegrationOnly) { @() } else { $runtimeFiles })) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing test file: $file" }
}
$dir = '/data/home/root/memgov'
$prepare = 'set -e; if test -e /dev/name/local/memgov-integration-test; then echo Integration test already running.; exit 1; fi; ' +
    'for p in $(pidin -F %N); do case $p in memgov|memgov-guard|memgov-run) ' +
    'echo Stop the existing memgov runtime or test first.; exit 1;; esac; done; ' + "mkdir -p $dir/runtime-test; chmod 700 $dir $dir/runtime-test"
$result = Invoke-Vm $HostAddress 'root' $prepare
if ($LASTEXITCODE -ne 0) { throw "Cannot prepare test deployment: $result" }
Copy-ToVm $HostAddress 'root' $files "$dir/"
$install = "cd $dir && chmod 755 " + ($programs -join ' ')
if (-not $IntegrationOnly) {
    Copy-ToVm $HostAddress 'root' $runtimeFiles "$dir/runtime-test/"
    $result = Invoke-Vm $HostAddress 'root' "mkdir -p $dir/runtime-test/web"
    if ($LASTEXITCODE -ne 0) { throw "Cannot prepare screen directory: $result" }
    Copy-ToVm $HostAddress 'root' @($screen) "$dir/runtime-test/web/"
    $install += "; cd $dir/runtime-test && chmod 755 " + ($runtime -join ' ')
}
$result = Invoke-Vm $HostAddress 'root' $install
if ($LASTEXITCODE -ne 0) { throw "Cannot install test programs: $result" }

# Stream the PASS/FAIL output; the exit status (and the "N passed, M failed" line demo.ps1 reads) is the
# integration test's, made nonzero when a later suite fails.
$ErrorActionPreference = 'Continue'
& ssh @script:Ssh "root@$HostAddress" "cd $dir && exec ./memgov_integration_test"
$code = $LASTEXITCODE
if (-not $IntegrationOnly) {
    foreach ($suite in @('memgov-run-test', 'memgov-advisor-test', 'memgov_session_test')) {
        Write-Host "`n== $suite"
        $suiteArgs = if ($suite -eq 'memgov_session_test') { " $dir/runtime-test/session-tests --live" } else { '' }
        & ssh @script:Ssh "root@$HostAddress" "cd $dir/runtime-test && exec ./$suite$suiteArgs"
        if ($LASTEXITCODE -ne 0) { Write-Host "$suite failed (exit $LASTEXITCODE)"; if ($code -eq 0) { $code = 1 } }
    }
}
exit $code

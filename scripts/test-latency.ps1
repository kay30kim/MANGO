# Latency A/B benchmark on a QNX target: builds the programs, copies them to the target, runs
# scripts\target\latency-ab.sh there, brings the measurements back and judges them.
#   scripts\test-latency.ps1 [-HostAddress <ip>] [-Trials 3] [-Seconds 30] [-CacheMiB 16] [-Keys 64] [-BlockKiB 256]
#                            [-MaxP99Percent 25] [-NoBuild] [-Arch x86_64|aarch64le]
# One 60 fps renderer and three cache services run together, once with memgov OFF and once ON (memgov-run with
# config\memgov-standalone.conf), alternating the order in every trial. The test fails when
#   - a cache service does not complete, or does not connect to memgov in an ON run;
#   - memgov ON loses more renderer frames than OFF;
#   - the mean request p99 with memgov ON exceeds the OFF mean by more than -MaxP99Percent (per service and overall).
# Cache hits and RAM are reported but do not decide the result: memgov shrinks the caches on purpose.
# Needs an idle QNX target (no memgov running) and root SSH. Results: .build\latency\<stamp>\.
param([string]$HostAddress = '', [ValidateRange(1,50)][int]$Trials = 3, [ValidateRange(10,300)][int]$Seconds = 30,
      [ValidateRange(1,1024)][int]$CacheMiB = 16, [ValidateRange(1,100000)][int]$Keys = 64, [ValidateRange(4,4096)][int]$BlockKiB = 256,
      [ValidateRange(0,1000)][double]$MaxP99Percent = 25, [switch]$NoBuild, [ValidateSet('x86_64', 'aarch64le')][string]$Arch = 'x86_64')

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot 'vm-common.ps1')
$HostAddress = Resolve-VmAddress $Root $HostAddress
if (($CacheMiB * 1024) % $BlockKiB -ne 0) { throw '-CacheMiB must be a multiple of -BlockKiB.' }

$programs = @('memgov-run', 'memgov', 'memgovctl', 'memgov-identify', 'memgov-guard', 'memgov-agent', 'memgov-supervisor',
              'memory_workload', 'cluster')
if (-not $NoBuild) {
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'build-qnx.ps1') -Arch $Arch -Target ($programs -join ',')
    if ($LASTEXITCODE -ne 0) { throw 'QNX build failed' }
}
$qnx = Join-Path $Root $(if ($Arch -eq 'x86_64') { '.build/qnx' } else { ".build/qnx-$Arch" })
$files = @($programs | ForEach-Object { Join-Path $qnx $_ }) +
    @('memgov-standalone.conf', 'memgov-supervisor.conf' | ForEach-Object { Join-Path $Root "config/$_" }) +
    @(Join-Path $Root 'scripts/target/latency-ab.sh')
foreach ($file in $files) { if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing file: $file" } }

# The script is copied with LF endings whatever the checkout setting is.
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$out = Join-Path $Root ".build/latency/$stamp"
New-Item -ItemType Directory -Force $out | Out-Null
$script = Join-Path $out 'latency-ab.sh'
[IO.File]::WriteAllText($script, ((Get-Content -Raw (Join-Path $Root 'scripts/target/latency-ab.sh')) -replace "`r`n", "`n"), (New-Object Text.UTF8Encoding($false)))
$files = @($files | Where-Object { $_ -notlike '*latency-ab.sh' }) + $script

$dir = '/data/home/root/memgov/latency-test'
$prepare = 'set -e; for p in $(pidin -F %N); do case $p in memgov|memgov-guard|memgov-run) ' +
    'echo Stop the existing memgov runtime or test first.; exit 1;; esac; done; ' + "mkdir -p $dir; chmod 700 $dir"
$result = Invoke-Vm $HostAddress 'root' $prepare
if ($result -match 'Stop the existing') { throw $result }
Copy-ToVm $HostAddress 'root' $files "$dir/"
$result = Invoke-Vm $HostAddress 'root' "cd $dir && chmod 755 $($programs -join ' ') latency-ab.sh"
Write-Host "Running $Trials trials of $Seconds s on $HostAddress (about $([int]($Trials * 2 * ($Seconds + 8) / 60) + 1) min)..."

$cacheBytes = $CacheMiB * 1MB; $blockBytes = $BlockKiB * 1KB
$ErrorActionPreference = 'Continue'
$raw = @(& ssh @script:Ssh "root@$HostAddress" "cd $dir && exec ./latency-ab.sh $Trials $Seconds $cacheBytes $Keys $blockBytes" 2>&1 | ForEach-Object {
    $line = "$_"
    if ($line -match '^(LAT|FRM) ') { $p = $line -split ' '; Write-Host ('  trial {0} {1,-3} {2}' -f $p[1], $p[2].ToUpper(), $(if ($p[0] -eq 'LAT') { "$($p[3]) p99 $($p[4]) us" } else { "renderer frames $($p[3]) missed $($p[4])" })) }
    elseif ($line -notmatch '^RAM ') { Write-Host $line }
    $line
})
$ErrorActionPreference = 'Stop'
$raw | Set-Content -Encoding UTF8 (Join-Path $out 'raw.txt')
if (-not ($raw -contains 'END ok')) { Write-Host ($raw -join "`n"); throw "The benchmark did not finish; raw output saved in $out\raw.txt" }

function Mean($v) { $v = @($v); if ($v.Count -eq 0) { return [double]::NaN }; return ($v | Measure-Object -Average).Average }
$lat = @(); $frm = @(); $ram = @(); $info = @()
foreach ($line in $raw) {
    $f = $line -split ' '
    switch ($f[0]) {
        'INFO' { $info += $line.Substring(5) }
        'LAT' { $lat += [pscustomobject]@{ Trial = [int]$f[1]; Mode = $f[2]; App = $f[3]; P99 = [double]$f[4]; Rps = [double]$f[5]; Hits = [int]$f[6]; Misses = [int]$f[7]; Cap = [double]$f[8]; Status = $f[9]; Connected = $f[10] } }
        'FRM' { $frm += [pscustomobject]@{ Trial = [int]$f[1]; Mode = $f[2]; Frames = [int]$f[3]; Missed = [int]$f[4]; AllocFail = [int]$f[5]; Late = [int]$f[6] } }
        'RAM' { $ram += [pscustomobject]@{ Trial = [int]$f[1]; Mode = $f[2]; FreeMiB = [Convert]::ToInt64($f[3], 16) * 4096 / 1MB } }
    }
}

$failures = @()
$md = New-Object System.Collections.Generic.List[string]
$md.Add("# Latency A/B benchmark ($stamp)")
$md.Add('')
foreach ($i in $info) { $md.Add("- $i") }
$md.Add('')
$md.Add('| Service | p99 OFF (us) | p99 ON (us) | Change | Hits OFF | Hits ON | Cache capacity ON (MiB) |')
$md.Add('|---|---:|---:|---:|---:|---:|---:|')
foreach ($app in @('memory_workload', 'map-tiles', 'media-thumbs')) {
    $off = @($lat | Where-Object { $_.App -eq $app -and $_.Mode -eq 'off' }); $on = @($lat | Where-Object { $_.App -eq $app -and $_.Mode -eq 'on' })
    $a = Mean ($off | ForEach-Object { $_.P99 }); $b = Mean ($on | ForEach-Object { $_.P99 })
    $pct = 100 * ($b - $a) / $a
    $md.Add(('| {0} | {1:N1} | {2:N1} | {3:+0.0;-0.0} % | {4:N0} | {5:N0} | {6:N1} |' -f $app, $a, $b, $pct,
        (Mean ($off | ForEach-Object { $_.Hits })), (Mean ($on | ForEach-Object { $_.Hits })), ((Mean ($on | ForEach-Object { $_.Cap })) / 1MB)))
    if ($off.Count -ne $Trials -or $on.Count -ne $Trials) { $failures += "$app has $($off.Count) OFF and $($on.Count) ON results, expected $Trials" }
    foreach ($r in $lat | Where-Object { $_.App -eq $app }) {
        if ($r.Status -ne 'complete') { $failures += "$app trial $($r.Trial) $($r.Mode): status $($r.Status)" }
        if ($r.Mode -eq 'on' -and $r.Connected -ne '1') { $failures += "$app trial $($r.Trial) ON: not connected to memgov" }
    }
    if ($pct -gt $MaxP99Percent) { $failures += ('{0}: mean p99 +{1:N1} % exceeds {2:N0} %' -f $app, $pct, $MaxP99Percent) }
}
$allOff = Mean (@($lat | Where-Object { $_.Mode -eq 'off' }) | ForEach-Object { $_.P99 })
$allOn = Mean (@($lat | Where-Object { $_.Mode -eq 'on' }) | ForEach-Object { $_.P99 })
$allPct = 100 * ($allOn - $allOff) / $allOff
$md.Add(('| **all three** | {0:N1} | {1:N1} | {2:+0.0;-0.0} % | | | |' -f $allOff, $allOn, $allPct))
if ($allPct -gt $MaxP99Percent) { $failures += ('overall: mean p99 +{0:N1} % exceeds {1:N0} %' -f $allPct, $MaxP99Percent) }
$allLat = @($lat | ForEach-Object { $_.P99 })
$md.Add('')
$md.Add(('Spread: p99 OFF {0:N0}-{1:N0} us, ON {2:N0}-{3:N0} us ({4} values each). Overlapping ranges mean the difference is noise.' -f
    (@($lat | Where-Object { $_.Mode -eq 'off' } | ForEach-Object { $_.P99 }) | Measure-Object -Minimum).Minimum,
    (@($lat | Where-Object { $_.Mode -eq 'off' } | ForEach-Object { $_.P99 }) | Measure-Object -Maximum).Maximum,
    (@($lat | Where-Object { $_.Mode -eq 'on' } | ForEach-Object { $_.P99 }) | Measure-Object -Minimum).Minimum,
    (@($lat | Where-Object { $_.Mode -eq 'on' } | ForEach-Object { $_.P99 }) | Measure-Object -Maximum).Maximum, @($lat | Where-Object { $_.Mode -eq 'on' }).Count))

$md.Add('')
$md.Add('| Condition | Renderer frames | Missed (incl. late) | Allocation failures | Free RAM drop during the test (MiB) |')
$md.Add('|---|---:|---:|---:|---:|')
foreach ($mode in @('off', 'on')) {
    $fr = @($frm | Where-Object { $_.Mode -eq $mode })
    $drops = @()
    foreach ($t in 1..$Trials) {
        $s = @($ram | Where-Object { $_.Mode -eq $mode -and $_.Trial -eq $t } | ForEach-Object { $_.FreeMiB })
        if ($s.Count) { $drops += ($s[0] - (Mean $s)) }
    }
    $md.Add(('| memgov {0} | {1:N0} | {2:N1} | {3:N1} | {4:N1} |' -f $mode.ToUpper(), (Mean ($fr | ForEach-Object { $_.Frames })),
        (Mean ($fr | ForEach-Object { $_.Missed })), (Mean ($fr | ForEach-Object { $_.AllocFail })), (Mean $drops)))
}
$missOff = Mean (@($frm | Where-Object { $_.Mode -eq 'off' }) | ForEach-Object { $_.Missed })
$missOn = Mean (@($frm | Where-Object { $_.Mode -eq 'on' }) | ForEach-Object { $_.Missed })
if ($missOn -gt $missOff) { $failures += ('memgov ON missed more renderer frames than OFF ({0:N1} vs {1:N1} per trial)' -f $missOn, $missOff) }
if (@($frm | Where-Object { $_.Frames -lt 0 }).Count -gt 0) { $failures += 'the renderer did not finish in at least one trial' }
$md.Add('')
$md.Add('Mean per trial. The result judges p99, completion, connection to memgov and renderer frames; hits and RAM are informational.')

$md | Set-Content -Encoding UTF8 (Join-Path $out 'summary.md')
$md | ForEach-Object { Write-Host $_ }
Write-Host "`nResults: $out"
if ($failures.Count) { Write-Host "`nFAIL"; $failures | ForEach-Object { Write-Host "  - $_" }; exit 1 }
Write-Host "`nPASS"
exit 0

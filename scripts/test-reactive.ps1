# Reactive MANGO must complete every upload, on every run.
#   scripts\test-reactive.ps1 [-HostAddress qnx-amd.local] [-Seeds "7,99"] [-Repeats 2] [-FloorPct 15]
# Runs the delivery-van drive (scripts\run-sdv.ps1, policy "memgov": no learned rules, no planner) once per
# seed and repeat, then reads each run with `mango-host sdv-report`. The test passes only if fleet-sync
# finishes every upload leg (6/6 with the default 6 cycles) in every run. The refused allocations of the
# uploader are reported for each run; they decide the result only when -MaxRefused is given.
# Exit code 0 on PASS, 1 on FAIL. Results: measurements\sdv\<run>\ and .build\reactive\<stamp>.md.
param(
    [string]$HostAddress = 'qnx-amd.local',
    [string]$Seeds = "7,99",   # comma-separated; a PowerShell array does not survive "-File"
    [ValidateRange(1, 10)][int]$Repeats = 2,
    [ValidateRange(0, 50)][int]$FloorPct = 15,
    [ValidateRange(1, 40)][int]$Cycles = 6,
    [int]$MaxRefused = -1      # -1: report the uploader's refused allocations without judging them
)
$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$studio = Join-Path $Root '.build\studio\mango-host.exe'
if (-not (Test-Path $studio)) { throw "build the host tools first: scripts\build-host.ps1 ($studio is missing)" }
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$outDir = Join-Path $Root '.build\reactive'
New-Item -ItemType Directory -Force $outDir | Out-Null
$rows = @(); $failed = 0
foreach ($seed in ($Seeds -split "," | ForEach-Object { [int]$_.Trim() })) {
    foreach ($rep in 1..$Repeats) {
        $label = "reactive-test-s$seed-r$rep"
        Write-Host "== seed $seed, repeat $rep of $Repeats (reserve $FloorPct %)"
        & (Join-Path $PSScriptRoot 'run-sdv.ps1') -Policy memgov -HostAddress $HostAddress -Seed $seed -Cycles $Cycles -FloorPct $FloorPct -Label $label | Out-Null
        $run = Get-ChildItem (Join-Path $Root 'measurements\sdv') -Directory | Where-Object Name -like "*-memgov-$label" | Sort-Object Name | Select-Object -Last 1
        if (-not $run) { throw "no run directory for $label" }
        $j = @((& $studio sdv-report $run.FullName --json) -join "`n" | ConvertFrom-Json)[0]
        $fs = $j.fleet_sync
        $ok = ($fs.legs -eq $Cycles) -and ($fs.uploaded -eq $fs.legs) -and (($MaxRefused -lt 0) -or ($fs.mem_errors -le $MaxRefused))
        if (-not $ok) { $failed++ }
        $rows += [pscustomobject]@{ Run = $run.Name; Seed = $seed; Uploaded = "$($fs.uploaded)/$($fs.legs)"; Refused = $fs.mem_errors; Result = $(if ($ok) { 'PASS' } else { 'FAIL' }) }
        Write-Host ("   {0}: uploads {1}/{2}, refused allocations {3} -> {4}" -f $run.Name, $fs.uploaded, $fs.legs, $fs.mem_errors, $rows[-1].Result)
    }
}
$md = @("# Reactive MANGO: every upload completes", "", "Reserve: $FloorPct % of RAM. Policy: reactive (no learned rules, no planner).", "",
        "| Run | Seed | Uploads | Refused allocations | Result |", "|---|---:|---:|---:|---|")
$rows | ForEach-Object { $md += "| $($_.Run) | $($_.Seed) | $($_.Uploaded) | $($_.Refused) | $($_.Result) |" }
$md | Set-Content -Encoding ASCII (Join-Path $outDir "$stamp.md")
if ($failed) { Write-Host "REACTIVE_TEST_FAIL $failed of $($rows.Count) runs"; exit 1 }
Write-Host "REACTIVE_TEST_PASS $($rows.Count) of $($rows.Count) runs"

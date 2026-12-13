# The delivery-van cockpit experiment on a QNX target (docs/sdv-experiment.md).
#   scripts\run-sdv.ps1 -Policy <policy> [-Cycles 6] [-CarveMiB 3026] [-FloorPct 8] [-Kb <run>] [-Label x]
# Policies (the same programs and the same drive in every one; only memory management differs):
#   static         fixed partitions sized for the worst case, allocated at start; memgov observes (dry-run)
#   uncoordinated  elastic services, each with its own local heuristics; memgov observes (dry-run)
#   memgov         elastic services coordinated by memgov (admission, verified reclaim, levels,
#                  tiers, budgets), no learned rules: the autonomous, non-learning system
#   learn          like memgov, plus memgov-agent and memgov-supervisor on the target: incidents are
#                  investigated and mined into rules (shadow, then active); its knowledge base is
#                  what -Kb names in later runs. The supervisor's forecast planner is off (plan=0),
#                  so that only the rule miner acts.
#   rules          like memgov, with the learned ruleset of an earlier learn run (-Kb <run name>)
# -FloorPct: the free-RAM reserve (% of total) that nav-maps never grows into (memgov policies).
# -StaticNavMiB: the static policy's fixed map cache (1216 MiB fits the default 4 GiB-class domain).
# Results: measurements\sdv\<run>\ (memgov stream, every workload's log, meta.json).
param(
    [Parameter(Mandatory = $true)][ValidateSet('static', 'uncoordinated', 'memgov', 'planner', 'learn', 'rules')][string]$Policy,
    [string]$HostAddress = 'qnx-amd.local',
    [ValidateRange(1, 40)][int]$Cycles = 6,
    [ValidateRange(0, 6144)][int]$CarveMiB = 3026,
    [ValidateRange(0, 50)][int]$FloorPct = 8,
    [ValidateRange(64, 2048)][int]$StaticNavMiB = 1216,
    [int]$Seed = 7,
    [int]$DisconnectAt = 0,
    [ValidateSet('disabled', 'failure_triggered', 'event_driven', 'unrestricted')][string]$AiMode = 'event_driven',
    [string]$Kb = '',
    [string]$Label = '',
    [string]$SupervisorArgs = ''
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path $PSScriptRoot -Parent
$Dir = '/data/home/root/memgov'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$run = "sdv-$stamp-$Policy"
if ($Label) { $run += "-$Label" }
if ($Policy -eq 'rules' -and -not $Kb) { throw '-Policy rules needs -Kb <the learn run whose ruleset to use>' }
$kbName = if ($Kb) { $Kb } else { $run }
$kbDir = "$Dir/kb-$kbName"
$tDir = "$Dir/runs/$run"
$uDir = "sdv-logs/$run"          # under qnxuser's home
$Out = Join-Path $Root "measurements\sdv\$run"
New-Item -ItemType Directory -Force $Out | Out-Null
$SshOpts = @('-o', 'BatchMode=yes', '-o', 'ConnectTimeout=5', '-o', 'MACs=hmac-sha2-512')
$mode = switch ($Policy) { 'static' { 'static' } 'uncoordinated' { 'uncoordinated' } default { 'memgov' } }
$dry = if ($Policy -in @('static', 'uncoordinated')) { '-n' } else { '' }
$floor = if ($mode -eq 'memgov') { $FloorPct } else { 0 }

function Invoke-Target([string]$User, [string]$Script) {
    # Scripts go to the target's shell on stdin: no quoting through Windows PowerShell, LF only.
    # Some consoles put a UTF-8 byte-order mark in front of piped text: the first line, "###", is
    # cut by 3 bytes on the target, which leaves either "###" (a comment) or nothing.
    $text = "###`n" + ($Script -replace "`r", '') + "`nexit`n"
    $ErrorActionPreference = 'Continue'
    $o = $text | & ssh @SshOpts "$User@$HostAddress" "sed '1s/^...//' | sh -s" 2>&1 | ForEach-Object { "$_" }
    $ErrorActionPreference = 'Stop'
    return $o
}
function Note([string]$m) { $line = "[$(Get-Date -Format 'HH:mm:ss')] $m"; Write-Host $line; Add-Content -Path (Join-Path $Out 'harness.log') -Value $line }

$meta = [ordered]@{ run = $run; policy = $Policy; workload_mode = $mode; dry_run = [bool]$dry; host = $HostAddress; cycles = $Cycles; cycle_s = 80;
    carveout_mib = $CarveMiB; floor_pct = $floor; static_nav_mib = $StaticNavMiB; seed = $Seed; disconnect_at = $DisconnectAt; ai_mode = $AiMode; kb = $kbName; config = 'memgov-sdv.conf'; started = (Get-Date).ToString('s') }

# ---- prepare: nothing of ours left running, fresh run directories
Note "run $run on $HostAddress (policy $Policy, knowledge base kb-$kbName)"
$ours = 'soc-carveout cluster surround-view nav-maps assistant ota-agent fleet-sync'
$prep = @"
cd $Dir || exit 1
for p in memgov-supervisor memgov-agent memgovctl memgov-guard memgov $ours; do slay -s TERM `$p >/dev/null 2>&1; done
sleep 2
mkdir -p $kbDir $tDir
rm -f /dev/shmem/memgov.state
grep -E '^(page_count|pages_free)=' /proc/vm/stats
"@
$vm = Invoke-Target 'root' $prep
$pageCount = 0; $pagesFree = 0
foreach ($l in $vm) {
    if ($l -match '^page_count=(0x[0-9a-fA-F]+|\d+)') { $pageCount = [Convert]::ToInt64($Matches[1], $(if ($Matches[1] -like '0x*') { 16 } else { 10 })) }
    if ($l -match '^pages_free=(0x[0-9a-fA-F]+|\d+)') { $pagesFree = [Convert]::ToInt64($Matches[1], $(if ($Matches[1] -like '0x*') { 16 } else { 10 })) }
}
if (-not $pageCount) { throw "could not read /proc/vm/stats on the target: $vm" }
$meta.total_bytes = $pageCount * 4096; $meta.free_bytes_at_start = $pagesFree * 4096
Note ("RAM {0} MiB, free {1} MiB before the run; carve-out {2} MiB" -f [math]::Floor($pageCount * 4096 / 1MB), [math]::Floor($pagesFree * 4096 / 1MB), $CarveMiB)

# ---- memgov (enforcing or dry-run), its stream, and for learn the agent and the supervisor
$learn = ''
if ($Policy -in @('learn', 'planner')) {
    $runS = $Cycles * 80 + 120
    $planFlag = if ($Policy -eq 'planner') { 'plan=1 plan.low_pct=8 plan.margin_pct=4 plan.max_mib=768 plan.donors=nav-maps miner=0 deploy=0 promote=0' } else { 'plan=0' }
    $disconnectCmd = ''
    if ($DisconnectAt -gt 0) {
        $disconnectCmd = "(sleep $DisconnectAt; echo '@@DISCONNECT t='`$(date +%s); slay -s KILL memgov-supervisor memgov-agent >/dev/null 2>&1) > $tDir/disconnect.log 2>&1 &"
    }
    $learn = @"
(nohup ./memgov-agent -k $kbDir -v > $tDir/agent.log 2>&1 < /dev/null &)
sleep 1
(nohup ./memgov-supervisor name=sup-target kb_dir=$kbDir/sup 'link=$Dir/memgov-agent --link' log=$tDir/supervisor.ndjson run_s=$runS stop_file=$tDir/stop $planFlag ai.mode=$AiMode $SupervisorArgs > $tDir/summary.json 2> $tDir/supervisor.err < /dev/null &)
$disconnectCmd
"@
}
$start = @"
cd $Dir || exit 1
(nohup ./memgov $dry -c memgov-sdv.conf -r $kbDir/ruleset.mgr > $tDir/memgov.log 2>&1 < /dev/null &)
sleep 1
(nohup ./memgovctl stream 0 > $tDir/stream.ndjson 2> $tDir/stream.err < /dev/null &)
$learn
sleep 2
./memgovctl status | head -4
test -f $kbDir/ruleset.mgr && { echo ruleset:; cat $kbDir/ruleset.mgr; } || echo 'ruleset: none'
"@
Invoke-Target 'root' $start | ForEach-Object { Note "  $_" }

# ---- the drive (runs as qnxuser; takes Cycles x 80 s plus the start)
Note "drive: $Cycles cycles of 80 s, workloads in mode $mode, nav floor $floor %, seed $Seed"
$drive = Invoke-Target 'qnxuser' "sh memgov-demo/sdv-drive.sh $mode $Cycles $CarveMiB `$HOME/$uDir $floor $StaticNavMiB $Seed"
$drive | Set-Content -Encoding ASCII (Join-Path $Out 'drive.log')
$drive | ForEach-Object { Note "  $_" }

# ---- stop memgov and its helpers, collect
$stop = @"
cd $Dir
for p in memgov memgov-agent memgov-supervisor memgovctl; do pidin -P `$p times 2>/dev/null | tail -n +2; done > $tDir/cpu.txt
for p in memgov memgov-agent memgov-supervisor; do pidin -P `$p mem 2>/dev/null | head -2 | tail -1; done > $tDir/mem.txt
touch $tDir/stop
sleep 3
for p in memgov-supervisor memgov-agent; do slay -s TERM `$p >/dev/null 2>&1; done
sleep 2
slay -s TERM memgovctl >/dev/null 2>&1
./memgovctl status 2>/dev/null | head -3 > $tDir/status-end.txt
slay -s TERM memgov >/dev/null 2>&1
sleep 1
cp -r $kbDir $tDir/kb
"@
Invoke-Target 'root' $stop | Out-Null
$ErrorActionPreference = 'Continue'
& scp -q -r @SshOpts "root@${HostAddress}:$tDir/*" "$Out\" 2>&1 | ForEach-Object { Note "scp: $_" }
New-Item -ItemType Directory -Force (Join-Path $Out 'workloads') | Out-Null
& scp -q @SshOpts "qnxuser@${HostAddress}:$uDir/*" (Join-Path $Out 'workloads') 2>&1 | ForEach-Object { Note "scp: $_" }
$ErrorActionPreference = 'Stop'
$meta.finished = (Get-Date).ToString('s')
$meta | ConvertTo-Json | Set-Content -Encoding ASCII (Join-Path $Out 'meta.json')
Note "results in $Out"

#!/bin/sh
# The delivery-van drive for the SDV experiment (docs/sdv-experiment.md). Run as qnxuser on the
# target by scripts\run-sdv.ps1; config/memgov-sdv*.conf classify the programs.
#
#   sdv-drive.sh <policy> <cycles> <carveout_mib> <log_dir> [floor_pct] [static_nav_mib]
#
# static_nav_mib: the map cache of the static policy (1216 MiB fits beside every other peak in
# the 4 GiB-class domain; a smaller domain needs a smaller one).
# policy: static | uncoordinated | memgov (how the workloads use memory, src/sdv/sdv.h)
#
# 1. soc-carveout holds <carveout_mib> for the whole run. It is a lab instrument, not a workload:
#    it makes the 7 GiB laptop look like a 4 GiB-class cockpit SoC, the way a GPU or hypervisor
#    carve-out takes RAM away from the QNX host. It is unmanaged: memgov never touches it.
# 2. The resident workloads start together (cycle 0 begins now): cluster, surround-view, nav-maps,
#    assistant, ota-agent.
# 3. At each stop (offset ARRIVE in every cycle) fleet-sync is started for that leg.
# Every line starting with @@E is a timeline marker.
POLICY=${1:-memgov}
CYCLES=${2:-6}
CARVE=${3:-3026}
LOG=${4:-$HOME/sdv-logs/run}
FLOOR=${5:-0}
STATIC_NAV=${6:-1216}
SEED=${7:-7}
CYCLE_S=80
DRIVE_S=40
ARRIVE_S=40
REVERSE_S=43
PARK_S=15
SECONDS_TOTAL=$((CYCLES * CYCLE_S))
cd "$HOME/memgov-demo" || exit 1
mkdir -p "$LOG"
DRIVE="--cycle-s $CYCLE_S --cycles $CYCLES --drive-s $DRIVE_S --arrive-s $ARRIVE_S --reverse-s $REVERSE_S --park-s $PARK_S"

./soc-carveout --pattern steady --base-mib "$CARVE" --chunk-mib 64 --churn-ms 600000 --seconds $((SECONDS_TOTAL + 30)) > "$LOG/soc-carveout.log" 2>&1 &
CARVE_PID=$!
sleep 5
echo "@@E carveout_ready $(grep -c . "$LOG/soc-carveout.log")"

./cluster --prealloc 3 --fps 60 --seconds "$SECONDS_TOTAL" > "$LOG/cluster.log" 2>&1 &
./surround-view --mode "$POLICY" $DRIVE --seed "$SEED" > "$LOG/surround-view.log" 2>&1 &
./nav-maps --mode "$POLICY" $DRIVE --static-mib "$STATIC_NAV" --max-mib 2048 --hot-mib 128 --floor-pct "$FLOOR" --seed "$SEED" > "$LOG/nav-maps.log" 2>&1 &
./assistant --mode "$POLICY" $DRIVE --ask-at 20,70 --seed "$SEED" > "$LOG/assistant.log" 2>&1 &
./ota-agent --mode "$POLICY" $DRIVE --segment-mib 256 --ring-mib 32 > "$LOG/ota-agent.log" 2>&1 &
echo "@@E drive_start policy=$POLICY cycles=$CYCLES carveout_mib=$CARVE floor_pct=$FLOOR static_nav_mib=$STATIC_NAV seed=$SEED"

LEG_BASE=0
if [ "$SEED" != "7" ]; then LEG_BASE=$((SEED * 10)); fi
i=0
while [ "$i" -lt "$CYCLES" ]; do
    sleep "$ARRIVE_S"
    echo "@@E cycle=$i arrive"
    ./fleet-sync --leg $((LEG_BASE + i)) --log-mib 24 --preset 9 --deadline-s 30 > "$LOG/fleet-sync-$i.log" 2>&1 &
    sleep $((CYCLE_S - ARRIVE_S))
    i=$((i + 1))
done
wait_s=0
while pidin -F %N 2>/dev/null | grep -qE '^(cluster|surround-view|nav-maps|assistant|ota-agent|fleet-sync)$' && [ $wait_s -lt 30 ]; do
    sleep 1
    wait_s=$((wait_s + 1))
done
kill "$CARVE_PID" 2>/dev/null
wait "$CARVE_PID" 2>/dev/null
echo "@@E done"

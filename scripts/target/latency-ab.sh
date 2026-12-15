#!/bin/sh
# Latency A/B benchmark, run on an idle QNX target by scripts\test-latency.ps1 (see docs/latency-benchmark.md).
#
#   latency-ab.sh <trials> <seconds> <cache-bytes> <keys> <block-bytes>
#
# Each trial runs one 60 fps renderer (cluster) and three cache services (memory_workload, map-tiles and
# media-thumbs, three programs with one binary) for <seconds>, twice: memgov OFF (plain caches, no governor)
# and memgov ON (memgov-run with config/memgov-standalone.conf, caches started with --memgov). Trials
# alternate which condition goes first so a slow start does not favour one side.
#
# stdout is a line protocol that the host parses; everything else goes to stderr.
#   INFO <key> <value>
#   LAT  <trial> <mode> <app> <p99_us> <rps> <hits> <misses> <capacity_bytes> <status> <connected>
#   FRM  <trial> <mode> <frames> <missed> <alloc_fail> <late>
#   RAM  <trial> <mode> <pages_free_hex>     (one per second, from /proc/vm/stats)
#   END  ok
# Needs root, the programs and configs in the current directory, and no memgov running.
set -u
umask 077
trials=${1:-3}; seconds=${2:-30}; cache_bytes=${3:-16777216}; keys=${4:-64}; block=${5:-262144}
requests=$((seconds * 50))     # one request every 20 ms per cache
work=latency-run-$$
for f in memgov-run memory_workload cluster memgov-standalone.conf memgov-supervisor.conf; do
    test -e "./$f" || { echo "latency-ab: missing ./$f" >&2; exit 1; }
done
./memgov-run --help > latency-help.$$ 2>&1; grep -q 'stop|restart' latency-help.$$ || { rm -f latency-help.$$; echo 'latency-ab: ./memgov-run is too old (no stop command); rebuild and redeploy.' >&2; exit 1; }
rm -f latency-help.$$
test ! -e /dev/memgov || { echo 'latency-ab: memgov is already running; stop it first.' >&2; exit 1; }
mkdir -p "$work/data" && chmod 700 "$work" "$work/data"
ln -f memory_workload map-tiles
ln -f memory_workload media-thumbs

stop_all() {
    ./memgov-run stop >/dev/null 2>&1
    for p in cluster memory_workload map-tiles media-thumbs; do slay -s TERM "$p" >/dev/null 2>&1; done
}
trap 'stop_all; exit 130' INT TERM

echo "INFO kernel $(uname -a)"
echo "INFO config trials=$trials seconds=$seconds cache_bytes=$cache_bytes keys=$keys block_bytes=$block requests=$requests"

one() {  # one <trial> <mode>
    n=$1; mode=$2; out="$work/$mode-$n"
    mkdir "$out"
    flags=""
    if [ "$mode" = on ]; then
        ./memgov-run -c memgov-standalone.conf -s memgov-supervisor.conf -d "$PWD/$work/data" > "$out/run.log" 2>&1
        i=0
        while [ ! -e /dev/memgov ] && [ "$i" -lt 15 ]; do sleep 1; i=$((i + 1)); done
        test -e /dev/memgov || { echo "latency-ab: memgov did not start" >&2; cat "$out/run.log" >&2; exit 1; }
        sleep 3
        flags="--memgov --live-cache"
    fi
    args="--mode cache $flags --bytes $block --pool-blocks $((cache_bytes / block)) --cache-bytes $cache_bytes --keys $keys --requests $requests --interval-ms 20"
    ./cluster --fps 60 --frame-mib 1 --seconds $((seconds + 1)) > "$out/cluster.log" 2>&1 & pc=$!
    ./memory_workload $args --seed 1 > "$out/memory_workload.log" 2> "$out/memory_workload.err" & p1=$!
    ./map-tiles $args --seed 2 > "$out/map-tiles.log" 2> "$out/map-tiles.err" & p2=$!
    ./media-thumbs $args --seed 3 > "$out/media-thumbs.log" 2> "$out/media-thumbs.err" & p3=$!
    i=0
    while [ "$i" -lt "$seconds" ]; do
        echo "RAM $n $mode $(grep -m1 '^pages_free=' /proc/vm/stats | sed 's/^pages_free=\(0x[0-9a-f]*\).*/\1/')"
        sleep 1; i=$((i + 1))
    done
    wait $p1 $p2 $p3 $pc
    if [ "$mode" = on ]; then ./memgov-run stop >> "$out/run.log" 2>&1; i=0
        while [ -e /dev/memgov ] && [ "$i" -lt 15 ]; do sleep 1; i=$((i + 1)); done
    fi
    for app in memory_workload map-tiles media-thumbs; do
        log="$out/$app.log"
        p99=$(grep -o 'latency_p99_us=[0-9.]*' "$log" | cut -d= -f2)
        rps=$(grep -o 'throughput_rps=[0-9.]*' "$log" | cut -d= -f2)
        hits=$(grep -o 'cache_hits=[0-9]*' "$log" | cut -d= -f2)
        miss=$(grep -o 'cache_misses=[0-9]*' "$log" | cut -d= -f2)
        cap=$(grep -o 'cache_effective_capacity_bytes=[0-9]*' "$log" | cut -d= -f2)
        st=$(grep -o ' status=[a-z_]*' "$log" | head -1 | cut -d= -f2)
        conn=$(grep -o 'connected=[01]' "$out/$app.err" | tail -1 | cut -d= -f2)
        echo "LAT $n $mode $app ${p99:-nan} ${rps:-0} ${hits:-0} ${miss:-0} ${cap:-0} ${st:-none} ${conn:-0}"
    done
    cl=$(sed -n 's/^cluster: done frames=\([0-9]*\) missed=\([0-9]*\) alloc_fail=\([0-9]*\) late=\([0-9]*\).*/\1 \2 \3 \4/p' "$out/cluster.log" | tail -1)
    echo "FRM $n $mode ${cl:--1 -1 -1 -1}"
    sleep 2
}

n=1
while [ "$n" -le "$trials" ]; do
    if [ $((n % 2)) -eq 1 ]; then one "$n" off; one "$n" on; else one "$n" on; one "$n" off; fi
    n=$((n + 1))
done
stop_all
echo "END ok"

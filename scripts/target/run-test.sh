#!/bin/sh
# Generic, target-native A/B harness. The test command must stay in the foreground,
# wait for its own children and handle TERM. Only our own launcher/command are stopped.
set -u
umask 077
usage() { echo "Usage: $0 off|on|both TRIALS RUNTIME_DIR RESULTS_DIR COMMAND [ARGS...]" >&2; exit 2; }
[ "$#" -ge 5 ] || usage
mode=$1; trials=$2; runtime=$3; results=$4; shift 4
case "$mode" in off|on|both) ;; *) usage;; esac
case "$trials" in ''|*[!0-9]*) usage;; esac
[ "$trials" -ge 1 ] && [ "$trials" -le 50 ] || usage
[ "$(id -u)" = 0 ] || { echo 'Run as root on a dedicated QNX test target.' >&2; exit 2; }
if [ "$mode" != off ]; then
    runtime=$(cd "$runtime" && pwd) || exit 2
    for f in mango memgov memgov-guard memgov-agent memgov-supervisor memgovctl; do
        [ -x "$runtime/$f" ] || { echo "Missing executable: $runtime/$f" >&2; exit 2; }
    done
    policy=policy.conf; supervisor=supervisor.conf
    [ -r "$runtime/$policy" ] || policy=memgov-standalone.conf
    [ -r "$runtime/$supervisor" ] || supervisor=memgov-supervisor.conf
    for f in "$policy" "$supervisor"; do
        [ -r "$runtime/$f" ] || { echo "Missing configuration: $runtime/$f" >&2; exit 2; }
    done
fi
MANGO_PAYLOAD_DIR=${MANGO_PAYLOAD_DIR:-$(pwd)}
export MANGO_PAYLOAD_DIR
lock=${MANGO_TEST_LOCK:-${HOME:-/data/home/root}/.mango-test-runner.lock}
mkdir "$lock" || { echo "Cannot acquire $lock (held, stale, or filesystem unavailable); inspect before retrying." >&2; exit 3; }
launcher=''; workload=''; sampler=''
stop_pid() {
    if [ -n "$1" ]; then kill -TERM "$1" 2>/dev/null || :; wait "$1"; else return 0; fi
}
cleanup() {
    stop_pid "$sampler" >/dev/null 2>&1 || :
    stop_pid "$workload" >/dev/null 2>&1 || :
    stop_pid "$launcher" >/dev/null 2>&1 || :
    rmdir "$lock" 2>/dev/null || :
}
trap 'cleanup' EXIT
trap 'exit 130' HUP INT TERM
idle() {
    [ ! -e /dev/memgov ] && [ ! -e /dev/name/local/memgov-run ] || {
        echo 'Target has an existing MANGO runtime; refusing to alter it.' >&2; return 1;
    }
    # Detect the known independent repository benchmark runners as well as the runtime.
    # No name-based kills: an unrelated experiment is never stopped.
    snapshot=$(pidin ar) || return 1
    if printf '%s\n' "$snapshot" | awk '$2 ~ /(^|\/)(mango|memgov|memgov-run|memgov-guard|memgov-agent|memgov-supervisor|cluster|memory_workload|map-tiles|media-thumbs|latency-ab.sh|run-audit.sh)$/ || ($2 ~ /(^|\/)(sh|ksh)$/ && $3 ~ /(^|\/)(latency-ab.sh|run-audit.sh|run.sh)$/) {print; found=1} END {exit !found}'; then
        echo 'Target has an existing test/runtime; use an idle target.' >&2; return 1
    fi
    return 0
}
idle || exit 3
mkdir "$results" || exit 2
results=$(cd "$results" && pwd) || exit 2
printf 'trial,mode,workload_exit,runtime_exit,elapsed_seconds,result\n' > "$results/results.csv"
uname -a > "$results/kernel.txt"
printf 'mode=%s\ntrials=%s\n' "$mode" "$trials" > "$results/run.txt"
printf '%s\n' "$@" > "$results/command.txt"
overall=0
run_one() {
    n=$1; condition=$2; shift 2
    idle || return 3
    out="$results/$n-$condition"
    mkdir "$out" || return 2
    echo "START trial=$n mode=$condition"
    if [ "$condition" = on ]; then
        "$runtime/mango" --foreground -c "$runtime/$policy" -s "$runtime/$supervisor" -d "$out/rt" > "$out/runtime.log" 2>&1 &
        launcher=$!
        i=0
        while ! grep -q ': ready; local supervisor holds the lease' "$out/runtime.log"; do
            if ! kill -0 "$launcher" 2>/dev/null || [ "$i" -ge 45 ]; then
                echo "Runtime not ready; inspect $out/runtime.log" >&2
                stop_pid "$launcher" || :; launcher=''
                printf '%s,%s,-1,-1,0,ERROR\n' "$n" "$condition" >> "$results/results.csv"
                return 3
            fi
            sleep 1; i=$((i+1))
        done
        "$runtime/memgovctl" status > "$out/status-before.json" || return 3
    fi
    cat /proc/vm/stats > "$out/vm-before.txt"
    pidin mem > "$out/processes-before.txt"
    (
        trap 'exit 0' HUP INT TERM
        while :; do
            printf '%s ' "$(date +%s)"
            grep '^pages_free=' /proc/vm/stats
            sleep 1
        done
    ) > "$out/ram.txt" 2>&1 &
    sampler=$!
    start=$(date +%s)
    (
        cd "$out" || exit 2
        export MANGO_MODE="$condition" MANGO_TEST_DIR="$out" MANGO_TRIAL="$n" MANGO_RUNTIME_DIR="$runtime"
        exec "$@"
    ) > "$out/stdout.log" 2> "$out/stderr.log" &
    workload=$!
    wait "$workload"; rc=$?; workload=''
    elapsed=$(($(date +%s)-start))
    stop_pid "$sampler" >/dev/null 2>&1 || :; sampler=''
    cat /proc/vm/stats > "$out/vm-after.txt"
    pidin mem > "$out/processes-after.txt"
    grc=0
    if [ "$condition" = on ]; then
        "$runtime/memgovctl" status > "$out/status-after.json" || grc=1
        stop_pid "$launcher" || grc=1; launcher=''
    fi
    if [ -e /dev/memgov ] || [ -e /dev/name/local/memgov-run ]; then
        echo 'A governor remains active; aborting without stopping foreign processes.' >&2
        grc=1
    fi
    verdict=PASS
    if [ "$rc" -ne 0 ] || [ "$grc" -ne 0 ]; then verdict=FAIL; overall=1; fi
    printf '%s,%s,%s,%s,%s,%s\n' "$n" "$condition" "$rc" "$grc" "$elapsed" "$verdict" >> "$results/results.csv"
    echo "END trial=$n mode=$condition result=$verdict exit=$rc"
    [ "$grc" -eq 0 ] || return 3
    return 0
}
n=1
while [ "$n" -le "$trials" ]; do
    case "$mode" in
        both)
            if [ $((n%2)) -eq 1 ]; then first=off; second=on; else first=on; second=off; fi
            run_one "$n" "$first" "$@" || exit $?
            run_one "$n" "$second" "$@" || exit $?
            ;;
        *) run_one "$n" "$mode" "$@" || exit $? ;;
    esac
    n=$((n+1))
done
cat "$results/results.csv"
echo "Results: $results"
exit "$overall"

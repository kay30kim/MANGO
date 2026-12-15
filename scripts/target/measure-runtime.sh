#!/bin/sh
# Run in the standalone test directory on an idle target after test-memgov.ps1.
set -eu
umask 077
test ! -e /dev/memgov || { echo 'Stop memgov first.' >&2; exit 1; }
dir=measure-$$
mkdir "$dir"
./memgov-run -d "$dir" > "$dir/run.log" 2>&1 &
launcher=$!
trap 'kill -TERM "$launcher" 2>/dev/null || true; wait "$launcher" || true' EXIT
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do
    grep -q 'memgov-run: ready' "$dir/run.log" && break
    sleep 1
done
cat "$dir/run.log"
grep -q 'memgov-run: ready' "$dir/run.log"
sleep 3
pidin -F '%a %N' | while read -r id name; do
    case "$name" in
        memgov|memgov-guard|memgov-run|memgov-supervisor|memgov-agent)
            echo "$id $name"
            grep '^as_stats.map_private=' "/proc/$id/vmstat"
            ;;
    esac
done
pidin mem | grep memgov
for i in 1 2 3; do ./memgov-status-bench; done
./cluster --seconds 10 --fps 60 --frame-mib 4
kill -TERM "$launcher"
trap - EXIT
wait "$launcher"
test ! -e /dev/memgov

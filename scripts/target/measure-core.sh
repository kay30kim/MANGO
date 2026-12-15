#!/bin/sh
# From /data/home/root/memgov after a full test-memgov.ps1 deployment.
# No guard, agent, supervisor, Studio or network dependency during this workload.
set -eu
umask 077
test ! -e /dev/memgov || { echo 'Stop memgov first.' >&2; exit 1; }
dir=core-$$
mkdir "$dir"
cp ./mem-hog "$dir/media-indexer"
chmod 700 "$dir/media-indexer"
./memgov -c memgov-cockpit.conf -s "$dir/state" > "$dir/governor.log" 2>&1 &
core=$!
trap 'kill -TERM "$core" 2>/dev/null || true; wait "$core" || true' EXIT
sleep 1
kill -0 "$core"
./memgovctl status
"$dir/media-indexer" --mode leak --rate-mib 20 --seconds 10 > "$dir/leak.log" &
load=$!
./runtime-test/cluster --seconds 10 --fps 60 --frame-mib 4
wait "$load"
tail -3 "$dir/leak.log"
./memgovctl status
kill -TERM "$core"
trap - EXIT
wait "$core"
test ! -e /dev/memgov

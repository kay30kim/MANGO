#!/bin/sh
# @requires: cluster
# Sample workload adapter for run-test.sh. No Studio dependency.
set -eu
seconds=${1:-10}
case "$seconds" in ''|*[!0-9]*) exit 2;; esac
[ "$seconds" -ge 2 ] && [ "$seconds" -le 600 ] || exit 2
bin="${MANGO_PAYLOAD_DIR:?Set MANGO_PAYLOAD_DIR}/cluster"
"$bin" --fps 60 --frame-mib 1 --seconds "$seconds" > cluster.log 2>&1 &
child=$!
trap 'kill -TERM "$child" 2>/dev/null || :; wait "$child" || :; exit 130' HUP INT TERM
wait "$child"
trap - HUP INT TERM
cat cluster.log
awk '/^cluster: done / { for (i=1;i<=NF;i++) { split($i,a,"="); v[a[1]]=a[2] } }
END { exit !(v["frames"]+0>0 && v["missed"]=="0" && v["alloc_fail"]=="0" && v["late"]=="0") }' cluster.log

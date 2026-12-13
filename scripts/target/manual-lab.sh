#!/bin/sh
# The manual lab behind the studio's "Ask AI once" (docs/manual-demo.md): three cache applications that
# report request and cache health to memgov, and an optional memory load. Run as qnxuser on the target,
# with memgov started on config/memgov-multi.conf (it classifies the three applications).
#
#   manual-lab.sh apps       start safety-ui (critical), nav-cache (normal) and media-cache (background)
#                            in the background; logs in /tmp/manual-<name>.log
#   manual-lab.sh pressure   a 600 MiB step load for 30 s (pressure-load), in the foreground
#   manual-lab.sh stop       stop the applications and the load, and wait until they have exited
#
# The three applications are hard links to memory_workload (scripts\deploy.ps1 installs them in
# ~/memgov-lab), so each runs under its own program name and memgov applies its class. They are not the
# cockpit's nav-cache in ~/memgov-demo.
cd "$HOME/memgov-lab" || exit 1
case "$1" in
apps)
    for app in safety-ui:32 nav-cache:128 media-cache:192; do
        name=${app%%:*}
        blocks=${app#*:}
        ./$name --mode cache --memgov --live-cache --bytes 65536 --pool-blocks $blocks --cache-bytes $((blocks * 65536)) \
            --keys $blocks --requests 30000 --interval-ms 20 > /tmp/manual-$name.log 2>&1 &
        echo "$name started (pid $!, log /tmp/manual-$name.log)"
    done ;;
pressure)
    exec ./pressure-load --pattern step --base-mib 0 --peak-mib 600 --start-s 5 --hold-s 20 --seconds 30 --chunk-mib 1 --cooperative 0 ;;
stop)
    for name in safety-ui nav-cache media-cache pressure-load; do
        slay -s TERM "$name" >/dev/null 2>&1
    done
    i=0
    # pidin pads the names with spaces
    while pidin -F %N 2>/dev/null | grep -qE '^(safety-ui|nav-cache|media-cache|pressure-load) *$'; do
        if [ "$i" -ge 15 ]; then echo "Applications did not stop; inspect pidin." >&2; exit 1; fi
        sleep 1
        i=$((i + 1))
    done
    echo "Manual applications stopped." ;;
*)
    echo "usage: manual-lab.sh apps | pressure | stop" >&2
    exit 2 ;;
esac

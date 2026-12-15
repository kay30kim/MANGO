#!/bin/sh
# @requires: none
# Functional smoke test for the generic runner (not a performance benchmark).
set -eu
case "${MANGO_MODE:?}" in
    off) test ! -e /dev/memgov ;;
    on)
        test -e /dev/memgov
        "${MANGO_RUNTIME_DIR:?}/memgovctl" status
        ;;
    *) exit 2 ;;
esac
printf 'mode=%s trial=%s cwd=%s\n' "$MANGO_MODE" "$MANGO_TRIAL" "$PWD"
test "$PWD" = "$MANGO_TEST_DIR" || test "$(cd "$MANGO_TEST_DIR" && pwd -P)" = "$(pwd -P)"

#!/bin/bash
set -euo pipefail
export EX_TEST_CTL="$1" EX_TEST_BACKEND="$2"
shift 2
exec unshare --user --map-root-user --net -- /bin/bash -ec '
    ip link set lo up
    test "$(ls /sys/class/net)" = lo
    exec "$@"
' bash "$@"

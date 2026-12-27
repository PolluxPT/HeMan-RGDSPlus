#!/bin/sh
# Independent restore watcher: survives ordinary launcher crashes.
# Args: launcher pid, volume node, volume value, lower node, lower value
set -u
PID=${1:-}; VN=${2:-}; VV=${3:-}; LN=${4:-}; LV=${5:-}
case "$PID" in ''|*[!0-9]*) exit 1;; esac
[ "$PID" -gt 1 ] || exit 1
case "$VV" in *[!0-9]*) exit 1;; esac
case "$LV" in *[!0-9]*) exit 1;; esac
[ -n "$VV$LV" ] || exit 0
restore() {
    trap - TERM INT HUP
    if [ -n "$LV" ] && [ -w "$LN" ]; then printf '%s\n' "$LV" > "$LN" || :; fi
    if [ -n "$VV" ] && [ -w "$VN" ]; then printf '%s\n' "$VV" > "$VN" || :; fi
}
trap 'restore; exit 0' TERM INT
trap '' HUP
while kill -0 "$PID" 2>/dev/null; do sleep 1; done
restore

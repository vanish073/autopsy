#!/bin/bash
# How many events per second does Autopsy take without losing any?
#
#   sudo tools/event_rate.sh [PAIRS...]     default: 2 4 8 16 32
#
# `storm` wakes and switches threads as fast as it can. With more pairs of threads come
# more events. Three runs of 3 seconds each; a lost event is counted and shown.
set -u
cd "$(dirname "$0")/.."
autopsy=${AUTOPSY:-build/autopsy}
[ $# -gt 0 ] || set -- 2 4 8 16 32
[ "$(id -u)" -eq 0 ] || { echo "needs root: sudo $0 ..." >&2; exit 2; }
printf '%8s %4s %12s %12s\n' pairs run "events/s" lost
for pairs in "$@"; do
    for run in 1 2 3; do
        text=$("$autopsy" -- build/storm "$pairs" 3000 2>&1)
        events=$(awk '/events received/ { print $NF }' <<<"$text")
        lost=$(awk '/lost:/ { n += $NF } END { print n + 0 }' <<<"$text")
        [ -n "$events" ] || { echo "no result with $pairs pairs:" >&2; tail -3 <<<"$text" >&2; exit 1; }
        printf '%8s %4s %12d %12d\n' "$pairs" $run $((events / 3)) "$lost"
    done
done

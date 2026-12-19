#!/bin/sh
# Run `pattern` while perf records every scheduler event, so that two
# independent witnesses measure the same run: pattern reads the kernel's
# schedstat counters, and sched_summary.py adds up perf's raw events.
#
#   sudo tools/perf_check.sh solo|contend [core]
#
# perf is used only as a recorder. Its own `perf sched latency` report cannot
# be trusted here: see bugs.md, B12 and B13.
#
# The events cover each thread's whole life, so they include a little start-up
# and shut-down that pattern leaves out. The main thread is listed too.
set -eu

[ "$(id -u)" -eq 0 ] || { echo "run this with sudo" >&2; exit 1; }
[ $# -ge 1 ] || { echo "usage: sudo $0 solo|contend [core]" >&2; exit 2; }

root=$(cd "$(dirname "$0")/.." && pwd)
# /usr/bin/perf is a wrapper that refuses the WSL kernel (bugs.md, B1).
perf=$(ls /usr/lib/linux-tools-*/perf 2>/dev/null | sort -V | tail -1)
[ -x "$perf" ] || { echo "no perf found under /usr/lib/linux-tools-*" >&2; exit 1; }

dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT

"$perf" record -q -a -m 1024 -o "$dir/data" \
    -e sched:sched_switch -e sched:sched_wakeup -e sched:sched_wakeup_new \
    -- "$root/build/pattern" "$@"
# Two steps, not a pipe: a pipe would hide a failure of `perf script`.
"$perf" script -i "$dir/data" --ns --show-lost-events -F time,event,trace > "$dir/events"

echo
echo "the same run, added up from perf's raw events:"
python3 "$root/tools/sched_summary.py" pattern < "$dir/events" || {
    status=$?
    echo "first raw lines, for debugging:" >&2
    head -5 "$dir/events" >&2
    exit $status
}

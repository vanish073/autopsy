#!/bin/bash
# What does watching a program cost it? The same load with and without Autopsy.
#
#   sudo tools/overhead.sh [-n ROUNDS] [RATE...]     default: 12 rounds at 500 2000 8000 max
#
# RATE is in requests per second; "max" sends as fast as the server can answer.
# A round is three runs: without, with, and without again. The two without should
# be equal; how far they differ is the noise of this machine, and the table shows it.
# The order changes every round, so that a slow drift hits all three alike. The server has
# CPUs 2-7 to itself, the load generator 8-11, Autopsy's own threads 0-1. Every
# session keeps its files in a new folder under build/overhead.
set -u
cd "$(dirname "$0")/.."
autopsy=${AUTOPSY:-build/autopsy}
rounds=12
if [ "${1:-}" = -n ]; then rounds=${2:-}; shift 2 || exit 2; fi
case $rounds in '' | 0 | *[!0-9]*) echo "ROUNDS must be a whole number" >&2; exit 2 ;; esac
[ $# -gt 0 ] || set -- 500 2000 8000 max
for rate in "$@"; do
    case $rate in max) ;; '' | 0 | *[!0-9]*) echo "RATE must be a whole number or max" >&2; exit 2 ;; esac
done
[ "$(id -u)" -eq 0 ] || { echo "needs root: sudo $0 ..." >&2; exit 2; }
mkdir -p build/overhead
out=$(mktemp -d "build/overhead/$(date +%m%d-%H%M)-XXX") || exit 1
chmod 755 "$out"
finish() {
    local status=$? left
    trap - EXIT
    left=$(jobs -p)
    [ -z "$left" ] || kill $left 2>/dev/null
    wait 2>/dev/null
    [ -z "${SUDO_USER:-}" ] || chown -R "$SUDO_USER:" "$out"
    exit $status
}
trap finish EXIT
trap 'exit 130' INT TERM

calm() {
    local i busy told=
    for i in $(seq 1000); do
        # Nothing of ours runs now. The others may use up to 15% of all CPUs
        # (BUSY_LIMIT changes that, for trying the script out).
        busy=$({ head -1 /proc/stat; sleep 1; head -1 /proc/stat; } | awk '{ all = 0; for (i = 2; i <= 9; i++) all += $i; idle = $5 + $6
            if (NR == 1) { a = all; b = idle } else print int(100 * (1 - (idle - b) / (all - a))) }')
        [ "$busy" -lt "${BUSY_LIMIT:-15}" ] && build/clockcheck 1 >/dev/null && return 0
        [ -n "$told" ] || { echo "waiting: other programs use $busy% of all CPUs, or the clock is being corrected" >&2; told=1; }
        sleep 3
    done
    echo "the machine did not calm down within an hour" >&2
    return 1
}

# one without|with|again RATE FILE
one() {
    local how=$1 rate=$2 f=$3 seconds=6 watched load status
    local server=(taskset -c 2-7 build/server --until-idle --truth "$f.truth")
    # 100,000 a second is far more than the server can do, so it is never idle.
    if [ "$rate" = max ]; then rate=100000 seconds=1; fi
    : >"$f.client"
    if [ "$how" = with ]; then
        taskset -c 0-1 timeout 90 "$autopsy" -m build/server -t 1 -c "$f.csv" -- "${server[@]}" >"$f.txt" 2>&1 &
    else
        timeout 90 "${server[@]}" >"$f.txt" 2>&1 &
    fi
    watched=$!
    taskset -c 8-11 timeout 60 build/loadgen --rate "$rate" --seconds $seconds --out "$f.client" >"$f.load" 2>&1 &
    load=$!
    wait $load
    if [ ! -s "$f.client" ]; then kill -TERM $watched 2>/dev/null; wait; return 99; fi
    wait $watched; status=$?
    return $status
}

for rate in "$@"; do
    useless=0 n=1
    while [ $n -le "$rounds" ]; do
        case $((n % 6)) in
        1) order="without with again" ;; 2) order="again with without" ;; 3) order="with without again" ;;
        4) order="without again with" ;; 5) order="with again without" ;; 0) order="again without with" ;;
        esac
        calm || exit 1
        good=1
        for how in $order; do
            one $how "$rate" "$out/$rate-$how-$n"; status=$?
            # 3: the clock was corrected meanwhile, or events were lost. Lost
            # events are a result, not a reason to look away: the table counts them.
            if [ $status -eq 3 ] && ! grep -q '^INVALID' "$out/$rate-$how-$n.txt"; then status=0; fi
            case $status in 0 | 4) ;; 3 | 99) good=0; break ;; *) echo "$rate $how: status $status, see $out" >&2; exit 1 ;; esac
        done
        if [ $good -eq 1 ]; then
            echo "$rate: round $n of $rounds done" >&2
            n=$((n + 1))
        else
            useless=$((useless + 1))
            echo "$rate: round $n was useless (clock or load), again" >&2
            [ $useless -le $((rounds * 2)) ] || { echo "too many useless rounds" >&2; exit 1; }
        fi
    done
    echo $useless >"$out/$rate-useless"
done
echo
python3 tools/overhead.py "$out" "$@"

#!/bin/bash
# Injects every fault, lets Autopsy explain it, and prints how much was right.
#
#   sudo tools/accuracy.sh [-n RUNS] [FAULT...]     default: 5 runs of each fault
#
# Faults: sleep signal timeout lock pagefault fsync read loss quota hog
#
# fsync and read use tools/slow_disk.sh, loss uses tools/lossy_net.sh, quota uses
# a temporary control group. All of it is taken away at the end. A run that Autopsy
# itself calls INVALID or INCOMPLETE does not count and is repeated, and so is one in
# which the load never reached the server because the machine stood still; the table
# says how many there were. Every session keeps its files in a new folder under
# build/accuracy.
set -u
cd "$(dirname "$0")/.."
all="sleep signal timeout lock pagefault fsync read loss quota hog"
runs=5
if [ "${1:-}" = -n ]; then runs=${2:-}; shift 2 || exit 2; fi
case $runs in '' | 0 | *[!0-9]*) echo "RUNS must be a whole number" >&2; exit 2 ;; esac
[ $# -gt 0 ] || set -- $all
for fault in "$@"; do
    case " $all " in *" $fault "*) ;; *) echo "unknown fault '$fault'; there are: $all" >&2; exit 2 ;; esac
done
[ "$(id -u)" -eq 0 ] || { echo "needs root: sudo $0 ..." >&2; exit 2; }
mkdir -p build/accuracy
out=$(mktemp -d "build/accuracy/$(date +%m%d-%H%M)-XXX") || exit 1
chmod 755 "$out"

disk_up= net_up=
cleanup() {
    local status=$?
    trap - EXIT
    local jobs_left; jobs_left=$(jobs -p)
    [ -z "$jobs_left" ] || kill $jobs_left 2>/dev/null
    wait 2>/dev/null
    [ -z "$disk_up" ] || tools/slow_disk.sh down || status=5
    [ -z "$net_up" ] || tools/lossy_net.sh down || status=5
    [ -z "${SUDO_USER:-}" ] || chown -R "$SUDO_USER:" "$out"
    [ $status -ne 5 ] || echo "CLEANUP FAILED, see above" >&2
    exit $status
}
trap cleanup EXIT
trap 'exit 130' INT TERM

calm_clock() {  # Windows corrects the clock now and then; wait until it is done
    local i
    for i in $(seq 100); do build/clockcheck 2 >/dev/null && return 0; sleep 2; done
    echo "the clock did not settle within several minutes" >&2
    return 1
}

# one FAULT FILE: a single run; returns Autopsy's exit status
one() {
    local fault=$1 f=$2 rate=100 seconds=5 autopsy=() server=(build/server --until-idle --truth "$2.truth") inside=()
    case $fault in
    sleep | signal | timeout) rate=500; server+=(--inject "$fault=50ms@5%") ;;
    lock) rate=500; server+=(--inject lock=50ms@1% --holds "$f.holds") ;;
    pagefault) server+=(--inject pagefault@40%) ;;
    fsync | read) server+=(--inject "$fault@40%" --dir build/slow-disk) ;;
    loss) server+=(--inject call@60%); inside=(tools/lossy_net.sh run) ;;
    quota) rate=270; server=(systemd-run --scope --quiet -p CPUQuota=30% "${server[@]}" --work-us 1000); autopsy=(-m build/server) ;;
    hog) rate=60; server=(taskset -c 2,3 "${server[@]}" --work-us 6000); autopsy=(-m build/server) ;;
    esac
    [ "$fault" != loss ] || "${inside[@]}" timeout 90 build/server --port 7272 --work-us 3000 --until-idle >"$f.backend" 2>&1 &
    [ "$fault" != hog ] || build/hog --cpus 2,3 --seconds 11 >/dev/null &
    "${inside[@]}" timeout 60 build/loadgen --rate $rate --seconds $seconds --out "$f.client" >"$f.load" 2>&1 &
    local load=$!
    "${inside[@]}" timeout 80 build/autopsy "${autopsy[@]}" -t 1 -c "$f.csv" -l "$f.blame" -- "${server[@]}" >"$f.txt" 2>&1 &
    local watched=$! status
    # Without clients the server would wait for ever.
    wait $load
    if [ ! -s "$f.client" ]; then kill -TERM $watched 2>/dev/null; wait; return 99; fi
    wait $watched; status=$?
    wait
    return $status
}

for fault in "$@"; do
    if [ "$fault" = fsync ] || [ "$fault" = read ]; then
        [ -n "$disk_up" ] || { tools/slow_disk.sh up 20 || exit 1; disk_up=1; }
    elif [ "$fault" = loss ]; then
        [ -n "$net_up" ] || { tools/lossy_net.sh up 5 || exit 1; net_up=1; }
    fi
    good=0 refused=0 stuck=0
    while [ $good -lt "$runs" ]; do
        calm_clock || exit 1
        f=$out/$fault-$((good + 1))
        : >"$f.client"  # so that an earlier try cannot be mistaken for this one
        one "$fault" "$f"; status=$?
        case $status in
        0 | 4) good=$((good + 1)); echo "$fault: run $good of $runs done" >&2 ;;
        99) stuck=$((stuck + 1)); echo "$fault: the load never reached the server, again" >&2 ;;
        3) refused=$((refused + 1)); echo "$fault: Autopsy refused its own run, again" >&2 ;;
        *) echo "$fault: failed with status $status, see $f.txt" >&2; exit 1 ;;
        esac
        [ $((refused + stuck)) -le $((runs * 3)) ] || { echo "$fault: too many useless runs" >&2; exit 1; }
    done
    echo "$refused $stuck" >"$out/$fault-refused"
done
echo
python3 tools/accuracy.py "$out" "$@"

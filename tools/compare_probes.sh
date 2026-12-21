#!/bin/bash
# Which version of Autopsy has the cheapest probes? Runs them in turn under the same load
# and lets the kernel time each probe (see probecost.cpp).
#
#   sudo tools/compare_probes.sh [-n ROUNDS] [-r RATE] AUTOPSY...     default: 5 rounds at max
#
# Prints the median cost for one request, all probes together, and for one call of the
# probes that cost the most. The trap that leads into a request probe is NOT included:
# for that, and for what the user feels, use overhead.sh.
set -u
cd "$(dirname "$0")/.."
rounds=5 rate=max
while getopts n:r: option; do
    case $option in n) rounds=$OPTARG ;; r) rate=$OPTARG ;; *) exit 2 ;; esac
done
shift $((OPTIND - 1))
case $rounds in '' | 0 | *[!0-9]*) echo "ROUNDS must be a whole number" >&2; exit 2 ;; esac
case $rate in max) ;; '' | 0 | *[!0-9]*) echo "RATE must be a whole number or max" >&2; exit 2 ;; esac
[ $# -gt 0 ] || { echo "which versions? give the program files" >&2; exit 2; }
[ "$(id -u)" -eq 0 ] || { echo "needs root: sudo $0 ..." >&2; exit 2; }
out=$(mktemp -d) || exit 1
trap 'left=$(jobs -p); [ -z "$left" ] || kill $left 2>/dev/null; wait 2>/dev/null' EXIT
trap 'exit 130' INT TERM
seconds=5 per_second=$rate
# See overhead.sh: one second's worth keeps the server busy for several.
[ "$rate" != max ] || { seconds=1; per_second=100000; }

for round in $(seq "$rounds"); do
    for ((i = 0; i < $#; i++)); do
        which=$(((i + round) % $# + 1))
        taskset -c 0-1 timeout 90 "${!which}" -m build/server -t 1 -- \
            taskset -c 2-7 build/server --until-idle >"$out/log" 2>&1 &
        watched=$!
        taskset -c 8-11 timeout 60 build/loadgen --rate "$per_second" --seconds $seconds --out "$out/client" >/dev/null 2>&1 &
        sleep 1.5
        build/probecost 2 >"$out/$which.$round" || { tail -5 "$out/log" >&2; exit 1; }
        wait $!
        wait $watched; status=$?
        case $status in 0 | 3 | 4) ;; *) echo "${!which}: status $status" >&2; tail -5 "$out/log" >&2; exit 1 ;; esac
    done
done
[ $# -lt 2 ] || echo "($rounds rounds at $rate requests per second, medians)"
python3 - "$out" "$rounds" "$@" <<'P'
import os, statistics, sys
out, rounds, names = sys.argv[1], int(sys.argv[2]), sys.argv[3:]
shown = ["on_switch", "on_wakeup", "on_waking", "on_request_sta", "on_request_end"]
print(f"{'':24}{'per request':>12}{'lowest..highest':>18}" + "".join(f"{p.replace('on_', ''):>13}" for p in shown))
for i, name in enumerate(names, 1):
    per_request, each = [], {p: [] for p in shown}
    for r in range(1, rounds + 1):
        rows = [line.split() for line in open(f"{out}/{i}.{r}").read().splitlines()[1:]]
        total = sum(float(x[-1]) for x in rows if x[0] != "all") * 1e6
        starts = next((int(x[1]) for x in rows if x[0].startswith("on_request_sta")), 0)
        if starts:
            per_request.append(total / starts)
        for x in rows:
            for p in shown:
                if x[0].startswith(p):
                    each[p].append(int(x[2]))
    if not per_request:
        print(f"{os.path.basename(name)[-24:]:24} no requests seen"); continue
    spread = f"{min(per_request):,.0f}..{max(per_request):,.0f}"
    print(f"{os.path.basename(name)[-24:]:24}{statistics.median(per_request):>9,.0f} ns{spread:>18}"
          + "".join(f"{statistics.median(v):>10,.0f} ns" if v else f"{'-':>13}" for v in each.values()))
P

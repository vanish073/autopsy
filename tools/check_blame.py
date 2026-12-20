#!/usr/bin/env python3
"""Does Autopsy blame the right thread for lock waits?

usage: check_blame.py TRUTH.csv HOLDS.csv REQUESTS.csv BLAME.csv

TRUTH and HOLDS come from the server (--truth, --holds), REQUESTS and BLAME
from Autopsy (-c, -l). The server must have run with --inject lock=...
"""
import bisect
import csv
import statistics
import sys


def rows(path):
    return list(csv.DictReader(open(path)))


def main():
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    truth = {int(r["id"]): r for r in rows(sys.argv[1])}
    holds = sorted((int(r["begin_ns"]), int(r["end_ns"]), int(r["tid"])) for r in rows(sys.argv[2]))
    found = {int(r["id"]): r for r in rows(sys.argv[3])}
    blame = [(int(r["request"]), int(r["begin_ns"]), int(r["end_ns"]), int(r["other_tid"]))
             for r in rows(sys.argv[4]) if r["kind"] == "held"]
    failed = 0

    def check(ok, text):
        nonlocal failed
        print(("ok      " if ok else "FAILED  ") + text)
        failed += not ok

    check(all(a[1] <= b[0] for a, b in zip(holds, holds[1:])),
          f"the server's log is sound: {len(holds)} holds of one lock, never two at once")

    # Lock time. The server's stopwatch runs until lock() returns, so it also
    # covers the time between the wakeup and getting a CPU. Autopsy lists that as
    # runnable. So: nearly every wait must match as it stands, and every one
    # must match once the reported wait for a CPU is allowed for.
    errors, unexplained = [], []
    for i, r in found.items():
        true = int(truth[i]["fault_ns"])
        if true >= 1_000_000:
            diff = int(r["lock_ns"]) - true
            errors.append(100 * diff / true)
            unexplained.append(100 * min(0, diff + int(r["runnable_ns"])) / true if diff < 0 else 100 * diff / true)
    over = sum(abs(e) > 10 for e in errors)
    check(bool(errors) and over <= 0.05 * len(errors),
          f"lock time of {len(errors)} requests that waited 1 ms or more: median error "
          f"{statistics.median(errors):+.2f}%, worst {max(errors, key=abs):+.2f}%, {over} over 10%")
    check(bool(errors) and max(map(abs, unexplained)) <= 10,
          f"the same, allowing for the wait for a CPU afterwards: worst {max(unexplained, key=abs, default=0):+.2f}%")

    # Blame. Between two holds the lock is free for a moment, while the next
    # thread wakes up, so "who held it at this instant?" often has no answer.
    # The logged holder of a stretch is the thread that held it longest.
    starts = [h[0] for h in holds]

    def held_during(begin, end):
        """How long each thread held the lock between begin and end."""
        time, k = {}, max(0, bisect.bisect_right(starts, begin) - 1)
        while k < len(holds) and holds[k][0] < end:
            shared = min(end, holds[k][1]) - max(begin, holds[k][0])
            if shared > 0:
                time[holds[k][2]] = time.get(holds[k][2], 0) + shared
            k += 1
        return time

    right = time_right = time_wrong = 0
    for _, b, e, tid in blame:
        time = held_during(b, e)
        right += bool(time) and max(time, key=time.get) == tid
        time_right += time.get(tid, 0)
        time_wrong += sum(v for t, v in time.items() if t != tid)
    time_all = sum(e - b for _, b, e, _ in blame)
    check(bool(blame) and right >= 0.95 * len(blame),
          f"{right} of {len(blame)} blamed stretches name the logged holder ({100 * right / max(1, len(blame)):.1f}%)")
    check(time_right >= 0.95 * (time_right + time_wrong),
          f"{100 * time_right / max(1, time_right + time_wrong):.2f}% of the time somebody held it, it was the blamed thread")
    print(f"        (of all blamed time: {100 * time_right / max(1, time_all):.2f}% right, "
          f"{100 * time_wrong / max(1, time_all):.2f}% another thread, "
          f"{100 * (time_all - time_right - time_wrong) / max(1, time_all):.2f}% the lock was free, being handed over)")

    # For comparison: blame each whole wait on the thread that ended it.
    waits = []
    for request, b, e, tid in blame:
        if waits and waits[-1][0] == request and waits[-1][2] == b:
            waits[-1] = (request, waits[-1][1], e, tid)
        else:
            waits.append((request, b, e, tid))
    simple = sum(held_during(b, e).get(tid, 0) for _, b, e, tid in waits)
    print(f"        (blaming only the thread that did the waking: {100 * simple / max(1, time_all):.2f}% right)")
    print("blame: " + ("ok" if not failed else f"{failed} check(s) failed"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

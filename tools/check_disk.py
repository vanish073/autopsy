#!/usr/bin/env python3
"""Is time spent waiting for the disk reported as such?

usage: check_disk.py TRUTH.csv REQUESTS.csv

The server must have run with --inject fsync@N% or read@N%. Its stopwatch
around the call also contains the CPU time the call itself used, which it
measures separately, and any wait for a CPU afterwards, which it cannot see.
"""
import csv
import statistics
import sys


def rows(path):
    return {int(r["id"]): {k: int(v) for k, v in r.items()} for r in csv.DictReader(open(path))}


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    truth, found = rows(sys.argv[1]), rows(sys.argv[2])
    failed = 0

    def check(ok, what):
        nonlocal failed
        print(("ok      " if ok else "FAILED  ") + what)
        failed += not ok

    strict, allowed = [], []
    for i, r in found.items():
        t = truth[i]
        true = t["fault_ns"] - t["fault_cpu_ns"]
        if not t["hit"] or true < 1_000_000:
            continue
        diff = r["disk_ns"] - true
        strict.append(100 * diff / true)
        allowed.append(100 * (min(0, diff + r["runnable_ns"]) if diff < 0 else diff) / true)
    if len(strict) < 20:
        sys.exit(f"only {len(strict)} waits of 1 ms or more: too few to judge by")
    for name, errors, share in (("disk time", strict, 0.05), ("the same, allowing for the wait for a CPU", allowed, 0.01)):
        over = sum(abs(e) > 10 for e in errors)
        check(over <= share * len(errors), f"{name}, {len(errors)} waits of 1 ms or more: median error "
              f"{statistics.median(errors):+.2f}%, worst {max(errors, key=abs):+.2f}%, {over} over 10%")
    total_true = sum(t["fault_ns"] - t["fault_cpu_ns"] for i, t in truth.items() if t["hit"] and i in found)
    total = sum(r["disk_ns"] for i, r in found.items() if truth[i]["hit"])
    check(abs(total - total_true) <= 0.1 * total_true,
          f"all of it together: {total / 1e6:.1f} ms of {total_true / 1e6:.1f} ms ({100 * (total - total_true) / total_true:+.2f}%)")
    others = [r["disk_ns"] for i, r in found.items() if not truth[i]["hit"]]
    check(sum(others) == 0, f"no disk time in the {len(others)} slow requests that did not use the disk")
    print("disk: " + ("ok" if not failed else f"{failed} check(s) failed"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

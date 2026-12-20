#!/usr/bin/env python3
"""Is time lost to a CPU quota reported as such?

usage: check_quota.py TRUTH.csv AUTOPSY.txt REQUESTS.csv

AUTOPSY.txt is what Autopsy printed, including the server's own line about
cpu.stat. The server must not sleep or wait for locks (no --inject), so that
"wall time minus CPU time" is the time it waited for a CPU.
"""
import csv
import re
import statistics
import sys


def rows(path):
    return {int(r["id"]): {k: int(v) for k, v in r.items()} for r in csv.DictReader(open(path))}


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    truth, text, found = rows(sys.argv[1]), open(sys.argv[2]).read(), rows(sys.argv[3])
    failed = 0

    def check(ok, what):
        nonlocal failed
        print(("ok      " if ok else "FAILED  ") + what)
        failed += not ok

    kernel = re.search(r"cpu.stat says: .* in (\d+) periods, paused for ([\d.]+) ms", text)
    ours = re.search(r"paused (\d+) times, and CPUs it wanted stood still for it for ([\d.]+) ms", text)
    if not kernel or not ours:
        sys.exit("no quota pauses in this run")
    a, b = float(ours[2]), float(kernel[2])
    if b < 10:
        sys.exit(f"only {b} ms of quota pauses in this run: too little to judge by")
    check(abs(a - b) <= 0.1 * b, f"paused, summed over CPUs: autopsy {a:.1f} ms, cpu.stat {b:.1f} ms ({100 * (a - b) / b:+.2f}%)")

    waits = []  # (true wait, reported wait, reported quota)
    for i, r in found.items():
        t = truth[i]
        waits.append((t["end_ns"] - t["start_ns"] - t["cpu_ns"], r["runnable_ns"], r["quota_ns"]))
    big = [w for w in waits if w[0] >= 1_000_000]
    errors = [100 * (r - t) / t for t, r, _ in big]
    over = sum(abs(e) > 10 for e in errors)
    check(bool(big) and over <= 0.05 * len(big),
          f"waiting for a CPU, {len(big)} requests of 1 ms or more: median error {statistics.median(errors):+.2f}%, "
          f"worst {max(errors, key=abs):+.2f}%, {over} over 10%")
    print(f"        of all waiting in slow requests, {100 * sum(q for *_, q in waits) / max(1, sum(r for _, r, _ in waits)):.1f}% "
          "is put down to the quota")
    check(all(q <= r for _, r, q in waits), "the quota is never blamed for more than the whole wait")
    print("quota: " + ("ok" if not failed else f"{failed} check(s) failed"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

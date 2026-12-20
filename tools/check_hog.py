#!/usr/bin/env python3
"""Is time lost to a noisy neighbour put down to that neighbour?

usage: check_hog.py TRUTH.csv REQUESTS.csv BLAME.csv

The server and `hog` must have been tied to the same CPUs. Each hog thread is
named after its CPU, so waiting on CPU 2 may be blamed on "hog-2", never on
"hog-3". The server must not sleep or wait for locks (no --inject).
"""
import collections
import csv
import statistics
import sys


def rows(path):
    return list(csv.DictReader(open(path)))


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    truth = {int(r["id"]): {k: int(v) for k, v in r.items()} for r in rows(sys.argv[1])}
    found = {int(r["id"]): {k: int(v) for k, v in r.items()} for r in rows(sys.argv[2])}
    failed = 0

    def check(ok, what):
        nonlocal failed
        print(("ok      " if ok else "FAILED  ") + what)
        failed += not ok

    errors = []
    for i, r in found.items():
        t = truth[i]
        true = t["end_ns"] - t["start_ns"] - t["cpu_ns"]
        if true >= 1_000_000:
            errors.append(100 * (r["runnable_ns"] - true) / true)
    over = sum(abs(e) > 10 for e in errors)
    check(bool(errors) and over <= 0.05 * len(errors),
          f"waiting for a CPU, {len(errors)} requests of 1 ms or more: median error "
          f"{statistics.median(errors or [0]):+.2f}%, worst {max(errors, key=abs, default=0):+.2f}%, {over} over 10%")
    check(sum(r["quota_ns"] for r in found.values()) == 0, "nothing is put down to a CPU quota")

    time, wrong = collections.Counter(), 0
    for r in rows(sys.argv[3]):
        if r["kind"] not in ("behind", "free", "quota"):
            continue
        length, name = int(r["end_ns"]) - int(r["begin_ns"]), r["other_name"]
        who = ("the CPU was free" if r["kind"] == "free" else "its own threads" if r["other_tid"] != "0"
               else "the hogs" if name.startswith("hog-") else "not known" if not name else "other programs")
        time[who] += length
        wrong += name.startswith("hog-") and name != "hog-" + r["cpu"]
    total = sum(time.values())
    check(wrong == 0, "no hog is named for a CPU it does not run on")
    check(time["the hogs"] > 0 and time["not known"] == 0, "the hogs are named, and nobody is left unnamed")
    for who, ns in time.most_common():
        print(f"        {100 * ns / total:5.1f}%  behind {who}" if who != "the CPU was free" else f"        {100 * ns / total:5.1f}%  {who}")
    print("hog: " + ("ok" if not failed else f"{failed} check(s) failed"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

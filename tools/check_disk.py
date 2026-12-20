#!/usr/bin/env python3
"""Is time spent waiting for the disk (or a page, or the network) reported as such?

usage: check_disk.py TRUTH.csv REQUESTS.csv [COLUMN]

The server must have run with --inject fsync@N% or read@N%. COLUMN is
network_ns for call@N%, and page_fault_ns+no_call_ns for pagefault@N%: a thread
that touches memory waits for the disk or for the program's memory map.

The true time is worked out without Autopsy: the server's stopwatch around the
call, minus the CPU time used in it, minus the time the kernel says the thread
waited for a CPU in it.
"""
import csv
import statistics
import sys


def rows(path):
    return {int(r["id"]): {k: int(v) for k, v in r.items()} for r in csv.DictReader(open(path))}


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit(__doc__)
    truth, found = rows(sys.argv[1]), rows(sys.argv[2])
    column = sys.argv[3] if len(sys.argv) == 4 else "disk_ns"
    columns = column.split("+")
    failed = 0

    def check(ok, what):
        nonlocal failed
        print(("ok      " if ok else "FAILED  ") + what)
        failed += not ok

    def blocked(t):
        return t["fault_ns"] - t["fault_cpu_ns"] - t["fault_queue_ns"]

    errors = []
    for i, r in found.items():
        true = blocked(truth[i])
        if truth[i]["hit"] and true >= 1_000_000:
            errors.append(100 * (sum(r[c] for c in columns) - true) / true)
    if len(errors) < 20:
        sys.exit(f"only {len(errors)} waits of 1 ms or more: too few to judge by")
    over = sum(abs(e) > 10 for e in errors)
    check(over <= 0.05 * len(errors), f"time waited, {len(errors)} requests of 1 ms or more: median error "
          f"{statistics.median(errors):+.2f}%, worst {max(errors, key=abs):+.2f}%, {over} over 10%")
    total_true = sum(blocked(t) for i, t in truth.items() if t["hit"] and i in found)
    total = sum(sum(r[c] for c in columns) for i, r in found.items() if truth[i]["hit"])
    check(abs(total - total_true) <= 0.1 * total_true,
          f"all of it together: {total / 1e6:.1f} ms of {total_true / 1e6:.1f} ms ({100 * (total - total_true) / total_true:+.2f}%)")
    others = [r[columns[0]] for i, r in found.items() if not truth[i]["hit"]]
    check(sum(others) == 0, f"none of it in the {len(others)} slow requests without the fault")
    if "page_fault_ns" in columns:
        pages = sum(t["major_faults"] for i, t in truth.items() if i in found)
        print(f"        ({pages} pages were loaded from the disk, says the kernel)")
    print(column + ": " + ("ok" if not failed else f"{failed} check(s) failed"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

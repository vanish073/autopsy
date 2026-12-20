#!/usr/bin/env python3
"""Compare Autopsy's slow requests (-c file) with what the server says happened.

usage: check_requests.py TRUTH.csv AUTOPSY.csv SLOW_MS
"""
import csv
import statistics
import sys

LIMIT = 0.01   # 1%, for anything of 10 ms or more
BIG = 10e6     # ns
EDGE = 200e3   # ns; requests this close to the threshold may fall on either side


def read(path):
    rows = list(csv.DictReader(open(path)))
    table = {int(r["id"]): {k: int(v) for k, v in r.items()} for r in rows}
    if len(table) != len(rows):
        sys.exit(f"{path}: a request id appears twice")
    return table


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    truth, found, slow_ns = read(sys.argv[1]), read(sys.argv[2]), float(sys.argv[3]) * 1e6
    failed = 0

    def check(ok, text):
        nonlocal failed
        print(("ok      " if ok else "FAILED  ") + text)
        failed += not ok

    def lasted(i):
        return truth[i]["end_ns"] - truth[i]["start_ns"]

    must = {i for i in truth if lasted(i) >= slow_ns}
    may = {i for i in truth if lasted(i) >= slow_ns - EDGE}
    check(must <= found.keys(), f"all {len(must)} slow requests were found")
    check(found.keys() <= may, f"no fast request was reported ({len(truth) - len(must)} were fast)")
    both = sorted(found.keys() & truth.keys())
    check(bool(both), "there is something to compare")
    if not both:
        return 1

    check(all(found[i]["trusted"] == 1 for i in both), "Autopsy trusts every one of them")
    check(all(sum(found[i][k] for k in ("on_cpu_ns", "runnable_ns", "blocked_ns", "unknown_ns"))
              == found[i]["end_ns"] - found[i]["begin_ns"] for i in both),
          "each adds up to its total exactly, to the nanosecond")
    check(all(found[i]["tid"] == truth[i]["tid"] for i in both), "each is on the right thread")
    # The probes sit just outside the server's own stopwatch.
    check(all(found[i]["begin_ns"] <= truth[i]["start_ns"] and found[i]["end_ns"] >= truth[i]["end_ns"]
              for i in both), "each starts before and ends after the server's own measurement")

    def compare(name, ours, true):
        """Largest error; only values of 10 ms or more have to be within 1%."""
        errors = [(ours(i) - true(i), true(i)) for i in both]
        big = [abs(e) / t for e, t in errors if t >= BIG]
        us = [e / 1e3 for e, _ in errors]
        check(all(b <= LIMIT for b in big),
              f"{name}: {len(big)} of 10 ms or more, worst error {100 * max(big, default=0):.3f}%"
              f"   (all {len(us)}: median {statistics.median(us):+.1f} us, from {min(us):+.1f} to {max(us):+.1f})")

    compare("total time", lambda i: found[i]["end_ns"] - found[i]["begin_ns"], lasted)
    compare("CPU time", lambda i: found[i]["on_cpu_ns"], lambda i: truth[i]["cpu_ns"])
    compare("blocked, against the injected sleep", lambda i: found[i]["blocked_ns"],
            lambda i: truth[i]["injected_ns"])
    print("requests: " + ("ok" if not failed else f"{failed} check(s) failed"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""Are packets that TCP sent again counted for the right requests?

usage: check_resends.py TRUTH.csv REQUESTS.csv AUTOPSY.txt

The server must have run with --inject call@N% on a network that loses packets.
The truth is the kernel's own counter for each connection, read by the server
before and after each call. AUTOPSY.txt is what Autopsy printed.
"""
import collections
import csv
import re
import sys


def rows(path):
    return {int(r["id"]): {k: int(v) for k, v in r.items()} for r in csv.DictReader(open(path))}


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    truth, found, text = rows(sys.argv[1]), rows(sys.argv[2]), open(sys.argv[3]).read()
    failed = 0

    def check(ok, what):
        nonlocal failed
        print(("ok      " if ok else "FAILED  ") + what)
        failed += not ok

    hit = {i for i, t in truth.items() if t["resends"] > 0}
    if len(hit) < 10:
        sys.exit(f"only {len(hit)} requests with a resend: too few to judge by")
    check(hit <= found.keys(), f"all {len(hit)} requests with a resend were reported as slow")
    wrong = [i for i in found if found[i]["resends"] != truth[i]["resends"]]
    check(not wrong, f"the number of resends is right in all {len(found)} slow requests" if not wrong else
          f"the number of resends is wrong in {len(wrong)} of {len(found)} slow requests, for example " +
          ", ".join(f"{i}: {found[i]['resends']} not {truth[i]['resends']}" for i in wrong[:5]))
    print("        resends per request: " + ", ".join(
        f"{n} in {c}" for n, c in sorted(collections.Counter(truth[i]["resends"] for i in hit).items())))

    # Also outside the requests: everything on the server's connections.
    kernel = re.search(r"kernel counted (\d+) packets sent again", text)
    ours = re.search(r"TCP sent (\d+) packets again", text)
    if not kernel:
        sys.exit("the server did not print the kernel's count")
    a, b = int(ours[1]) if ours else 0, int(kernel[1])
    check(a == b, f"all of the server's connections together: autopsy {a}, kernel {b}")
    print("resends: " + ("ok" if not failed else f"{failed} check(s) failed"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

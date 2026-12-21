#!/usr/bin/env python3
"""The overhead table. Normally started by overhead.sh.

usage: overhead.py DIRECTORY RATE...

Each round has a run with Autopsy and two without. "Change" compares the run with
Autopsy to the average of the two; "noise" compares the two with each other and
should be 0. Shown is the median over all rounds, and in brackets the range that
holds the true median with 95% certainty or more (from the sorted rounds, without
assuming any distribution). A change is proven only if its range leaves out 0.
The first second of each run is left out: the kernel is still busy switching the
probes on (bugs.md, B21).
"""
import csv
import math
import re
import statistics
import sys


def quantile(values, q):
    return values[max(0, math.ceil(q * len(values)) - 1)]


def measure(f, flat_out):
    rows = [{k: int(v) for k, v in r.items()} for r in csv.DictReader(open(f + ".client"))]
    if any(r["done_ns"] == 0 for r in rows):
        sys.exit(f"{f}: some requests failed")
    text = open(f + ".txt").read()
    cpu = float(re.search(r"used ([\d.]+) ms of CPU time", text)[1])
    result = {"cpu_us": cpu * 1000 / len(rows)}
    begin = min(r["sent_ns"] for r in rows)
    if flat_out:
        result["rate"] = len(rows) / ((max(r["done_ns"] for r in rows) - begin) / 1e9)
    else:
        latency = sorted(r["done_ns"] - r["due_ns"] for r in rows if r["due_ns"] >= begin + 1_000_000_000)
        for name, q in (("p50", 0.5), ("p99", 0.99)):
            result[name] = quantile(latency, q) / 1000
    return result, text


def sure_range(values):
    """The narrowest pair of sorted values that holds the true median in 95% of cases."""
    values, n = sorted(values), len(values)
    k = 0
    while 2 * sum(math.comb(n, i) for i in range(k + 1)) / 2**n <= 0.05:
        k += 1
    return (values[k - 1], values[n - k]) if k else (None, None)


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    folder, rates = sys.argv[1], sys.argv[2:]
    names = {"p50": "half are faster than", "p99": "99% are faster than", "rate": "answers per second",
             "cpu_us": "server CPU per request"}
    print(f"{'load':>6}  {'':<24} {'without':>10} {'with':>10}   {'change in %':<24} {'noise in %':<24} rounds")
    notes = []
    for rate in rates:
        rounds, events, lost, own = [], [], 0, []
        n = 1
        while True:
            try:
                (a, _), (b, text), (c, _) = (measure(f"{folder}/{rate}-{how}-{n}", rate == "max")
                                             for how in ("without", "with", "again"))
            except FileNotFoundError:
                break
            rounds.append((a, b, c))
            events.append(int(re.search(r"events received\s+(\d+)", text)[1]))
            lost += sum(int(x) for x in re.findall(r"lost: .*?(\d+)$", text, re.M))
            own.append(float(re.search(r"own CPU time: ([\d.]+) ms", text)[1]))
            n += 1
        if not rounds:
            sys.exit(f"no rounds at {rate} in {folder}")
        for key in rounds[0][0]:
            def show(change):
                low, high = sure_range(change)
                return f"{statistics.median(change):+5.1f} " + (f"({low:+.1f} to {high:+.1f})" if low is not None else "(too few)")
            change = show([100 * (2 * b[key] / (a[key] + c[key]) - 1) for a, b, c in rounds])
            noise = show([100 * (c[key] / a[key] - 1) for a, _, c in rounds])
            unit = "   " if key == "rate" else " us"
            print(f"{rate:>6}  {names[key]:<24} {statistics.median((a[key] + c[key]) / 2 for a, _, c in rounds):>7,.0f}{unit} "
                  f"{statistics.median(b[key] for _, b, _ in rounds):>7,.0f}{unit}   {change:<24} {noise:<24} {len(rounds):>6}")
        useless = int(open(f"{folder}/{rate}-useless").read())
        notes.append(f"{rate}: {statistics.median(events):,.0f} events in a run, {lost} lost in all runs"
                     + f", Autopsy itself used {statistics.median(own):,.0f} ms of CPU time"
                     + (f", {useless} rounds repeated" if useless else ""))
    print("\n" + "\n".join(notes))


if __name__ == "__main__":
    main()

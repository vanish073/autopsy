#!/usr/bin/env python3
"""The accuracy table. Normally started by accuracy.sh.

usage: accuracy.py DIRECTORY FAULT...

Every request with the fault has a true waiting time, measured without Autopsy.
Autopsy's time for the right cause is compared with it, request by request:

    accuracy = 1 - (sum of all differences, too much or too little) / (sum of all true times)

So errors cannot cancel out, a slow request that was not reported counts as a
complete miss, and time given to this cause in a request without the fault
counts against it. For the CPU quota the truth exists only for the whole run.
"""
import bisect
import csv
import glob
import re
import statistics
import sys

# fault: (the line of the ledger that must explain it, its columns)
CAUSE = {
    "sleep": ("timer", ["timer_ns"]),
    "signal": ("another thread's signal", ["signal_ns"]),
    "timeout": ("signal that never came", ["signal_ns"]),
    "lock": ("lock", ["lock_ns"]),
    "pagefault": ("page of memory", ["page_fault_ns", "no_call_ns"]),
    "fsync": ("disk, saving", ["disk_ns"]),
    "read": ("disk, reading", ["disk_ns"]),
    "loss": ("network", ["network_ns"]),
    "quota": ("CPU quota", []),
    "hog": ("CPU busy", ["runnable_ns"]),
}
LEAST = 1_000_000  # ns; Autopsy is told to report requests from 1 ms


def rows(path):
    return list(csv.DictReader(open(path)))


def numbers(path):
    return {int(r["id"]): {k: int(v) for k, v in r.items()} for r in rows(path)}


def true_wait(fault, t):
    if fault == "hog":
        return t["end_ns"] - t["start_ns"] - t["cpu_ns"]
    if not t["hit"] and fault != "lock":
        return 0
    return t["fault_ns"] - t["fault_cpu_ns"] - t["fault_queue_ns"]


def right_holder(f):
    """Of the time somebody held the lock, how much was blamed on that thread?"""
    holds = sorted((int(r["begin_ns"]), int(r["end_ns"]), int(r["tid"])) for r in rows(f + ".holds"))
    starts = [h[0] for h in holds]
    right = wrong = 0
    for r in rows(f + ".blame"):
        if r["kind"] != "held":
            continue
        begin, end, tid = int(r["begin_ns"]), int(r["end_ns"]), int(r["other_tid"])
        k = max(0, bisect.bisect_right(starts, begin) - 1)
        while k < len(holds) and holds[k][0] < end:
            shared = max(0, min(end, holds[k][1]) - max(begin, holds[k][0]))
            if holds[k][2] == tid:
                right += shared
            else:
                wrong += shared
            k += 1
    return right, right + wrong


def right_hog(f):
    """Of the waiting blamed on a hog, how much on the one tied to that CPU?"""
    right = whole = 0
    for r in rows(f + ".blame"):
        if r["other_name"].startswith("hog-"):
            length = int(r["end_ns"]) - int(r["begin_ns"])
            whole += length
            right += length if r["other_name"] == "hog-" + r["cpu"] else 0
    return right, whole


def judge(fault, f):
    """(requests judged, true ns, sum of differences, errors in %, extra (part, whole))"""
    text = open(f + ".txt").read()
    if fault == "quota":
        true = float(re.search(r"cpu.stat says: .* paused for ([\d.]+) ms", text)[1]) * 1e6
        ours = float(re.search(r"CPUs it wanted stood still for it for ([\d.]+) ms", text)[1]) * 1e6
        return 0, true, abs(ours - true), [], (0, 0)
    truth, found = numbers(f + ".truth"), numbers(f + ".csv")
    count = true_sum = difference = 0
    errors = []
    for i, t in truth.items():
        true = true_wait(fault, t)
        ours = sum(found[i][c] for c in CAUSE[fault][1]) if i in found else 0
        if true < LEAST and ours < LEAST:
            continue
        count += 1
        true_sum += true
        difference += abs(ours - true)
        if true >= LEAST:
            errors.append(100 * (ours - true) / true)
    extra = (0, 0)
    if fault == "lock":
        extra = right_holder(f)
    elif fault == "hog":
        extra = right_hog(f)
    elif fault == "loss":
        slow = [i for i in found if truth[i]["hit"]]
        extra = (sum(found[i]["resends"] == truth[i]["resends"] for i in slow), len(slow))
    return count, true_sum, difference, errors, extra


EXTRA = {"lock": "time blamed on the right holder", "hog": "time blamed on a hog: the one on that CPU",
         "loss": "slow requests with the right number of resends"}


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    folder, faults = sys.argv[1], sys.argv[2:]
    print(f"{'fault':<10} {'explained as':<24} {'runs':>4} {'requests':>8} {'true time':>12} {'accuracy':>9} "
          f"{'worst run':>9} {'within 10%':>10}")
    notes, low = [], []
    for fault in faults:
        files = sorted(f[:-4] for f in glob.glob(f"{folder}/{fault}-*.csv"))
        if not files:
            sys.exit(f"no runs of {fault} in {folder}")
        runs = [judge(fault, f) for f in files]
        if not all(r[1] > 0 for r in runs):
            sys.exit(f"{fault}: a run without any injected time; nothing to judge by")
        scores = [100 * (1 - r[2] / r[1]) for r in runs]
        errors = [e for r in runs for e in r[3]]
        near = f"{100 * sum(abs(e) <= 10 for e in errors) / len(errors):.1f}%" if errors else "-"
        total = sum(r[1] for r in runs) / 1e6
        print(f"{fault:<10} {CAUSE[fault][0]:<24} {len(runs):>4} {sum(r[0] for r in runs) or '-':>8} {total:>9,.0f} ms "
              f"{statistics.median(scores):>8.2f}% {min(scores):>8.2f}% {near:>10}")
        if min(scores) < 90:
            low.append(fault)
        part, whole = (sum(r[4][k] for r in runs) for k in (0, 1))
        if whole:
            notes.append(f"{fault}: {EXTRA[fault]}: {100 * part / whole:.2f}%")
        refused, stuck = map(int, open(f"{folder}/{fault}-refused").read().split())
        disagree = sum("DISAGREES" in open(f + ".txt").read() for f in files)
        if refused or stuck or disagree:
            notes.append(f"{fault}: {refused} runs refused by Autopsy itself and {stuck} without any load, repeated; "
                         f"{disagree} of the {len(files)} used disagree with the kernel for some thread")
    print("\n" + "\n".join(notes))
    print("\nEvery run of every fault is at 90% or more." if not low else "\nBelow 90% in some run: " + ", ".join(low))
    return 1 if low else 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""Check the testbed against itself: do the server and the client tell the same story?

usage: check_testbed.py TRUTH.csv CLIENT.csv PERCENT DELAY_MS

PERCENT and DELAY_MS are what was given to the server's --inject (0 0 for none).
"""
import csv
import statistics
import sys


def main():
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    truth_rows = list(csv.DictReader(open(sys.argv[1])))
    client_rows = list(csv.DictReader(open(sys.argv[2])))
    percent, delay_ms = float(sys.argv[3]), float(sys.argv[4])
    truth = {int(r["id"]): {k: int(v) for k, v in r.items()} for r in truth_rows}
    client = {int(r["id"]): {k: int(v) for k, v in r.items()} for r in client_rows}
    problems = []

    def check(ok, text):
        print(("ok      " if ok else "FAILED  ") + text)
        if not ok:
            problems.append(text)

    check(len(truth) == len(truth_rows) and truth.keys() == client.keys(),
          f"one truth record for each of the {len(client)} requests")
    both = truth.keys() & client.keys()

    # The server's interval must lie inside the client's: sent, start, end, and
    # then the reply. The server stamps its end just after sending the reply, so
    # the client can be a little quicker; that is allowed, but measured.
    early = [i for i in both if truth[i]["start_ns"] < client[i]["sent_ns"]]
    check(not early, "no request started on the server before the client sent it")
    overhang = [max(0, truth[i]["end_ns"] - client[i]["done_ns"]) / 1e3 for i in both]
    print(f"        (server's end stamp after the client had its reply: median "
          f"{statistics.median(overhang):.1f} us, worst {max(overhang):.1f} us)")

    cpu_ok = all(t["cpu_ns"] <= t["end_ns"] - t["start_ns"] + 1000 for t in truth.values())
    check(cpu_ok, "no request used more CPU time than it lasted")

    hit = {i for i in both if truth[i]["injected_ns"] > 0}
    if percent > 0:
        share = 100 * len(hit) / len(both)
        # Three standard deviations of a fair draw.
        spread = 3 * (percent * (100 - percent) / len(both)) ** 0.5
        check(abs(share - percent) <= spread,
              f"{len(hit)} requests hit = {share:.2f}%, asked for {percent}% (chance allows +-{spread:.2f})")
        took = [truth[i]["injected_ns"] / 1e6 for i in hit]
        if took:
            check(min(took) >= delay_ms, f"every injected delay lasted at least {delay_ms} ms "
                                         f"(shortest {min(took):.3f}, longest {max(took):.3f})")
        slow = {i for i in both if (client[i]["done_ns"] - client[i]["due_ns"]) / 1e6 >= delay_ms}
        check(hit <= slow, "every request that was hit was slow for the client")
        print(f"        ({len(slow - hit)} requests were this slow without being hit)")
    else:
        check(not hit, "no request was hit by a fault")

    print("testbed: " + ("ok" if not problems else f"{len(problems)} check(s) failed"))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())

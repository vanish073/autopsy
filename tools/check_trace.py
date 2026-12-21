#!/usr/bin/env python3
"""Does the Perfetto trace say exactly what the text report and the table say?

    python3 tools/check_trace.py TRACE.json REPORT.txt REQUESTS.csv BLAME.csv

TRACE.json is Autopsy's -p file, REPORT.txt what it printed, REQUESTS.csv its -c
file and BLAME.csv its -l file, all from the same run. Checks:

  1. the trace is valid JSON, and its slices nest: request > state > cause
  2. each request's states follow each other without gaps, from its start to its end
  3. the time in each state, per request, is the table's to the nanosecond
  4. the causes under a state add up to that state's time (blocked and runnable)
  5. the slowest request, line for line as the text prints it: states, causes,
     the order of the states
  6. the summary of all slow requests together, line for line: each kind of cause
     and the biggest cause within it
  7. every lock holder, signaller, wait for a CPU, the disk, the network or a page
     in the blame table is a slice of the same request with the same start, end
     and wording, and the other way round

Exit status 0 if everything holds, 1 if not.
"""
import csv
import json
import re
import sys
from collections import defaultdict
from decimal import Decimal

STATES = ("on CPU", "runnable", "blocked", "unknown")
problems = []


def fail(text):
    problems.append(text)


def ns(value):
    """Microseconds with three decimals, exactly, as whole nanoseconds."""
    return int(Decimal(value) * 1000)


def ms(nanoseconds):
    return f"{nanoseconds / 1e6:.3f}"  # rounds like the collector's printf


def load_trace(path):
    with open(path) as f:
        trace = json.load(f, parse_float=Decimal)  # floats would lose nanoseconds
    slices = [e for e in trace["traceEvents"] if e.get("ph") == "X"]
    for order, e in enumerate(slices):
        e["begin"], e["end"], e["order"] = ns(e["ts"]), ns(e["ts"]) + ns(e["dur"]), order
    return slices


def build_tree(slices):
    """Per thread, nest the slices the way a viewer does. Returns the requests."""
    depth_of = {"request": 0, "state": 1, "cause": 2}
    requests = []
    by_thread = defaultdict(list)
    for e in slices:
        by_thread[e["tid"]].append(e)
    for tid, events in by_thread.items():
        events.sort(key=lambda e: (e["begin"], -e["end"], e["order"]))
        stack = []
        for e in events:
            while stack and e["begin"] >= stack[-1]["end"]:
                stack.pop()
            if stack and e["end"] > stack[-1]["end"]:
                fail(f"thread {tid}: {e['name']} at {e['begin']} sticks out of {stack[-1]['name']}")
                continue
            if len(stack) != depth_of.get(e["cat"], -1):
                fail(f"thread {tid}: {e['cat']} slice {e['name']} at depth {len(stack)}")
                continue
            e["children"] = []
            if stack:
                stack[-1]["children"].append(e)
            else:
                requests.append(e)
            stack.append(e)
    return requests


def check_request(r, row):
    rid = r["name"]
    states = sorted(r["children"], key=lambda e: e["begin"])
    at = r["begin"]
    for s in states:
        if s["name"] not in STATES:
            fail(f"{rid}: unknown state {s['name']}")
        if s["begin"] != at:
            fail(f"{rid}: gap or overlap at {s['begin']}")
        at = s["end"]
    if at != r["end"]:
        fail(f"{rid}: the states end at {at}, the request at {r['end']}")
    spent = defaultdict(int)
    for s in states:
        spent[s["name"]] += s["end"] - s["begin"]
        if s["name"] in ("blocked", "runnable"):
            causes = sum(c["end"] - c["begin"] for c in s["children"])
            if causes != s["end"] - s["begin"]:
                fail(f"{rid}: {s['name']} at {s['begin']} lasts {s['end'] - s['begin']} ns, its causes {causes} ns")
    if row is None:
        fail(f"{rid}: not in the table")
        return
    for state, column in zip(STATES, ("on_cpu_ns", "runnable_ns", "blocked_ns", "unknown_ns")):
        if spent[state] != int(row[column]):
            fail(f"{rid}: {state} {spent[state]} ns in the trace, {row[column]} in the table")
    if r["end"] - r["begin"] != int(row["end_ns"]) - int(row["begin_ns"]):
        fail(f"{rid}: total differs from the table")


def causes_by_state(r):
    """For one request: state -> cause text -> nanoseconds."""
    out = defaultdict(lambda: defaultdict(int))
    for s in r["children"]:
        for c in s["children"]:
            out[s["name"]][c["name"]] += c["end"] - c["begin"]
    return out


def check_detail(text, requests):
    m = re.search(r"^request (\d+) on thread (\d+): ([\d.]+) ms$", text, re.M)
    if not m:
        fail("the report has no request in detail")
        return
    rid, tid, total = m.groups()
    r = next((x for x in requests if x["name"] == f"request {rid}" and str(x["tid"]) == tid), None)
    if r is None:
        fail(f"request {rid} of the text is not in the trace")
        return
    if ms(r["end"] - r["begin"]) != total:
        fail(f"request {rid}: {total} ms in the text, {ms(r['end'] - r['begin'])} in the trace")
    spent = defaultdict(int)
    for s in r["children"]:
        spent[s["name"]] += s["end"] - s["begin"]
    causes = causes_by_state(r)
    lines = text[m.end():].splitlines()[1:]
    state, shown, compared = None, defaultdict(int), 0
    for line in lines:
        s = re.match(r"^   (on CPU|runnable|blocked|unknown)\s+([\d.]+) ms\s+[\d.]+%", line)
        c = re.match(r"^ {13}\s*([\d.]+) ms {11}(\S.*)$", line)
        hidden = re.match(r"^ {13}and (\d+) smaller causes$", line)
        if s:
            state = s.group(1)
            compared += 1
            if ms(spent[state]) != s.group(2):
                fail(f"request {rid}, {state}: {s.group(2)} ms in the text, {ms(spent[state])} in the trace")
        elif c and state:
            compared += 1
            shown[state] += 1
            got = causes[state].get(c.group(2))
            if got is None:
                fail(f"request {rid}: cause not in the trace: {c.group(2)}")
            elif ms(got) != c.group(1):
                fail(f"request {rid}: {c.group(2)}: {c.group(1)} ms in the text, {ms(got)} in the trace")
        elif hidden and state:
            shown[state] += int(hidden.group(1))
        elif line.startswith("   in order:"):
            order = [x.strip() for x in line[len("   in order:"):].split(",")]
            states = sorted(r["children"], key=lambda e: e["begin"])
            for i, item in enumerate(order):
                more = re.match(r"and (\d+) more", item)
                if more:
                    if i + int(more.group(1)) != len(states):
                        fail(f"request {rid}: the text has {i + int(more.group(1))} states, the trace {len(states)}")
                    break
                name, length = item.rsplit(" ", 1)
                if i >= len(states) or states[i]["name"] != name or ms(states[i]["end"] - states[i]["begin"]) != length:
                    fail(f"request {rid}: state {i + 1} is {item} in the text")
            else:
                if len(order) != len(states):
                    fail(f"request {rid}: the text has {len(order)} states, the trace {len(states)}")
            compared += 1
            break
    for state in ("blocked", "runnable"):
        if spent[state] and shown[state] != len(causes[state]):
            fail(f"request {rid}, {state}: {shown[state]} causes in the text, {len(causes[state])} in the trace")
    print(f"slowest request {rid}: {compared} lines compared")


def check_summary(text, requests):
    m = re.search(r"^All (\d+) slow requests together, ([\d.]+) ms; what took their time:$", text, re.M)
    if not m:
        fail("the report has no summary of all slow requests")
        return
    kinds = defaultdict(lambda: defaultdict(int))  # kind -> cause -> ns
    whole = 0
    for r in requests:
        whole += r["end"] - r["begin"]
        for s in r["children"]:
            if s["name"] == "on CPU":
                kinds["running on the CPU"]["running on the CPU"] += s["end"] - s["begin"]
            elif s["name"] == "unknown":
                kinds["not known"]["not known"] += s["end"] - s["begin"]
            for c in s["children"]:
                kinds[c.get("args", {}).get("kind", "?")][c["name"]] += c["end"] - c["begin"]
    if int(m.group(1)) != len(requests) or m.group(2) != ms(whole):
        fail(f"summary: {m.group(1)} requests, {m.group(2)} ms in the text; {len(requests)}, {ms(whole)} in the trace")
    compared, kind, seen = 0, None, set()
    for line in text[m.end():].splitlines()[1:]:
        k = re.match(r"^ +([\d.]+) ms +[\d.]+% {3}(\S.*)$", line)
        big = re.match(r"^ +([\d.]+) ms +[\d.]+% {6}biggest: (.*)$", line)
        if big and kind:
            compared += 1
            causes = kinds[kind]
            top = max(causes.values())
            if ms(top) != big.group(1) or causes.get(big.group(2)) != top:
                fail(f"summary, {kind}: biggest is {big.group(2)}, {big.group(1)} ms in the text; {ms(top)} in the trace")
        elif k:
            compared += 1
            kind = k.group(2)
            seen.add(kind)
            got = sum(kinds[kind].values()) if kind in kinds else None
            if got is None or ms(got) != k.group(1):
                fail(f"summary: {kind}: {k.group(1)} ms in the text, {ms(got or 0)} in the trace")
        else:
            break
    missing = [k for k, causes in kinds.items() if sum(causes.values()) > 0 and k not in seen]
    if missing:
        fail(f"summary: kinds in the trace but not in the text: {missing}")
    print(f"summary of all slow requests: {compared} lines compared")


def named(tid, name):
    """The report's words for another thread (thread_name() in report.hpp)."""
    if not name:
        return "nobody that can be named"
    return f"{name} (another program)" if tid == "0" else f"thread {tid}"


BLAMED_KINDS = {"waiting for a lock", "waiting for another thread's signal", "waiting for the network",
                "waiting for a page of memory from the disk", "waiting for the disk or the file system",
                "paused by the CPU quota", "waiting for a CPU that another thread had",
                "waiting for a free CPU to start running"}


def check_blame(path, requests, origin):
    """Both ways: (request, begin, end, wording or kind) from the table and from the trace."""
    from collections import Counter
    table = Counter()
    with open(path) as f:
        for row in csv.DictReader(f):
            begin, end = int(row["begin_ns"]) - origin, int(row["end_ns"]) - origin
            if end <= begin:
                continue  # the trace leaves out what has no length
            who = named(row["other_tid"], row["other_name"])
            text = {"held": "waiting for a lock, holder not known" if not row["other_name"] else f"waiting for a lock held by {who}",
                    "behind": f"waiting for a CPU used by {who}",
                    "quota": "paused: the program's CPU quota was used up",
                    "free": "about to run: the CPU was free",
                    "signal": "waiting for another thread's signal, until it timed out" if not row["other_name"]
                    else f"waiting for a signal, which came from {who}"}.get(row["kind"])
            kind = {"network": "waiting for the network", "page": "waiting for a page of memory from the disk",
                    "device": "waiting for the disk or the file system",
                    "filesystem": "waiting for the disk or the file system"}.get(row["kind"])
            table[(row["request"], begin, end, text or kind)] += 1
    trace = Counter()
    for r in requests:
        rid = r["name"].split()[-1]
        for s in r["children"]:
            for c in s["children"]:
                kind = c.get("args", {}).get("kind")
                if kind not in BLAMED_KINDS:
                    continue
                by_kind = kind in ("waiting for the network", "waiting for a page of memory from the disk",
                                   "waiting for the disk or the file system")
                trace[(rid, c["begin"] - 0, c["end"] - 0, kind if by_kind else c["name"])] += 1
    only_table, only_trace = table - trace, trace - table
    for key in list(only_table)[:5]:
        fail(f"blame table, request {key[0]}: '{key[3]}' at {key[1]} is not in the trace")
    for key in list(only_trace)[:5]:
        fail(f"trace, request {key[0]}: '{key[3]}' at {key[1]} is not in the blame table")
    if len(only_table) + len(only_trace) > 10:
        fail(f"{sum(only_table.values())} rows only in the table, {sum(only_trace.values())} slices only in the trace")
    print(f"blame table: {sum(table.values())} rows compared")


def main():
    if len(sys.argv) != 5:
        print(__doc__, file=sys.stderr)
        return 2
    slices = load_trace(sys.argv[1])
    text = open(sys.argv[2]).read()
    with open(sys.argv[3]) as f:
        rows = {(row["id"], row["tid"]): row for row in csv.DictReader(f)}
    requests = build_tree(slices)
    for r in requests:
        check_request(r, rows.get((r["name"].split()[-1], str(r["tid"]))))
    if len(requests) != len(rows):
        fail(f"{len(requests)} requests in the trace, {len(rows)} in the table")
    print(f"{len(slices)} slices, {len(requests)} requests")
    check_detail(text, requests)
    check_summary(text, requests)
    origin = min((int(row["begin_ns"]) for row in rows.values()), default=0)
    check_blame(sys.argv[4], requests, origin)
    for p in problems[:20]:
        print("PROBLEM:", p)
    if len(problems) > 20:
        print(f"... and {len(problems) - 20} more")
    print("trace matches the text and the table" if not problems else f"{len(problems)} problems")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())

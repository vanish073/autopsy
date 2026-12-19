#!/usr/bin/env python3
"""Add up on-CPU, runnable and blocked time per thread from raw scheduler events.

Reads the text of `perf script --ns -F time,event,trace` on stdin.
Used by tools/perf_check.sh; usage: sched_summary.py <command name>

Threads are picked by command name, never by id: the events carry the kernel's
global thread ids, which differ from the ids seen inside WSL (bugs.md, B12).

The rule for time off the CPU does not use prev_state, which perf's own
`sched latency` does not fully understand on this kernel (bugs.md, B13):
  - a wakeup arrived while off the CPU: blocked until the wakeup, runnable after
  - no wakeup arrived: the thread never went to sleep, so it was runnable
"""
import re
import sys

LINE = re.compile(r"^\s*(\d+)\.(\d{9}):\s+(?:sched:)?(sched_\w+):\s+(.*)$")
SWITCH = re.compile(r"prev_comm=(.*?) prev_pid=(\d+) .*==> next_comm=(.*?) next_pid=(\d+) ")
WAKE = re.compile(r"comm=(.*?) pid=(\d+) ")
LOST = re.compile(r"PERF_RECORD_LOST")


class Thread:
    def __init__(self):
        self.on_cpu = self.runnable = self.blocked = self.scheduled = 0
        self.state = None   # "on", "off" or "new"
        self.since = 0      # when that state began, ns
        self.woken = None   # first wakeup seen while off the CPU


def summarise(lines, command):
    threads, lost, impossible, unreadable = {}, 0, 0, 0
    for line in lines:
        if LOST.search(line):
            count = re.search(r"lost\s+(\d+)", line)
            lost += int(count.group(1)) if count else 1
            continue
        m = LINE.match(line)
        if not m:
            unreadable += bool(line.strip())
            continue
        now = int(m.group(1)) * 1_000_000_000 + int(m.group(2))
        event, text = m.group(3), m.group(4) + " "

        if event == "sched_switch":
            s = SWITCH.search(text)
            if not s:
                unreadable += 1
                continue
            prev_comm, prev, next_comm, nxt = s.groups()
            if prev_comm == command:
                t = threads.setdefault(prev, Thread())
                if t.state == "on":
                    t.on_cpu += now - t.since
                elif t.state is not None:
                    impossible += 1
                t.state, t.since, t.woken = "off", now, None
            if next_comm == command:
                t = threads.setdefault(nxt, Thread())
                if t.state == "off" and t.woken is not None:
                    t.blocked += t.woken - t.since
                    t.runnable += now - t.woken
                elif t.state in ("off", "new"):
                    t.runnable += now - t.since
                elif t.state == "on":
                    impossible += 1
                t.state, t.since = "on", now
                t.scheduled += 1
        elif event in ("sched_wakeup", "sched_wakeup_new"):
            w = WAKE.search(text)
            if not w:
                unreadable += 1
                continue
            comm, pid = w.groups()
            if comm != command:
                continue
            if event == "sched_wakeup_new":
                t = threads[pid] = Thread()
                t.state, t.since = "new", now
            elif pid in threads:
                t = threads[pid]
                if t.state == "off" and t.woken is None:
                    t.woken = now
    return threads, lost, impossible, unreadable


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: sched_summary.py <command name>")
    command = sys.argv[1]
    threads, lost, impossible, unreadable = summarise(sys.stdin, command)
    if not threads:
        print(f"no events for '{command}' ({unreadable} unreadable lines)", file=sys.stderr)
        return 1
    print(f"{'kernel id':>10} {'on_cpu_ms':>10} {'runnable_ms':>12} {'blocked_ms':>11} {'scheduled':>10}")
    for pid, t in sorted(threads.items(), key=lambda item: int(item[0])):
        print(f"{pid:>10} {t.on_cpu / 1e6:>10.2f} {t.runnable / 1e6:>12.2f} "
              f"{t.blocked / 1e6:>11.2f} {t.scheduled:>10}")
    print(f"events lost {lost}, impossible {impossible}, unreadable {unreadable}")
    if lost or impossible or unreadable:
        print("INVALID: the recording is incomplete; do not use these numbers.", file=sys.stderr)
        return 3
    return 0


if __name__ == "__main__":
    sys.exit(main())

# Shift 13 — What does watching cost?

**Result: partly passed, 2026-12-21. The goal was under 5%. At full speed the server
answers 2.6% fewer requests with Autopsy attached (before this shift: 13.7%).
Its CPU time per request rises by 2.6% to 6.6%, depending on the load; at 8,000
requests a second that is still above 5%. No event was lost at any load.**

## How to measure on a noisy machine

This machine is never quiet: Windows corrects the clock, other programs come and
go. One run with and one without Autopsy would show mostly that noise. So
`tools/overhead.sh` does this:

- **Rounds of three:** without, with, and without again. The two runs without
  should be equal; how far they differ is the noise, and the table shows it
  next to every result.
- **The order changes each round**, so a slow drift hits all three alike.
- **Fixed CPUs:** server 2–7, load generator 8–11, Autopsy 0–1.
- **It waits for calm:** a round starts only when other programs use less than
  15% of all CPUs and the clock is not being corrected.
- **Medians of 12 rounds**, with the range that holds the true median 95% of
  the time.

A first test, the server against itself, showed differences of up to 23%. That
is why the control run is part of every round.

## The result

`sudo tools/overhead.sh` (12 rounds per load), before and after this shift:

| Load (requests/s) | What | Before | After | Noise (after) |
|---|---|---|---|---|
| 500 | server CPU per request | +21.3% | +5.3% (−7.5 to +12.7) | +3.4% |
| 2,000 | server CPU per request | +15.3% | +3.7% (−0.2 to +12.7) | +3.1% |
| 8,000 | server CPU per request | +10.1% | +6.6% (+2.8 to +14.3) | −0.4% |
| as fast as it can | server CPU per request | +14.4% | +2.6% (−0.3 to +6.4) | −1.1% |
| as fast as it can | answers per second | −13.7% | **−2.6%** (−8.9 to −0.2) | +1.7% |

- **No event was lost** in any of the 48 runs with Autopsy.
- **The slowest 1%:** the noise there is huge (−76% to +348% between two runs
  *without* Autopsy), so this machine cannot say what Autopsy does to it. The
  median ("half are faster than") changed by −2% to +4%.
- **Highest event rate without loss:** 160,000 to 250,000 events a second
  (`tools/event_rate.sh`, 4 pairs of threads). Before: about 70,000 safely,
  with losses in one run of three at 120,000 to 180,000. At 600,000 and more,
  events are lost. Autopsy says so and marks the run INCOMPLETE.

## One change at a time

The kernel can time each probe (`build/probecost`). `tools/compare_probes.sh`
runs versions in turn under the same load and prints the probes' time per
request. Each version adds one change to the one before:

| Version | Change | Per request, full speed | Kept? |
|---|---|---|---|
| 0 | none | 11.0 µs | |
| 1 | check a connection before adding it | 11.4 µs | yes (harmless, no gain) |
| 2 | read kernel data directly | 9.2 µs | yes |
| 3 | notes kept with each thread | 6.9 µs | yes |
| 4 | one ring buffer per CPU | 8.1 µs (3 was 7.5 µs that day) | **no** |

And one change to the program being watched, not to Autopsy:

| Request marker | One call with Autopsy attached |
|---|---|
| starts with `endbr64` (what the compiler makes) | 2.0–2.9 µs |
| starts with `nop` | 0.53–0.63 µs |

What each change does:

- **Direct reads.** A probe used to call a function (`bpf_probe_read_kernel`)
  for every field. Where the checker knows what a pointer points to, it can
  just read, which is one instruction. A bad address then reads as 0 instead
  of crashing. One read had to go back to the old way (B46).
- **Notes kept with each thread.** "Who woke this thread" and "which CPU it
  waits for" were in hash tables that all CPUs share; each wakeup added and
  deleted an entry. The kernel can keep a small note on each thread
  (`TASK_STORAGE`): finding it needs no search, and no two CPUs touch the same
  table.
- **The markers.** A uprobe replaces a function's first instruction with a trap.
  Then the kernel must carry out that instruction itself. A `nop` it just
  skips. For `endbr64`, which the compiler puts first for safety, the kernel
  sets up a second trap. Anyone using Autopsy should start their markers with
  `nop` (see `testbed/server.cpp`).
- **One buffer per CPU: rejected.** The design said: only if measurement shows
  the single buffer is the bottleneck. It does not: the version was no faster,
  and with 8 pairs of storm threads it lost more. All lost events were lost in
  the collector's queue, after the buffer (B48).
- **Not tried:** smaller records (the record is already two cache lines, and
  every field is used), and "only record what belongs to a request". That would
  break the per-thread check against the kernel and lock-holder blame, and it
  is not where the time goes.

## Nothing got less accurate

After the changes: the whole accuracy test, 3 runs of each fault, with the slow
disk, the lossy network and the CPU quota (removed afterwards). Every run is at
97% or more. Page faults are the lowest again (97.06%; B45), the others at
least 99.63%. `pattern solo` and `contend` agree with the kernel for every
version. All 8 tests pass.

The helper thread in the `signal` test still disagrees with the kernel by a
little over 1% (B20). Its gap is now 0.07–0.12 ms, against 0.16–0.40 ms in
Shift 12.

## What went wrong on the way

- Versions 2 and 3 compiled but the kernel refused to load them (B46). Since
  then, every version first runs `pattern solo` and `contend`.
- The table at the top of `bugs.md` had stopped at B33 (B47).
- A storm run lost 1.1 million events. The storm program happened to run three
  times faster that time, and the collector's analysis could not keep up (B48).

## Run it again

    sudo tools/overhead.sh                       # 4 loads x 12 rounds, about 25 minutes
    sudo tools/overhead.sh -n 3 2000             # a quick look
    sudo tools/compare_probes.sh A B             # two versions of autopsy, probe time per request
    sudo tools/event_rate.sh                     # events per second, and how many were lost
    sudo build/probecost 3                       # while Autopsy runs: the cost of each probe

## What I now believe

_Your sentence: why does every round have a second run without Autopsy?_

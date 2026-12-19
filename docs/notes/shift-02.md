# Shift 2 — Scheduler probes

**Result: passed, 2026-12-19.**

## Happened

The kernel accepted all six probes on the first load.

| | solo | contend |
|---|---|---|
| events recorded | 334 | 1367 |
| dropped | 0 | 0 |
| about other programs | 0 | 0 |
| clock skew | +177 ppm | +177 ppm |

- `solo`, one round: `ON`, `OFF`, `WAKE`. The gaps are the three states:
  10.018 ms on CPU, 20.153 ms blocked, 0.070 ms runnable.
- `contend`, steady part: no `WAKE` at all, because nobody sleeps. Each switch
  is `OFF` for one thread and `ON` for the other. Turns last about 3 ms,
  sometimes 6.
- Thread ids match the ones `pattern` prints (B12 fixed).

## What surprised us

- The `preempt` flag does not mean "pushed off the CPU" (B16).
- A thread can be "woken" while a bystander is running (B15, open).
- Our own collector shows up on the target's core once (`solo`, event 10).

## What I now believe

_Your sentence: in `contend`, why are there no `WAKE` events once the threads
get going?_

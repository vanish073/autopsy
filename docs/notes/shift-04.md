# Shift 4 — State machine, record and replay

**Result: passed (M1), 2026-12-19,** with one amendment to the check, below.

## Happened

Three runs of each mode, compared with the kernel's own whole-life totals:

| Largest difference | solo | contend |
|---|---|---|
| CPU time | 0.65% | 0.03% |
| runnable time | 4.7 to 6.4 ms, explained (B19) | 0.04% |
| CPU + runnable | 0.04% | 0.03% |
| turns | equal | equal |

- On CPU + runnable + blocked equals the lifetime to the nanosecond.
- A saved recording, replayed without root, gives the identical report.
- With one `WAKE` removed from a recording, the report says INCONSISTENT and
  INVALID, and puts the 20 ms it cannot place under "unknown".

## The amendment

`solo` missed the 1% target for runnable time. The kernel's number is the one
that is off: it counts the short wait after each wakeup as CPU time. Measured
directly, see bugs.md, B19.

## Known limit

About 1 us per turn is missed (B20). It exceeds 1% for threads that do only a
fraction of a millisecond of work per turn.

## What I now believe

_Your sentence: why does Autopsy put time under "unknown" instead of making a
good guess?_

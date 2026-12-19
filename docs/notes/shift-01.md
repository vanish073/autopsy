# Shift 1 — Ground truth before the tool

**Result: passed, 2026-12-19.** All times in ms.

## Expected and happened

`contend`: two threads on one core, 2000 ms of CPU each.

| Per thread | Paper | schedstat | perf's raw events |
|------------|-------|-----------|-------------------|
| on CPU     | 2000  | 2000.06 / 2000.02 | 2002.99 / 1997.60 |
| runnable   | 2000  | 2000.64 / 2000.68 | 1998.19 / 2003.40 |
| blocked    | 0     | 0.01 / -0.66      | 2.27 / 2.07       |
| scheduled  | -     | 644 / 643         | 647 / 646         |

The two sources agree within 0.15% on CPU and runnable time. The events cover
the thread's whole life, so they include short waits at the start and end
(about 2 ms blocked, three extra turns). The small difference in how the CPU is
split between the threads is not explained (bugs.md, B14).

`solo`: 100 x (10 ms CPU, 20 ms sleep). Checked with schedstat only.

| | Paper | schedstat |
|---|-------|-----------|
| wall     | 3000 | 3039.74 |
| on CPU   | 1000 | 1007.95 |
| runnable | 0    | 1.93    |
| blocked  | 2000 | 2029.87 |

Blocked is 1.5% over paper, outside the 1% target. Accepted: sleeps run longer
than asked, measured separately (bugs.md, B11).

## What surprised us

- The clock itself was wrong by up to 10% (B3).
- A thread has one id inside WSL and another in the kernel (B12).
- The second tool needed checking too (B13).

## What I now believe

_Your sentence: why would a normal CPU profiler miss half of each `contend`
thread's time?_

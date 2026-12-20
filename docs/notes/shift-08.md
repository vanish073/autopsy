# Shift 8 — Locks

**Result: passed, 2026-12-19.**

## How a lock shows up in the kernel

A free lock is taken without the kernel noticing. Only when it is taken already
does a thread call `futex` to say "wake me when it is free". The thread that
unlocks makes a `futex` call too: "wake one". Autopsy reads both calls from the
registers the kernel saved, so nothing is attached to the calls themselves.

## Happened

Every request takes one shared lock for about 20 us, but 1% hold it for 50 ms.
500 requests per second for 8 seconds, seven runs, against the server's own log:

| Check | Needed | Result |
|---|---|---|
| lock time, waits of 1 ms or more | within 10% | 5,073 of 5,074; median error at most 0.20% |
| blamed thread is the logged holder | 95% of stretches | 95.4 to 98.8% |
| the same, counted by time | - | 99.9% |
| waiting for a signal | never "held by" | 136 of 136 name the thread that signalled |
| waiting until a timeout | names nobody | 102 of 102 |

The one lock wait outside 10% was asleep for 25.7 ms and then waited 2.9 ms for
a CPU. Autopsy lists those separately; the server's stopwatch cannot. With that
allowed for, the worst of all is 3.9% off.

## The surprise

The plan was to blame the thread that does the waking. In a queue that is right
only 7 to 8% of the time: it is the thread just ahead, not the one that
made everybody wait (B26). Autopsy now follows the lock from hand to hand.

## What went wrong on the way

- My first check of the blame asked the wrong question and failed (B27).
- My check against the kernel was too strict for threads that hardly wait (B24).
- Autopsy sometimes pushes the server off its CPU again and again (B25). Not
  fixed yet: Shift 13.

## Known limits

- The machine was not quiet. After B24, 6 of the 7 lock runs agree with the
  kernel for all threads. The other one, and the last signal and timeout runs,
  have one or two threads that differ, and end with DISAGREES. Most differ by 1
  to 3% in total (B20, B22). The worst, in the last timeout run, has the right
  total but 16 ms of its 83 ms split differently between CPU and waiting.
- In a disturbed timeout run, one request that the server saw as 10.6 ms of CPU
  time was listed as 9.8 ms of waiting. Its total was right. This fits a pause
  by Windows (B22), not proven.
- Added in Shift 10: on a busy machine the share of stretches can fall below 95%
  (92.7% was seen). By time it stays at 99.9% (B32).
- "Held by" relies on how glibc builds its mutex (DESIGN 5.5).

## Run it again

    (sleep 2; build/loadgen --seconds 8) &
    sudo build/autopsy -c /tmp/slow.csv -l /tmp/blame.csv -- build/server \
        --until-idle --inject lock=50ms@1% --truth /tmp/truth.csv --holds /tmp/holds.csv
    tools/check_blame.py /tmp/truth.csv /tmp/holds.csv /tmp/slow.csv /tmp/blame.csv

Replace `lock` by `signal` or `timeout` to see the two that are not locks.

## What I now believe

_Your sentence: why is the thread that wakes you not always the one to blame?_

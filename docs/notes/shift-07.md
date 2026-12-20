# Shift 7 — Request scoping and retention

**Result: passed (M2), 2026-12-19.**

## Happened

500 requests per second for 10 seconds, `sleep=50ms@1%`, slow means 10 ms or
more. Autopsy compared with the server's own truth file:

| Check | Result |
|---|---|
| slow requests found | 41 of 41 |
| fast requests reported | 0 of 4,959 |
| each ledger adds up to its total | exactly, to the nanosecond |
| total time | worst error 0.20% |
| blocked time against the injected sleep | worst error 0.75% |

After a change to the probes (below), four more runs of 8 seconds: 34 of 34 slow
requests each time, worst total error 0.24%, worst blocked error 0.31%, and all
32 threads within 1% of the kernel.

The 0.75% is one request that waited 0.36 ms for a CPU after its sleep ended.
Autopsy lists that as runnable; the server's stopwatch cannot tell it apart
from the sleep.

## With events lost on purpose

4 KB buffer, 8,000 requests per second: 228 events lost.

- The run as a whole is marked INCOMPLETE.
- 41 of 305 slow requests are flagged one by one. The 264 that are still
  trusted are all correct: worst total error 0.73%.
- Every request with unexplained time was among the flagged ones.

## What went wrong on the way

Some runs ended with DISAGREES although every request was right. Two causes:

- The probes read the clock too late. Reading it first cut the error per turn by
  roughly 40% (B20).
- Windows pauses the virtual CPUs, up to 12 ms at a time, and Linux cannot see it
  (B22). `build/pausecheck` now measures that.

Events can now arrive further out of order (1.6 ms seen under `storm`), so the
sorting window went from 1 ms to 50 ms.

## Known limits

- The first request or two look up to 1.2 ms too long (B21).
- About 1 to 2.5 us per turn is still missed (B20). For the server's threads that
  came to as much as 0.95% of their running time, close to the 1% limit.

## Run it again

    (sleep 2; build/loadgen --out /tmp/client.csv) &
    sudo build/autopsy -c /tmp/slow.csv -- build/server --until-idle \
        --inject sleep=50ms@1% --truth /tmp/truth.csv
    tools/check_requests.py /tmp/truth.csv /tmp/slow.csv 10

## What I now believe

_Your sentence: why does Autopsy keep the full story only for slow requests?_

# Shift 9 — CPU quota and noisy neighbours

**Result: passed, 2026-12-19.**

## Two reasons to wait for a CPU

- **Quota.** A program can be given, say, 30% of one CPU: 30 ms in every 100 ms.
  When that is used up the kernel pauses it until the next 100 ms begin.
- **Noisy neighbour.** Another program is using the CPU.

In both cases the thread is ready and not running, so from the outside they look
the same. The cure is different, so the ledger has to tell them apart.

## Happened

Quota, against the kernel's own counter (`cpu.stat`). The sum counts every CPU,
so it can be longer than the run:

| Run | Autopsy | Kernel | Difference |
|---|---|---|---|
| 30% quota | 67,039 ms | 66,992 ms | +0.07% |
| 50% quota, longer requests | 103,740 ms | 103,632 ms | +0.10% |
| 30% quota, next to a hog | 14,423 ms | 14,365 ms | +0.40% |
| the same, finished program | 10,334.9 ms | 10,334.8 ms | +0.00% |

Needed: within 10%. The first three ran before a later repair (B29); two more
quota runs after it had only short pauses (76 and 15 ms), both within 0.12%.

Noisy neighbour: the server and one hog per CPU share CPUs 2 and 3. Each hog is
named after its CPU, so the right answer is known.

| Check | Result |
|---|---|
| waiting blamed on the hogs | 98.5 to 100% |
| a hog named for a CPU it does not run on | never |
| put down to a quota | nothing |
| the *hog* has a quota instead | still nothing put down to a quota |
| no hog at all | no waiting of 1 ms or more |

Waiting time of each request against the server's own stopwatch: median error at
most 0.09%.

With quota and hog together, one request of 790 ms: 604 ms paused by the quota,
67 ms behind the hog, the rest mostly behind the server's own threads.

## What went wrong on the way

- The first version recorded far too much during a pause and lost events (B28).
- My new code made the old measurements worse (B29). The old workloads showed it,
  the new tests did not.

## Known limits

- The control groups are looked up when the program starts, not later.
- A quota on a parent group is only tested with hand-made events.
- "Behind X" says who had the CPU, not whether that was unfair.

## Run it again

    (sleep 2; build/loadgen --rate 270 --seconds 8) &
    sudo build/autopsy -m build/server -t 5 -c /tmp/slow.csv -- \
        systemd-run --scope --quiet -p CPUQuota=30% \
        build/server --work-us 1000 --until-idle --truth /tmp/truth.csv | tee /tmp/out.txt
    tools/check_quota.py /tmp/truth.csv /tmp/out.txt /tmp/slow.csv

    build/hog --cpus 2,3 --seconds 12 &
    (sleep 2; build/loadgen --rate 60 --seconds 8) &
    sudo build/autopsy -m build/server -t 5 -c /tmp/slow.csv -l /tmp/blame.csv -- \
        taskset -c 2,3 build/server --work-us 6000 --until-idle --truth /tmp/truth.csv
    tools/check_hog.py /tmp/truth.csv /tmp/slow.csv /tmp/blame.csv

## What I now believe

_Your sentence: why must the quota be checked before blaming another program?_

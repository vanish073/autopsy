# Shift 10 — Disk

**Result: passed, 2026-12-20. Two read runs fail the plain check
because other programs held the CPUs; see below.**

## What a program waits for when it saves

`fsync` means: do not come back until my data is really on the disk. The wait has
two parts. First the data itself is written. Then the file system writes a line
in its journal, so that a power cut cannot leave a mess. Another thread, `jbd2`,
does that, and the program waits for it.

The kernel has a flag for "this thread waits for a disk". It is set in the first
part and not in the second. On the real disk it was off for 86 to 90% of the time
in `fsync`, on the slow one for 79 to 88%. All 1,085 of those waits on the real
disk were ended by `jbd2`. So Autopsy goes by the call first and the flag second.

## Happened

Disk time against the server's stopwatch around the call, minus the CPU time the
call itself used. Waits of 1 ms or more; the goal is within 10%:

| Run | Waits | Within 10% | All of it together |
|---|---|---|---|
| save, real disk (4 runs) | 1,241 | 1,239 | -0.85% to +0.04% |
| save, slow disk (4 runs) | 1,160 | 1,159 | -0.50% to 0.00% |
| read, slow disk (5 runs) | 1,450 | 1,415 | -8.70% to +0.02% |
| read, real disk (2 runs) | 159 | 156 | -8.90%, +0.11% |

34 of the 35 misses in the slow reads are in one run. There the disk was done, but
the thread then waited for a CPU, mostly behind "HeapHelper", a thread of another
program. Autopsy lists that separately; the stopwatch cannot. With that allowed
for, not one of the 4,010 waits is more than 10% off; the worst is 4.3%.

A third read run on the real disk had only 9 waits of 1 ms: too few to judge. That
is why the slow disk exists.

Requests that did not use the disk: never any disk time.

## The slow disk

`tools/slow_disk.sh` makes an ordinary file look like a disk and lets the kernel's
`dm-delay` hold back every access by 20 ms. A read then takes about 24 ms, a save
about 106 ms. `down` removes it completely.

## What went wrong on the way

- Autopsy disturbed the server so much that events were lost (B25). Fixed now
  instead of in Shift 13.
- Saving a recording could freeze the collector (B31).
- The blame check of Shift 8 is less sure than its note said (B32).
- The fault's stopwatch was too short (B33).

## Known limits

- "Waiting for the file system" covers everything in `fsync` without the flag. It
  was always the journal here; on another file system it can be something else.
- A `write` that waits for the journal without the flag is listed as "in the
  system call write".
- The first slow-disk runs were made before the fixes to the collector. Two save
  and two read runs were repeated after them.

## Run it again

    sudo tools/slow_disk.sh up 20
    (sleep 3; build/loadgen --rate 100 --seconds 7) &
    sudo build/autopsy -t 1 -c /tmp/slow.csv -- build/server --until-idle \
        --dir build/slow-disk --inject fsync@40% --truth /tmp/truth.csv
    tools/check_disk.py /tmp/truth.csv /tmp/slow.csv
    sudo tools/slow_disk.sh down

Use `read@40%` for reading.

## What I now believe

_Your sentence: why is the kernel's "waiting for a disk" flag not enough?_

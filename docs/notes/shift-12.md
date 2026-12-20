# Shift 12 — How accurate is it?

**Result: passed, 2026-12-20. The goal was 90%; the worst of 50 runs has 98.5%.**

## The table

`sudo tools/accuracy.sh`: ten faults, five runs each, one command.

| Fault | Must be explained as | Requests | True waiting time | Accuracy (median) | Worst run |
|---|---|---|---|---|---|
| sleep | timer | 575 | 28,847 ms | 99.99% | 99.99% |
| signal | another thread's signal | 575 | 28,900 ms | 99.99% | 99.97% |
| timeout | signal that never came | 575 | 28,848 ms | 100.00% | 99.99% |
| lock | lock | 2,440 | 74,130 ms | 99.99% | 99.99% |
| pagefault | page of memory | 988 | 15,891 ms | 99.74% | 98.51% |
| fsync | disk, saving | 1,050 | 143,631 ms | 99.99% | 99.99% |
| read | disk, reading | 1,050 | 190,970 ms | 99.99% | 99.99% |
| loss | network | 1,545 | 45,993 ms | 99.99% | 99.99% |
| quota | CPU quota | whole runs | 90,997 ms | 99.97% | 99.95% |
| hog | CPU busy | 1,486 | 9,401 ms | 99.92% | 99.77% |

Also right: the lock's holder for 99.94% of the time, the number of resent packets
in every slow request that asked the other server, and never a hog on the wrong CPU.

## What the number means

Each request's true wait is measured by the server itself, without Autopsy. The
differences are added up without their sign, so too much here cannot hide too
little there. Data falsified by 15% scores 85%; the wrong cause scores 0%.

What it does not mean:

- These are faults I made, one at a time. A real program mixes them.
- The server and Autopsy read the same clock. If it runs wrong, both are wrong.
- The quota is checked for whole runs only.
- For the hog the true time says "waited for a CPU", not for whom.
- An earlier test stopped after 47 runs because the machine was overloaded (B44).
  Its 45 runs of the other nine faults had at least 95.99%; page faults were the
  lowest again.

## When the judge is wrong

Before this, most testbed runs "disagreed with the kernel". The kernel sometimes
books a change of threads with a clock reading that is up to 2.6 ms old, and then
credits the time to the wrong thread. Autopsy had been right (B37). The check now
measures how old the reading is. In this table's 50 runs, 6 still disagree for
some thread; in the `signal` runs it is a helper thread with 5 ms of CPU time in
all, where 1% is 0.05 ms.

## What went wrong on the way

- The new check was wrong twice before it held: it ignored many small
  amounts, and then a wakeup that was itself booked late.
- The slow test disk could not be removed at the end (B43).

## Run it again

    sudo tools/accuracy.sh                 # everything, about 15 minutes
    sudo tools/accuracy.sh -n 1 lock hog   # one run of these two

## What I now believe

_Your sentence: why are the differences added up without plus and minus?_

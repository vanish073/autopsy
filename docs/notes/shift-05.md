# Shift 5 — Loss and order

**Result: passed, 2026-12-19.**

## Happened

`storm 4 2000`: 8 threads passing bytes back and forth as fast as they can.

| Kernel buffer | 4 KB | 4 MB (normal) |
|---|---|---|
| events received | 517,776 | 324,653 |
| lost, and counted | 3,688 | 0 |
| impossible transitions | 556 | 0 |
| late | 0 | 0 |
| arrived out of order, sorted | 425 | 324 |
| verdict | INCOMPLETE | no loss |

- `solo` and `contend` pass with every counter at zero.
- Only 556 impossible transitions showed up for 3,688 lost events. Most losses
  leave no contradiction behind, so the loss counter itself is essential.
- A replay of either recording gives the identical report and verdict.

## Known limit

With the normal buffer `storm` loses nothing, but 7 of 8 threads are just over
the 1% limit against the kernel (worst 1.28%). It is the per-turn error from
bugs.md, B20, at about 7,500 turns per second per thread. Autopsy reports it.

## What I now believe

_Your sentence: why is a lost event more dangerous than a crash?_

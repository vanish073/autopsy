# Shift 3 — The SPSC queue

**Result: passed, 2026-12-19.**

## Happened

| Check | Result |
|-------|--------|
| Rules, one thread | all 9 hold |
| 100 million numbered records, two threads, 5 runs | every one arrived once, in order, in one piece |
| ThreadSanitizer | clean |
| Same, with the queue broken in 5 ways | all 5 caught |
| Speed, 80-byte records, 65,536 slots | median 121 million/s (115 to 142) |
| Speed, 2 slots (worst case), 1 run | 4.2 million/s |

`pattern contend` makes a few hundred events per second, so the queue itself is
very unlikely to be the slow part.

## The idea in three lines

- Each counter has one writer, so no lock is needed.
- The producer fills the slot first and announces it second.
- `release` and `acquire` stop the compiler and CPU from swapping those two.

## What I now believe

_Your sentence: what could the consumer read if the producer announced an item
before writing it?_

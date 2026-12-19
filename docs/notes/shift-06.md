# Shift 6 — Testbed server

**Result: passed, 2026-12-19.**

## Happened

500 requests per second for 10 seconds, on 32 connections. Each request burns
0.2 ms of CPU. Latency in ms, counted from when the request was due:

| | median | p99 | p99.9 | max |
|---|---|---|---|---|
| no fault | 0.52 | 0.98 | 1.75 | 3.29 |
| `sleep=50ms@1%` | 0.54 | 1.25 | 50.83 | 51.43 |

- 41 of 5,000 requests were hit (0.82%; chance allows 1% +- 0.42). Those 41
  were slow for the client, and no others were.
- Each injected sleep really took 50.07 to 50.27 ms. The server records that
  figure, not the 50 it was asked for.
- Under Autopsy: 15,436 events, none lost, all 32 server threads within the
  limit against the kernel.

## Why the timetable is fixed in advance

With a single connection, requests queue up behind each slow one:

| p99, one connection | ms |
|---|---|
| counted from when the request was sent | 1.0 |
| counted from when it was due | 64.9 |

Same run, same requests. Counting from "sent" hides the problem ("coordinated
omission"), so the load generator counts from "due".

## What I now believe

_Your sentence: why does the server write down how long the sleep really took?_

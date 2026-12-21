# Shift 14 — Perfetto, summary, README

**Result: passed by the checker, 2026-12-21; the look in the Perfetto UI is yours to
do (below). The trace of a lock run, 545 slow requests and 10,795 slices,
agrees with the text report, the table and the blame table to the nanosecond.**

## What was built

- **`-p file`**: the slow requests as a trace for the Perfetto UI. One track per
  thread, three levels: the request; its states (on CPU, runnable, blocked);
  and under those, the causes, in the same words as the text.
- **A summary** of all slow requests together, by kind of cause, with the biggest
  single cause of each kind:

      All 545 slow requests together, 16295.722 ms; what took their time:
          14912.984 ms   91.5%   waiting for a lock
           1846.742 ms   11.3%      biggest: waiting for a lock held by thread 87074
           1003.150 ms    6.2%   sleeping because it asked to
            368.953 ms    2.3%   running on the CPU

  The first version listed every cause on its own. In a lock run, every holder
  was its own line, and 28% of the time ended up in "73 smaller causes". Grouped
  by kind, the answer is in the first line.
- **README.md**: what Autopsy is, how to build and use it, the accuracy and
  cost tables, five design notes, limits.

## One source for the words

The text, the trace and the two CSV files are four ways of saying the same
thing, so they must not drift apart. The wording now lives in two functions in
`report.hpp`: `pieces_of()` for a time asleep and `waiting_text()` for a wait for
a CPU. Everything else calls them. This change could have altered the text
report, so all 8 tests were run before going on: they pass.

## Times without loss

The clock counts nanoseconds since the machine started: about 15 digits. The
trace format wants microseconds, and readers keep them in a double, which holds
about 15.9 digits. So the trace counts from the start of the first slow request
and writes three decimals ("1234.567"), which is every nanosecond exactly.

## The proof

`tools/check_trace.py TRACE REPORT REQUESTS BLAME` checks seven things: the slices nest
(request > state > cause), the states of each request follow each other without
gaps, each state's time is the table's, the causes add up to their state, the
slowest request is the same line for line, the summary is the same line for line,
and every holder, signaller and wait is the blame table's, with the same start and
end. On the lock run: 13 lines of detail, 13 of summary, 8,016 blame rows.

Then it had to fail. Four traces were changed on purpose:

| Change | Caught by |
|---|---|
| one cause 1 ns longer | nesting, and the causes no longer add up |
| one lock holder renamed | the blame table (not at first: B49) |
| one state taken out | a gap in the request, and the table |
| one cause given the wrong kind | the summary and the blame table |

## The look in Perfetto (M4)

1. Open https://ui.perfetto.dev in a browser.
2. "Open trace file", and pick `build/trace/lock.json`. The file is read inside the
   browser; nothing is uploaded.
3. Find a thread's track and click a long slice "request ...". Under it, "blocked"
   and inside that the causes, such as "waiting for a lock held by thread ...".
4. Compare with `build/trace/lock.txt`: "The slowest one in detail" names the
   request; the slices of that request should show the same lines, in the same
   order as "in order:".

## What went wrong on the way

- The two first recordings were INVALID: Windows was correcting the clock by
  more than 2,000 ppm. They were still good enough to test the trace, because it
  only has to agree with the report from the same run. The final ones were taken
  when the clock was steady (lock: exit 0).
- The signal run disagrees with the kernel for its helper thread, as in Shift 13
  (B20). That is about the check, not the trace.
- The checker missed a wrong lock holder (B49); the design's file list was out of
  date (B50).

## Run it again

    sudo build/autopsy -t 1 -c r.csv -l b.csv -p t.json -o run.rec -- build/server --until-idle --inject lock=50ms@1% > report.txt
    build/loadgen --rate 500 --seconds 5           # in a second terminal, at the same time
    python3 tools/check_trace.py t.json report.txt r.csv b.csv
    build/autopsy -t 1 -r run.rec -p t2.json       # the same trace again, from the recording, without root

## What I now believe

_Your sentence: why is "the text and the trace agree" checked by a program, not by eye?_

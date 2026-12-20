# Autopsy — the shifts

Fifteen shifts. Each is one sitting and ends with a check that either passes or
does not. The design they build is in [DESIGN.md](DESIGN.md).

## How a shift runs

1. **Learn** — the two or three ideas this shift needs, before any code.
2. **Predict** — write down the number or output you expect *before* running
   anything. A check you did not predict cannot surprise you, and a surprise is
   where the learning is.
3. **Build** — one small change, explained line by line.
4. **Prove** — run the check. It is written below; do not soften it.
5. **Note** — three lines in `docs/notes/`: what you expected, what happened,
   what you now believe. These become the design notes and interview material.

Rules that keep mistakes out:

- Do not start a shift until the previous check passes.
- Ground truth comes first. Know what the right answer is before building the
  thing that measures it.
- One new kernel mechanism per shift. If two things are new and the result is
  wrong, you cannot tell which one broke.
- Commands that need root: unlock sudo with `sudo -v`; `sudo -k` locks it again.
- Commit at the end of every shift.
- Every problem found goes into [`bugs.md`](../bugs.md) when it is found:
  environment and tooling problems, our bugs, wrong guesses, and quirks we
  decide to accept. Entries stay after they are fixed.
- Every measurement checks clock skew across its own span and throws itself
  away if the check fails (DESIGN §2.1). `build/clockcheck` must pass before
  any session of measuring.

---

## M1 — per-thread time that matches the kernel

### Shift 0 — Workbench
- **Learn:** what eBPF is; the verifier; BTF and CO-RE; what a skeleton is.
- **Build:** install the toolchain; find working `bpftool` and `perf` binaries
  for the WSL kernel; generate `vmlinux.h`; CMake build; a ten-line program
  that counts `sched_switch` per CPU; `git init`.
- **Prove:** the counter rises, and `bpftool prog list` shows your program.
- **Trap:** Ubuntu's `perf`/`bpftool` wrappers refuse the WSL kernel. Use the
  real binary underneath, or build bpftool from source.

### Shift 1 — Ground truth before the tool
- **Learn:** the three thread states; what the run queue is; how to read
  `/proc/<pid>/task/<tid>/schedstat` (CPU ns, run-queue wait ns).
- **Build:** `testbed/targets/pattern.cpp`: threads that burn 10 ms then sleep
  20 ms; a mode that pins two burners to one core. `tools/clockcheck.cpp` and
  `common/clock_skew.hpp`: the clock guard.
- **Predict:** on-CPU, runnable and blocked time for each mode, on paper.
- **Prove:** `clockcheck` passes; then `schedstat` agrees with your paper numbers within 1%
  (`solo` runs longer for known reasons, bugs.md B11), with the run's own skew
  check passing; then `tools/perf_check.sh` agrees with `schedstat`. No Autopsy code is involved yet. That is the point.
- **Trap:** the kernel's `pid` is a thread id; its `tgid` is what you call the
  process id.
- **Trap (found):** on this machine two time-sync programs fought over the
  clock and slowed `CLOCK_MONOTONIC` by up to 10%. It showed up as two threads
  sharing one core each "using" 2000 ms of CPU in 3600 ms of wall time.

### Shift 2 — Scheduler probes
- **Learn:** `tp_btf` programs; the `sched_switch` arguments; the ring buffer;
  filtering in the kernel.
- **Build:** `events.h`; probes for switch, waking, wakeup, wakeup_new, exit;
  a minimal collector that starts the target and prints each event.
- **Prove:** for the Shift 1 target, read 30 printed events and explain every
  one. Events for other processes: zero.
- **Trap:** `preempt == true` means runnable even if `prev_state` is non-zero.
  The idle thread is pid 0 on every CPU; never key anything on it.
- **Trap (found):** the pid in a kernel event is not the pid `ps` shows inside
  WSL. Filter on the translated id (DESIGN §4.2; bugs.md B12).

### Shift 3 — The SPSC queue
- **Learn:** atomics and memory ordering (`relaxed`, `acquire`, `release`);
  false sharing; why one producer and one consumer need no locks.
- **Build:** `spsc_queue.hpp`; unit tests; a two-thread stress test passing
  100 million numbered items.
- **Prove:** every item arrives once, in order; clean under ThreadSanitizer.
  Measure items per second and write it down.
- **Trap:** a full queue must return "full" and be counted, never block or
  overwrite.

### Shift 4 — State machine, record and replay
- **Learn:** DESIGN §5.3; why the aggregator is a pure function.
- **Build:** binary event recording; the aggregator; replay from file; unit
  tests from hand-written event sequences, including impossible ones.
- **Prove (M1):** per-thread on-CPU and runnable time within 1% of `schedstat`
  on both Shift 1 modes; on-CPU + runnable + blocked equals thread lifetime.
  *Amended:* `schedstat` itself miscounts waits after a wakeup (bugs.md, B19).
  That difference is accepted only in its known direction and size; CPU plus
  runnable must still agree within 1%, and turns must be equal.
- **Trap:** a thread that existed before you attached has an unknown state
  until its first event. Start the target after the probes.

### Shift 5 — Loss and order, before anything depends on them
- **Learn:** DESIGN §4.5 and §5.2; why wrong numbers are worse than none.
- **Build:** drop counter in the kernel and at the queue; reorder window;
  `late` and impossible-transition counters; an end-of-run health line.
- **Prove:** shrink the ring buffer to 4 KB under load: drops are reported and
  the run is marked incomplete. Restore it: drops, late, impossible all zero.
- **Trap:** a silent drop looks exactly like a thread that blocked for a long
  time. Only the counters tell them apart.

## M2 — one ledger per slow request

### Shift 6 — Testbed server
- **Learn:** thread-per-request servers; open-loop load; coordinated omission.
- **Build:** `server.cpp` with `request_start`/`request_end`; `loadgen.cpp`;
  one truth record per request; an `--inject sleep=50ms@1%` switch.
- **Prove:** the load generator's histogram shows a fast median and a slow
  tail that matches the injection rate.
- **Trap:** if the compiler inlines the marker functions the uprobe has
  nothing to attach to. Check with `nm`.

### Shift 7 — Request scoping and retention
- **Learn:** uprobes and what they cost; BPF hash maps; tail-based sampling.
- **Build:** uprobes emitting `REQ_START`/`REQ_END`; per-request ledgers;
  threshold; text output; drop-counter comparison for `INCOMPLETE`.
- **Prove (M2):** every slow request has a ledger; each sums exactly to its
  kernel total and within 1% of the server's truth record; fast requests
  produce no output.
- **Trap:** if a ledger of 10 ms or more misses by over 1%, it is a bug. The
  only legitimate gap is the few microseconds of probe cost.

## M3 — reasons and blame

### Shift 8 — Locks
- **Learn:** how a mutex uses `futex`; DESIGN §4.3, §4.4, §5.5.
- **Build:** lock-convoy fault; syscall capture at block time; the
  waking/wakeup join; the "blocked on lock … woken by" line.
- **Prove:** lock time within 10% of truth; blamed thread equals the logged
  holder in at least 95% of intervals. Then add a condition-variable fault and
  confirm it is *not* reported as "held by".
- **Trap:** the waker is whoever was on the CPU when the wake happened. For a
  timeout that is a bystander.

### Shift 9 — CPU quota and noisy neighbours
- **Learn:** CFS bandwidth: quota, period, throttling; `cpu.stat`.
- **Build:** quota fault (`systemd-run --scope -p CPUQuota=…`); throttle
  kprobes; the overlap computation; hog fault and run-queue blame.
- **Prove:** throttled time within 10% of the `cpu.stat` delta; under the hog,
  the time goes to "runnable" and names the hog, not to "quota".
- **Trap:** a throttled thread looks runnable, not blocked. Without the
  overlap, quota pauses are misfiled as CPU contention.

### Shift 10 — Disk
- **Learn:** what `fsync` waits for; `in_iowait`; loop devices; `dm-delay`.
- **Build:** slow-device setup and teardown scripts; fsync fault; disk line.
- **Prove:** disk time within 10% of the time measured around `fsync()`.
- **Trap:** part of an `fsync` wait is a journal wait that does not set
  `in_iowait`. The syscall is the primary evidence, the flag is secondary.

### Shift 11 — Network and page faults
- **Learn:** TCP retransmission timers; `netem`; minor and major faults.
- **Build:** loss fault on loopback; socket-to-thread map; retransmit events;
  page-fault line.
- **Prove (M3):** requests with a retransmit show it with a count that matches
  the kernel's counters; every ledger line has been populated by some fault.
- **Trap:** retransmits happen in timer context, not in your thread. The
  socket, not the current thread, links them to a request.

## M4 — numbers

### Shift 12 — Accuracy harness
- **Build:** one script per fault: set up, run load, collect ledgers and truth
  records, compute accuracy, tear down. Five runs each.
- **Prove:** an accuracy table generated by a single command. Report what you
  measure; a fault that scores 70% with an explanation is a better result than
  an unexplained 95%.

### Shift 13 — Overhead
- **Learn:** how to benchmark on a noisy machine: alternate on/off runs, pin
  cores, report median and spread.
- **Build:** overhead script at three load levels; then tune one knob at a
  time: record size, ring-buffer wakeup batching (done in Shift 10, tune it here), request-scoped filtering,
  sharded buffers.
- **Prove:** throughput and p99 change with Autopsy attached, at three loads,
  plus the highest event rate with zero drops.
- **Trap:** changing two knobs between measurements teaches you nothing.

### Shift 14 — Perfetto, summary, README
- **Build:** trace-event JSON export; top-causes summary; README with the
  results tables and the five design notes.
- **Prove (M4):** a slow request opens in the Perfetto UI and its slices match
  its text ledger line for line.

## Stretch
Follow a request across a thread handoff by carrying the request id along
wakeup chains; then profile Driftline (platform threads) and write up one real
bottleneck.

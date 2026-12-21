# Autopsy — design

Autopsy answers one question: for this one slow request, where did every
millisecond of wall-clock time go?

This file is the reference design. The build order lives in [SHIFTS.md](SHIFTS.md).
Anything marked **verify** is a claim about kernel behaviour that a named shift
must confirm on this machine before code depends on it.

## 1. The invariant everything hangs on

At every instant a thread is in exactly one of three states:

| State    | Meaning                                    |
|----------|--------------------------------------------|
| RUNNING  | executing on a CPU                         |
| RUNNABLE | wants a CPU, does not have one             |
| BLOCKED  | waiting for something other than a CPU     |

A request (version one: one request = one thread) starts at time `t0` and ends
at `t1`. The scheduler tells us every state change in between. Those changes
cut `[t0, t1]` into intervals that do not overlap and leave no gaps, so

    sum of all ledger lines == t1 - t0        (exactly, in kernel time)

The ledger is never "roughly right". If the lines do not add up, an event was
lost or the state machine has a bug, and the ledger must say so. Every later
feature (reasons, blame) only *relabels* an interval. Nothing may add or remove
time.

## 2. What this machine can do (checked 2026-11-12)

| Need                               | Found                                              |
|------------------------------------|----------------------------------------------------|
| Kernel ≥ 5.8                       | 6.6.87.2 (WSL2), 12 CPUs, 3 GB RAM                 |
| BTF                                | `/sys/kernel/btf/vmlinux` present                  |
| BPF, JIT, tracepoints, kprobes, uprobes, syscall tracepoints | all `=y`                 |
| CPU quota (`CFS_BANDWIDTH`), cgroup v2 with `cpu` controller | yes                      |
| `throttle_cfs_rq` / `unthrottle_cfs_rq` visible in kallsyms  | yes, so a kprobe is possible |
| `sch_netem` (packet loss), `dm-delay` (slow disk)            | shipped as modules, not loaded |
| Per-thread scheduler stats (`SCHEDSTATS`, `SCHED_INFO`)      | yes: `/proc/<pid>/task/<tid>/schedstat` |
| `kprobe.multi` (`FPROBE`)          | **not** available; use plain kprobes               |
| Toolchain (clang, gcc, cmake, bpftool, libbpf, perf)         | **nothing installed yet** (Shift 0) |
| Root                               | sudo asks for a password                           |

WSL2 consequences:

- Ubuntu's `perf` and `bpftool` packages are built for Ubuntu kernels and their
  wrapper scripts refuse to run on the WSL kernel. Shift 0 finds the real
  binaries or builds bpftool from source. **verify**
- WSL2 is a virtual machine. When Windows takes a virtual CPU away, the guest
  kernel cannot see it; that time shows up as "on CPU". The ledger still adds
  up, but benchmark numbers are noisier than on bare metal. Repeat runs and
  report medians.

### 2.1 Two timebases, and a clock fight on this machine (found in Shift 1)

The kernel keeps two families of clocks:

| Family   | Clocks | Adjusted by time sync? |
|----------|--------|------------------------|
| ADJUSTED | `CLOCK_MONOTONIC`, `CLOCK_REALTIME`, sleeps and timers, `bpf_ktime_get_ns()` (every Autopsy timestamp) | yes |
| RAW      | `CLOCK_MONOTONIC_RAW`, scheduler accounting: `schedstat`, thread CPU time, `perf` timestamps, cgroup `cpu.stat` | no |

Measured on 2026-11-12: `CLOCK_MONOTONIC` ran at 0.9009x the Windows host
clock while `CLOCK_MONOTONIC_RAW` ran at 1.0000x. `adjtimex` showed tick 9000
(nominal 10000, the largest slow-down the kernel permits). Symptom: two
threads on one core each "used" 2000 ms of CPU in 3600 ms of wall time.

What the logs and a 20 ms poll of `adjtimex` show (2026-11-12 and 2026-12-14):

- Something **steps** the clock forward by 0.2–3.6 s every ~30 s (the journal
  logs "Clock change detected" at that interval).
- Something **slows** the clock by rewriting the kernel's tick and frequency
  every 4–8 s (tick seen between 9000 and 10003; 9810 means 1.9% slow).
- First guess, now **disproved**: that the stepper was `systemd-timesyncd`
  (Ubuntu's NTP client, whose 32 s poll matched the cadence). It was disabled
  on 2026-12-14 06:55. Steps at ~30 s and the slow-down both continued, and
  the Linux clock then fell behind Windows by 0.24 s every 10 s between steps.
- Neither party is a process in this distro. All WSL2 distros share one
  kernel. The `docker-desktop` distro is running and is the next suspect;
  WSL's own host time sync is the other. Docker has not yet actually been
  stopped for a test (its distro stayed Running after "Quit"), so this is
  still open.
- The fight is **intermittent**. 08:29–08:33 the same day: quiet for 40 s,
  then +7700 ppm, then quiet for 150 s (tick within 9999–10012). The ~30 s
  steps went on throughout. One flare-up coincided with a Windows power-source
  change event; one coincidence proves nothing.
- **Current state (2026-12-16):** WSL had restarted (exact time unknown) with
  `systemd-timesyncd` still disabled. A 60 s check and then a 300 s check
  found no window over the limit (worst +1415 ppm), tick stayed within
  9998–10014, and the ~30 s steps were all under 20 ms. Docker Desktop was
  running throughout, so Docker alone does not cause the fight. Best reading:
  the fight needed both an NTP client inside WSL and the host sync, and the
  restart cleared the extreme settings left over from it. That is consistent
  with the evidence but not proven, so the per-measurement check stays, and
  `clockcheck 300` is the preflight before any long benchmark.
- `systemd-timesyncd` is left disabled: WSL takes its time from Windows, so a
  second NTP client inside it only adds another party to the fight.
- The adjustment changes every few seconds, so a quick check can pass by luck.
  Hence the rule below that every measurement checks skew across its own span.

Rules that follow:

1. Never subtract or compare durations across the two families unless the
   skew is under 2000 ppm **over the span of that measurement**: read a
   `ClockPair` at the start and the end (`common/clock_skew.hpp`). `pattern`
   does this and marks its output INVALID otherwise; the collector and every
   benchmark script must do the same. `build/clockcheck` is the 40-second
   preflight.
2. A ledger is internally consistent regardless (all its timestamps are
   ADJUSTED), but under skew its milliseconds are not real milliseconds.
3. Ground truth of the form "wall time - thread CPU time" takes wall time from
   `CLOCK_MONOTONIC_RAW`.
4. The CPU-quota period is a timer (ADJUSTED) while `cpu.stat` counts in
   scheduler time (RAW). In Shift 9 the skew was at most 830 ppm, so this is
   worth less than 0.1%.

## 3. Architecture

```
            KERNEL (eBPF, C)                         USER SPACE (C++20)

 sched_switch ──┐
 sched_waking ──┤                               ┌─────────┐  SPSC   ┌────────────┐
 sched_wakeup ──┤   filter by      ring         │ reader  │  queue  │ aggregator │
 uprobes ───────┼── target process ─ buffer ───▶│ thread  │────────▶│  reorder   │
 throttle ──────┤   (in kernel)                 └─────────┘         │  state     │
 tcp_retransmit ┘                                                   │  machine   │
                    drop counter ──────────────────────────────────▶│  retention │
                                                                    └─────┬──────┘
                                                        slow requests only│
                                              ┌──────────────┬────────────┴───┐
                                              ▼              ▼                ▼
                                        text ledger    Perfetto trace    summary of
                                                        (JSON)           top causes
```

Three rules shape it:

1. **Filter in the kernel.** A probe on `sched_switch` runs on every context
   switch on the machine. It must decide "not my process" in a few instructions
   and return without writing anything.
2. **The aggregator is a pure function** from an event stream to ledgers. It
   never touches the kernel. That means events can be recorded to a file and
   replayed, and the state machine can be unit-tested with hand-written event
   sequences, without root.
3. **Loss is visible.** Every place that can drop data counts the drops, and
   that count reaches the ledger.

## 4. Kernel side

### 4.1 Probes

| Probe | Type | What it gives | Milestone |
|-------|------|---------------|-----------|
| `sched_switch` | `tp_btf` | prev thread leaves CPU, next thread gets it | M1 |
| `sched_waking` | `tp_btf` | **who** is waking a thread (runs in the waker's context) | M1 (M3 for blame) |
| `sched_wakeup` | `tp_btf` | **when** a thread became runnable, and on which CPU | M1 |
| `sched_wakeup_new` | `tp_btf` | a new thread's first runnable moment | M1 |
| `sched_process_exit` | `tp_btf` | clean up per-thread state | M1 |
| `request_start` / `request_end` in the target binary | uprobe | request boundaries | M2 |
| `sched_migrate_task` | `tp_btf` | a waiting thread is moved to another CPU's queue | M3 |
| `throttle_cfs_rq` / `unthrottle_cfs_rq` | `fexit` / `fentry` | CPU-quota pause windows per (cgroup, CPU) | M3 |
| `tcp_retransmit_skb` | `tp_btf` | a packet sent again on one of our connections | M3 |
| `tcp_destroy_sock` | `tp_btf` | a connection is gone; forget it | M3 |

`tp_btf` programs receive real kernel pointers (`struct task_struct *`) that
the verifier understands through BTF, so fields are read directly and the
program stays portable across kernel versions (CO-RE).

The target process id is a read-only global set before the program is loaded.
An event is emitted from `sched_switch` only if `prev` or `next` belongs to
the target, or if one of the target's threads waits for this CPU and is not
paused by a quota there. The second kind shows who is being served instead.

Every probe reads the clock before anything else (bugs.md, B20 and B29).

### 4.2 Reading `sched_switch` correctly

Signature on this kernel: `(bool preempt, task_struct *prev, task_struct *next,
unsigned int prev_state)`.

- `prev->on_rq != 0` → `prev` is still on the run queue: **RUNNABLE**.
- otherwise → `prev` gave up the CPU to wait for something: **BLOCKED**.

  `prev_state` alone is not enough: a thread about to sleep with a signal
  waiting keeps running, yet `prev_state` still says "sleeping". (Kernel 6.6;
  6.12 changed when a sleeper leaves the run queue, so recheck there.)

- `next` becomes **RUNNING**.

One event describes both threads, so one switch costs one ring-buffer record.
The same record names "who took my CPU" (`next`, when ours was preempted) and
"who had the CPU just before I got it" (`prev`, when ours is switched in).
That is the blame for run-queue waits, and it costs nothing extra.

**Ids (bugs.md, B12).** WSL runs Ubuntu in its own PID namespace, so
`task->pid` and `task->tgid` in a probe are global ids, different from those
shown by `ps` and `/proc`. Rule: events and ledgers use the global id, which is
unique across the machine. The process filter takes the id the user typed and
translates it once, when the target calls exec: `bpf_get_ns_current_pid_tgid()`
only works for the current task, and at that moment the target is the current
task. After that the filter is one integer comparison. `EV_EXEC` and `EV_NEW`
also carry the thread's inner id (`thread_pid->numbers[level]`), so output can
show the ids that `ps` and `schedstat` use. Verified in Shift 2.

### 4.3 Why a thread blocked: read it at block time

When `prev` blocks, the probe inspects it once:

- `bpf_task_pt_regs(prev)->orig_ax` is the system call it is inside (x86-64),
  or −1 if it is not in a system call (for example a page fault). The first
  two argument registers are captured too; for `futex` they are the lock
  address and the operation.
- `prev->in_iowait` says the kernel considers this a disk wait. It is only the
  second piece of evidence: in Shift 10 it was off for 79 to 90% of the time
  blocked in `fsync` on two disks.

- If the call works on one socket (`recv*`, `send*`, `read`, `write`, `connect`,
  `accept`), the probe follows the file number to the socket and notes the other
  end and the kernel's count of packets sent again. It also remembers the
  connection, so that a later resend, which happens in a timer while any thread
  may be running, can be linked to the thread that waits.

This puts zero cost on the system-call fast path: nothing is attached to
syscall entry at all. Checked in Shift 8: sleeps, locks, signals and timeouts
were all recognised from the saved registers.

### 4.4 Who woke it: two tracepoints, joined in the kernel

`sched_wakeup` can run on the *target* CPU on behalf of a remote waker, so the
"current thread" there is not reliably the waker. `sched_waking` always runs in
the waker's context, but can fire before the sleeper has finished switching
out, which would scramble event order.

So: `sched_waking` writes `{waker tid, waker's syscall}` into a map keyed by
the sleeper's tid. `sched_wakeup` reads that entry, deletes it, and emits a
single WAKEUP event carrying both the correct waker and a timestamp that is
always after the sleeper's switch-out. Checked in Shift 8. If an interrupt does
the waking, the "current thread" is a bystander; the waker's system call tells
the two apart (bugs.md, B15).

### 4.5 Transport and loss

One BPF ring buffer, fixed-size records, each stamped with
`bpf_ktime_get_ns()` (CLOCK_MONOTONIC, comparable across CPUs).

The probes do not wake the collector for each event; that can push the watched
thread off its CPU, which is a new event, and so on (bugs.md, B25). The collector
empties the buffer every 20 ms, and is called only if it is a quarter full.

What the probes cost was measured and cut in Shift 13 (docs/notes/shift-13.md).
They read kernel fields directly wherever the verifier knows the pointer's type,
and use `bpf_probe_read_kernel` only for tables of pointers. What they remember
about a thread between events (its waker, the CPU it queues for) is kept in task
storage on the thread itself, not in hash tables shared by all CPUs. Request
markers should start with a `nop`: the kernel skips it, where most other first
instructions cost a second trap.

If `bpf_ringbuf_reserve` fails, the event is gone. The probe increments a
global drop counter. The kernel can also skip a probe that would interrupt
itself; `recursion_misses` counts those. `REQ_START` and `REQ_END` events carry the counter's
current value. If the two values differ, something was dropped somewhere on
the machine while the request was alive, and the ledger is marked
`INCOMPLETE`. This is deliberately conservative: it may flag a ledger that was
not actually affected, and it will not pass one that was. If it flags too
many, refine with per-CPU sequence numbers later.

## 5. User side

### 5.1 Threads

- **Reader thread**: polls the ring buffer, copies records into an SPSC queue.
- **Aggregator thread**: pops from the queue and does all the thinking.

One ring buffer, one reader, one queue. One ring buffer per CPU was tried in
Shift 13 and measured: the probes were no faster, and at the highest event rates
more was lost. All losses happen in the queue, because the aggregator is the
slowest step (bugs.md, B48), so the single buffer stays.

The SPSC queue is a fixed-capacity ring of trivially copyable records with two
atomic indices on separate cache lines. If it is full the reader counts a drop
(same INCOMPLETE rule as the kernel side) and never blocks.

### 5.2 Reorder window

Records from different CPUs can land in the ring buffer slightly out of
timestamp order (the timestamp is taken a moment before the slot is reserved,
and Windows can pause a virtual CPU in between).
The aggregator holds events in a min-heap and releases those older than
`newest timestamp − window` (250 ms; it only delays the analysis, not the
target). An event that arrives older
than what was already released is counted as `late`; a healthy run has zero.
Measured under heavy load (Shift 7): about 1 event in 100 arrived out of order,
at most 1.6 ms. On a machine disturbed by Windows, 4 ms was seen.

### 5.3 The state machine

Per thread: current state, when it began, and the reason/blame attached to it.

| Event | Effect |
|-------|--------|
| `REQ_START` on thread T | T is RUNNING by definition (it is executing the probe). Open a ledger. |
| SWITCH, T is `prev`, runnable | close RUNNING, open RUNNABLE (blame: `next`) |
| SWITCH, T is `prev`, blocked | close RUNNING, open BLOCKED (reason from §4.3) |
| WAKEUP of T | only if BLOCKED: close it (blame: waker), open RUNNABLE. In any other state: ignore and count. |
| SWITCH, T is `next` | close RUNNABLE (blame: `prev`), open RUNNING |
| `REQ_END` on T | close the current interval; T must be RUNNING. Finalise. |

Anything not in this table (switched in while already RUNNING, `REQ_END`
while BLOCKED, …) is an impossible transition. It is counted and the ledger is
marked `INCONSISTENT`. Impossible transitions are how lost events and bugs
announce themselves; they are never silently repaired.

The time before an impossible transition is put under `unknown`, so the totals
still add up without guessing.

Because a request is seeded RUNNING at `REQ_START`, it does not matter what the
thread was doing before Autopsy attached.

### 5.4 From intervals to ledger lines

| Ledger line | Interval | Evidence | Blame |
|-------------|----------|----------|-------|
| on CPU | RUNNING | — | — |
| runnable, waiting for CPU | RUNNABLE, outside throttle windows | — | thread that held the core |
| paused by cgroup CPU quota | RUNNABLE ∩ throttle window of T's cgroup on T's CPU | throttle kprobes; cross-check `cpu.stat` | the quota |
| blocked on lock | BLOCKED in `futex` (a wait operation) | syscall number + op | the waker, only if the waker was itself inside `futex` |
| blocked on disk | BLOCKED in `fsync` and its relatives, or `in_iowait` set | syscall number, flag | "the disk" if the flag is set, else "the file system" (its journal) |
| blocked on network | BLOCKED in a call on one socket | syscall number and the socket behind its file number | the other end; packets our side sent again |
| page fault | BLOCKED, not in a syscall, `in_iowait` set | `orig_ax == −1`, flag | the disk |
| memory map | BLOCKED, not in a syscall, flag not set | `orig_ax == −1` | — (usually the program's memory map; not proven each time) |
| blocked, other | every other BLOCKED interval | syscall name printed | — |

"Blocked, other" is a real line, not an error. Unknown time is shown as
unknown; it is never folded into a named cause.

Throttling needs care: a throttled thread is *not* blocked. The kernel keeps
it in the runnable state and simply stops picking it. So quota pauses hide
inside RUNNABLE intervals and are separated only by overlapping them with the
throttle windows. Checked in Shift 9 against `cpu.stat`: the sums differ by at
most 0.4%. The throttle code changed in later kernels, so this is tied to 6.6.

How a wait is divided: each CPU has a list of our threads waiting for it. At
every change on that CPU (a switch, a pause, a resume, a thread moved here or
away) the time since the last change is given to everyone on the list, with the
cause that held during it:

1. paused by the quota, if any of the target's control groups is paused there.
   This comes first, even if another program is running meanwhile;
2. otherwise "behind X", the thread that has the CPU;
3. otherwise the CPU was free, and the time is what waking it up takes.

The parts add up to the RUNNABLE time exactly; a run where they do not is
INVALID. "Behind X" names who had the CPU, which is not always who used most of
it: a thread can also wait behind others of its own program.

### 5.5 Lock blame, stated honestly

**Is it a lock?** glibc waits for a contended mutex with a plain `FUTEX_WAIT`
for the value 2 and no timeout. Condition variables, semaphores and joins use
`FUTEX_WAIT_BITSET`. This is a fact about glibc, not a promise of the kernel, so
the testbed checks both. Only the first kind is ever reported as "held by".

**Who held it?** Not simply the thread that did the waking: in a queue that is
the one just ahead, which may have held the lock for an instant (bugs.md, B26).
While somebody waits, every unlock wakes a waiter. So the wakeups of *all* the
lock's waiters show every change of hands, and a wait is cut into stretches,
each with its own holder.

**When is nobody named?** If the waker was not inside a `futex` wake call for
that very address. Then it was a bystander, for example after a timeout.

**Known gaps:**
- A thread that takes and frees the lock before the woken one gets there leaves
  no trace. In the testbed this was about 0.1% of the time.
- A stretch includes the moment the lock is free and being handed over.
- Locks not built on this glibc pattern (spinlocks, `std::atomic::wait(2)`,
  other runtimes) are not recognised, or are taken for one another.

The testbed logs every hold, and `tools/check_blame.py` compares.

### 5.6 Tail-based retention

Requests of at least `-t` milliseconds are slow (default 10). While a request
is open the aggregator keeps its interval list. At `REQ_END`:
faster than the threshold → update summary counters and free the list; slower
→ emit ledger and trace. A `REQ_START` on a thread that already has an open
request means the `REQ_END` was lost: the old one is counted as lost.

### 5.7 Outputs

- Text ledger per slow request, with `INCOMPLETE` / `INCONSISTENT` flags.
- Perfetto: Chrome trace-event JSON, one track per thread. Three levels: the
  request, its intervals (on CPU, runnable, blocked), and their causes. Times in
  microseconds with three decimals, counted from the first slow request, so no
  nanosecond is lost. The Perfetto UI opens this directly; no protobuf needed.
- Summary: all slow requests together, by kind of cause (a lock, the disk, a
  CPU another thread had, ...), with the biggest single cause of each kind.
- The text, the trace and both CSV files get their words from the same functions
  in `report.hpp`; `tools/check_trace.py` checks that they agree to the
  nanosecond (Shift 14).

## 6. The testbed and ground truth

A C++ server with one thread per connection, where that thread handles each
request from start to finish, plus an open-loop load generator (fixed arrival
rate, so a slow server cannot slow the load down and hide its own latency).

`request_start(id)` and `request_end(id)` are empty `noinline extern "C"`
functions: stable symbols for the uprobes.

| Fault | Injection | Ground truth the server records |
|-------|-----------|---------------------------------|
| lock convoy | helper thread holds a mutex for a fixed time | time around `lock()`; holder tid and hold interval |
| slow disk | `fsync` on ext4 on a loop device behind `dm-delay` | time around `fsync()` |
| packet loss | `tc netem loss` on the loopback of a private network namespace | time around the call to another server; `TCP_INFO` retransmit counters |
| page fault | pages of a mapped file, dropped from memory first | time around touching them; the kernel's count of major faults |
| CPU quota | server in a cgroup with a tight `cpu.max` | wall time − thread CPU time of a burn loop; `cpu.stat` delta |
| noisy neighbour | CPU hog pinned to the same core | wall time − thread CPU time of a burn loop |

The server writes one truth record per request, timed with CLOCK_MONOTONIC,
the same clock the kernel events use.

    accuracy(fault) = 1 −  sum over requests of |Autopsy's time − true time|
                          ─────────────────────────────────────────────────
                                       sum of the true times

"Autopsy's time" is what it gives to the correct cause. A plain ratio of the two
sums would let too much in one request hide too little in another. A request that
Autopsy does not report counts as a complete miss, and time given to this cause in
a request without the fault counts against it. One command measures it for every
fault: `sudo tools/accuracy.sh`.

Before the tool is trusted on the testbed, M1 checks it against the kernel's
own accounting (`schedstat`, `perf sched`) on a program simple enough to
predict by hand.

## 7. Where this design departs from the brief

| Brief says | Design does | Why |
|------------|-------------|-----|
| take the waker from `sched_wakeup` | waker from `sched_waking`, timestamp from `sched_wakeup` | the waker is only reliable in `sched_waking` |
| probes on futex syscalls and page faults | read the syscall from the thread's saved registers when it blocks | no cost on the syscall path; one mechanism covers every reason |
| reader threads, several queues | one reader and one queue first | add parallelism only when a measurement asks for it |
| buffer events per request | buffer intervals per request | smaller, and the state machine runs once |
| mark affected ledgers incomplete | mark every ledger open during any drop | simple and never wrong in the dangerous direction |
| M1 matches `perf sched` | match `schedstat` first, `perf sched` if it runs on WSL2 | `schedstat` needs no extra tooling |

## 8. Known limits of version one

- One thread per request. A request that hops threads is not followed.
- x86-64 only (the saved-register trick is architecture-specific).
- One target process.
- Hypervisor steal time is counted as on-CPU.
- `read`/`write` on a file without `in_iowait` land in "blocked, other".
- `poll`, `select` and `epoll_wait` watch many sockets and are listed by name
  only (bugs.md, B36).
- Packets the *other* side has to send again are not seen; the wait is.
- A quota on any control group above the target's is followed too, up to 16
  levels. Tested with hand-made events only, not on a real parent group.
- The control groups are looked up when the program starts. If it is moved to
  another group later, that group's quota is not seen.

## 9. Repository layout

```
bpf/         autopsy.bpf.c        kernel programs
             events.h             record layout shared by kernel and collector
collector/   main.cpp             load, attach, read the ring buffer, start the aggregator
             spsc_queue.hpp  pipeline.hpp      reader -> queue -> aggregator
             reorder.hpp  analysis.hpp  thread_ledger.hpp  request_ledger.hpp
             report.hpp           text report, CSV files, the cause wording
             trace.hpp            Perfetto trace
             recording.hpp  event_printer.hpp  syscalls.hpp
common/      clock_skew.hpp       the clock guard
testbed/     server.cpp  loadgen.cpp  hog.cpp  protocol.hpp  faults/  targets/
tests/       queue, pipeline, state-machine and testbed tests (no root needed)
tools/       accuracy, overhead, event-rate and probe-cost tests; checkers
warmup/      the first probe (Shift 0)
docs/        DESIGN.md  SHIFTS.md  notes/   (one note per shift)
```

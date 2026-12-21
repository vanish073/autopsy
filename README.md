# Autopsy

**For one slow request: where did every millisecond go?**

Autopsy watches a running program from inside the Linux kernel with eBPF. For
each request that was slow, it reports how long the request's thread was
running, waiting for a CPU and asleep, and *why* it slept: a lock (and which
thread held it), another thread's signal, the disk, the network (and how many
packets TCP had to send again), a page of memory, a CPU quota, or another
program that had the CPU.

Every nanosecond of a request is in exactly one line, so the lines add up to
the request's length exactly. Autopsy checks its own numbers against the
kernel's, and when it cannot be sure (events lost, the clock adjusted) it says
INCOMPLETE or INVALID instead of printing numbers that look right.

```
request 1171 on thread 87017: 78.765 ms
   on CPU         0.436 ms    0.6%   doing work
   runnable       0.027 ms    0.0%   ready, but waiting for a CPU
                  0.027 ms           about to run: the CPU was free
   blocked       78.303 ms   99.4%   asleep, waiting for something
                 50.218 ms           sleeping because it asked to (clock_nanosleep)
                 26.423 ms           waiting for a lock held by thread 87024
                  0.224 ms           waiting for a lock held by thread 87026
                  ...
   in order: on CPU 0.252, blocked 28.085, runnable 0.014, on CPU 0.046, blocked 50.218, ...

All 545 slow requests together, 16295.722 ms; what took their time:
    14912.984 ms   91.5%   waiting for a lock
     1846.742 ms   11.3%      biggest: waiting for a lock held by thread 87074
     1003.150 ms    6.2%   sleeping because it asked to
      368.953 ms    2.3%   running on the CPU
```

The same requests can be opened as a timeline in the [Perfetto UI](https://ui.perfetto.dev)
(`-p file`): one track per thread, each request split into its states and their causes.

## Build

Needs Linux 6.6 or newer with BTF (`/sys/kernel/btf/vmlinux`), x86-64, clang,
g++ 13 or newer, CMake, libbpf 1.3 and bpftool. Developed on WSL2 (kernel
6.6.87.2, Ubuntu 24.04).

    cmake -B build && cmake --build build
    cd build && ctest            # 8 tests, no root needed

## Use

The program marks its requests with two empty functions; Autopsy attaches to
them. Start them with a `nop`, which makes the attachment about four times
cheaper (see `testbed/server.cpp`):

```c++
extern "C" {
[[gnu::noipa, gnu::used, gnu::nocf_check]] void request_start(uint64_t id) { asm volatile("nop" : : "r"(id)); }
[[gnu::noipa, gnu::used, gnu::nocf_check]] void request_end(uint64_t id) { asm volatile("nop" : : "r"(id)); }
}
```

Then:

    sudo build/autopsy -t 10 -c slow.csv -l blame.csv -p trace.json -o run.rec -- ./your_server
    build/autopsy -t 10 -r run.rec          # look at a recording again, without root

| Option | |
|---|---|
| `-t ms` | a request is slow from this many milliseconds (default 10) |
| `-c file` | the slow requests as a table (CSV) |
| `-l file` | who is blamed for each wait in them (CSV) |
| `-p file` | the slow requests as a trace for the Perfetto UI |
| `-o file` / `-r file` | save the recording / replay one |
| `-m file` | the program with the markers, if the command only starts it (`taskset`, `systemd-run`) |
| `-a` | also the table of all threads |

A program without markers gets a report per thread instead. Exit status: 0 the
numbers can be trusted, 3 INCOMPLETE or INVALID, 4 they disagree with the
kernel.

## How well it works

**Accuracy.** A test server injects ten kinds of fault and measures, with its
own stopwatch and without Autopsy, how long each request really waited.
Accuracy is 1 minus the sum of all differences, taken without their sign,
divided by the true time. `sudo tools/accuracy.sh`, five runs each:

| Fault | Must be explained as | True waiting time | Accuracy (median) | Worst run |
|---|---|---|---|---|
| sleep | timer | 28,847 ms | 99.99% | 99.99% |
| signal | another thread's signal | 28,900 ms | 99.99% | 99.97% |
| timeout | signal that never came | 28,848 ms | 100.00% | 99.99% |
| lock | lock | 74,130 ms | 99.99% | 99.99% |
| pagefault | page of memory | 15,891 ms | 99.74% | 98.51% |
| fsync | disk, saving | 143,631 ms | 99.99% | 99.99% |
| read | disk, reading | 190,970 ms | 99.99% | 99.99% |
| loss | network | 45,993 ms | 99.99% | 99.99% |
| quota | CPU quota | 90,997 ms | 99.97% | 99.95% |
| hog | CPU busy | 9,401 ms | 99.92% | 99.77% |

The lock's holder was named right for 99.94% of the time, and every slow request
that asked another server had the right number of resent packets. The goal was
90%.

**Cost.** The same load with and without Autopsy, 12 rounds per load, each with
a second run without it to show the noise. `sudo tools/overhead.sh`:

| Load (requests/s) | What | Change with Autopsy |
|---|---|---|
| 500 | server CPU time per request | +5.3% |
| 2,000 | server CPU time per request | +3.7% |
| 8,000 | server CPU time per request | +6.6% |
| as fast as it can | requests answered per second | −2.6% |

No event was lost at any of these loads. Up to 160,000–250,000 events a second
are taken without loss; above that the analysis falls behind, and Autopsy says
INCOMPLETE (bugs.md, B48). The goal was under 5%: met at full speed, not yet
at every load.

## Five design notes

1. **Every nanosecond in exactly one state.** A thread is always running,
   waiting for a CPU, or asleep; the scheduler reports every change. So a
   request's ledger is not an estimate: its lines add up to its length, and if
   they do not, an event was lost and the report says so.
   ([DESIGN.md §1](docs/DESIGN.md), [Shift 4](docs/notes/shift-04.md))
2. **Ask why a thread sleeps at the moment it falls asleep.** The system call it
   is in and its arguments are still in the registers the kernel saved; a
   moment later they are gone. That is how a lock is told from a timer, a disk
   or a socket. ([DESIGN.md §4.3](docs/DESIGN.md), [Shift 8](docs/notes/shift-08.md),
   [Shift 11](docs/notes/shift-11.md))
3. **Blame only what the evidence shows.** The thread that woke a sleeper is
   not always the one it waited for; Autopsy names a lock's holders in order,
   without gaps, and says "not known" when it does not know.
   ([DESIGN.md §5.5](docs/DESIGN.md), [Shift 8](docs/notes/shift-08.md))
4. **Check the tool, and check the checker.** Every run is compared with the
   kernel's own counters, and every fault with the server's stopwatch. Data
   falsified on purpose must fail. Even the kernel was found booking some
   changes up to 2.6 ms late. ([Shift 1](docs/notes/shift-01.md),
   [Shift 12](docs/notes/shift-12.md), [bugs.md B37](bugs.md))
5. **Measure the cost one change at a time.** On a noisy machine every round
   has a control run; each change to the probes was measured on its own, and
   one that sounded right (a ring buffer per CPU) was measured, found no
   better, and removed. ([Shift 13](docs/notes/shift-13.md))

## Limits

One thread per request (a request handed to another thread is not followed),
x86-64 only, one target process. `poll` and `epoll_wait` are shown by name, not
as network waits. Time a hypervisor takes from a virtual CPU counts as running.
The full list is in [DESIGN.md §8](docs/DESIGN.md); every problem found on the
way, fixed or not, is in [bugs.md](bugs.md).

## Repository

| | |
|---|---|
| `bpf/` | the kernel programs and the record they send |
| `collector/` | the collector: reading, sorting, the ledger, reports, trace |
| `testbed/` | the test server with its faults, the load generator, small target programs |
| `tools/` | accuracy, overhead and event-rate tests; checkers; clock and probe-cost tools |
| `tests/` | tests that need no root |
| `docs/` | [DESIGN.md](docs/DESIGN.md), [SHIFTS.md](docs/SHIFTS.md) (how it was built, in 15 steps), notes for each step |

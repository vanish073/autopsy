# Bugs and issues

Every problem found while building Autopsy, including environment problems and
our own mistakes. An entry stays here after it is fixed: what broke, and how we
found out, is part of the record.

**Status:** `open` · `mitigated` (worked around, cause not fully gone) · `fixed` · `accepted` (understood, left as is on purpose)

**Kind:** `env` (machine or OS) · `tool` (third-party tooling) · `ours` (our code or our reasoning)

| ID | Title | Kind | Status | Found |
|----|-------|------|--------|-------|
| B1 | Ubuntu's `bpftool` and `perf` refuse to run on the WSL kernel | tool | fixed | 2026-11-12, Shift 0 |
| B2 | `sudo` cannot ask for a password without a terminal | tool | accepted | 2026-11-12, Shift 0 |
| B3 | Two time-sync programs fight over the clock; `CLOCK_MONOTONIC` runs up to 10% off | env | mitigated | 2026-11-12, Shift 1 |
| B4 | The first clock guard could pass by luck | ours | fixed | 2026-12-14, Shift 1 |
| B5 | Wrong diagnosis: blamed `systemd-timesyncd` for the 30 s clock steps | ours | fixed | 2026-12-14, Shift 1 |
| B6 | `pattern contend` can report blocked time slightly below zero | ours | accepted | 2026-12-14, Shift 1 |
| B7 | An edit put raw line breaks inside a C++ string literal | ours | fixed | 2026-11-12, Shift 1 |
| B8 | Other work on the machine distorts measurements | env | open | 2026-12-17, Shift 0 |
| B9 | Build broke after a `linux-tools` update, and the old program ran instead | ours | fixed | 2026-12-19, Shift 0 |
| B10 | `switchcount` blamed missing root when the verifier rejected it | ours | fixed | 2026-12-19, Shift 0 |
| B11 | `pattern solo` takes about 1.3% longer than the arithmetic says | env | accepted | 2026-12-19, Shift 1 |
| B12 | Thread ids in kernel events are not the ids seen inside WSL | env | fixed | 2026-12-19, Shift 1 |
| B13 | `perf sched latency` does not know the "preempted" state this kernel reports | tool | mitigated | 2026-12-19, Shift 1 |
| B14 | Events and schedstat split the CPU between two threads slightly differently | ours | open | 2026-12-19, Shift 1 |
| B15 | A wakeup from an interrupt looks as if a bystander thread did it | ours | mitigated | 2026-12-19, Shift 2 |
| B16 | The collector said "gave way" about threads that were pushed off the CPU | ours | fixed | 2026-12-19, Shift 2 |
| B17 | ThreadSanitizer refuses to start on this kernel | tool | fixed | 2026-12-19, Shift 3 |
| B18 | ThreadSanitizer hung instead of reporting a mistake it had found | tool | fixed | 2026-12-19, Shift 3 |
| B19 | After a wakeup, the kernel counts the wait for a CPU as CPU time | env | accepted | 2026-12-19, Shift 4 |
| B20 | Autopsy misses about 1 µs per turn | ours | open | 2026-12-19, Shift 4 |
| B21 | The first requests look up to 1.2 ms longer than they were | ours | accepted | 2026-12-19, Shift 7 |
| B22 | Windows pauses the virtual CPUs, and Linux cannot see it | env | open | 2026-12-19, Shift 7 |
| B23 | One run delivered events 60 ms out of order, more than the sorting window | env | mitigated | 2026-12-19, Shift 8 |
| B24 | The check against the kernel was too strict for threads that hardly waited | ours | fixed | 2026-12-19, Shift 8 |
| B25 | Autopsy can keep pushing the program it watches off the CPU | ours | fixed | 2026-12-19, Shift 8 |
| B26 | Blaming the thread that did the waking is wrong in a queue | ours | fixed | 2026-12-19, Shift 8 |
| B27 | The first version of the blame check asked the wrong question | ours | fixed | 2026-12-19, Shift 8 |
| B28 | Recording every stranger's turn flooded the collector during a quota pause | ours | fixed | 2026-12-19, Shift 9 |
| B29 | New bookkeeping ran before the probe read the clock (B20 again) | ours | fixed | 2026-12-19, Shift 9 |
| B30 | The server's own stopwatch can miss a pause at the edge of a request | ours | accepted | 2026-12-19, Shift 9 |
| B31 | A growing list froze the collector for up to 355 ms, and events were lost | ours | fixed | 2026-12-20, Shift 10 |
| B32 | Lock blame, counted per stretch, falls below 95% on a busy machine | ours | accepted | 2026-12-20, Shift 10 |
| B33 | The fsync fault's stopwatch left out a wait for the disk | ours | fixed | 2026-12-20, Shift 10 |
| B34 | Waits outside a system call are not always for the disk | ours | fixed | 2026-12-20, Shift 11 |
| B35 | The disk check had to guess how long a thread waited for a CPU | ours | fixed | 2026-12-20, Shift 11 |
| B36 | Waiting on many sockets at once is not recognised as network | ours | open | 2026-12-20, Shift 11 |
| B37 | The check against the kernel failed, but the kernel's clock was old | env | fixed | 2026-12-20, Shift 12 |
| B38 | The load generator gave up before the server was up | ours | fixed | 2026-12-20, Shift 11 |
| B39 | Other programs' resent packets were counted as ours | ours | fixed | 2026-12-20, Shift 11 |
| B40 | The server read its clocks one after another, and could lose the CPU in between | ours | fixed | 2026-12-20, Shift 11 |
| B41 | The server stopped counting resends before its connections were closed | ours | fixed | 2026-12-20, Shift 11 |
| B42 | The kernel's waiting time can be too short for a thread that is moved | env | open | 2026-12-20, Shift 12 |
| B43 | The slow test disk could not be removed | env | mitigated | 2026-12-20, Shift 12 |
| B44 | One stalled run stopped the whole accuracy test | ours | fixed | 2026-12-20, Shift 12 |
| B45 | Waits for the memory map hit requests without a page fault | ours | accepted | 2026-12-20, Shift 12 |
| B46 | The kernel refused to load the faster probes: one bit read directly | ours | fixed | 2026-12-21, Shift 13 |
| B47 | This table stopped at B33; the entries after it had no row | ours | fixed | 2026-12-21, Shift 13 |
| B48 | Above about 250,000 events a second the collector's analysis falls behind | ours | open | 2026-12-21, Shift 13 |
| B49 | The first trace checker could not see a wrong lock holder | ours | fixed | 2026-12-21, Shift 14 |
| B50 | DESIGN.md listed files that were never made | ours | fixed | 2026-12-21, Shift 14 |
| B51 | The race-detector pipeline test ran past its time limit on a busy machine | ours | fixed | 2026-12-21, Shift 14 |

---

## B1 — Ubuntu's `bpftool` and `perf` refuse to run on the WSL kernel

- **Symptom:** `bpftool version` prints `WARNING: bpftool not found for kernel 6.6.87.2-microsoft` and exits. Same for `perf`.
- **Cause:** `/usr/sbin/bpftool` and `/usr/bin/perf` are Ubuntu wrapper scripts that look for a binary matching the running kernel's version. WSL's kernel is Microsoft's, so no Ubuntu package matches.
- **Fix:** the real binaries work. They live in `/usr/lib/linux-tools-<version>/` (here `6.8.0-149`). `CMakeLists.txt` searches there before `PATH`.
- **Follow-up:** the fix was incomplete. It broke at the next `linux-tools` update; see B9.

## B2 — `sudo` cannot ask for a password without a terminal

- **Symptom:** `sudo apt install ...` started by another program fails with `sudo: a terminal is required to read the password`.
- **Cause:** such commands have no terminal attached, so sudo has nowhere to ask.
- **Workaround:** every root command is run by you in a separate WSL terminal.

## B3 — Two time-sync programs fight over the clock

- **Symptom:** in `pattern contend`, two threads sharing one core each "used" 2000 ms of CPU in 3600 ms of wall time, which is impossible. `clockcheck` later showed `CLOCK_MONOTONIC` running between −10% and +4% against `CLOCK_MONOTONIC_RAW`.
- **Why it matters:** every Autopsy timestamp (`bpf_ktime_get_ns`) comes from the adjusted clock, while schedstat, thread CPU time and `cpu.stat` come from the raw clock. Comparing the two would have put an error of up to 10% into every accuracy number, with no bug in the code to find.
- **Cause (best reading, not proven):** one program stepped the clock forward every ~30 s, and another rewrote the kernel's tick and frequency every 4–8 s to pull it back. Windows time was 0.5–3.5 s off internet time, so neither ever won. All WSL distros share one kernel, so neither program was visible from Ubuntu.
- **What was tried:**
  1. Disabled `systemd-timesyncd` (2026-12-14 06:55). The fight carried on and came and went: quiet spells of 40–150 s, then flare-ups to +7700 ppm.
  2. Tried to test Docker Desktop. "Quit" from the tray left all its processes and its `docker-desktop` distro running, so the test never happened.
  3. WSL restarted (after 2026-12-14 07:00; the exact time is unknown, because `uptime -s` drifts when Windows sleeps) with `systemd-timesyncd` still disabled. On 2026-12-16 a 60 s and then a 300 s check passed (worst +1415 ppm, tick 9998–10014, steps under 20 ms) **with Docker running**. So Docker alone does not cause it.
- **Mitigation, in place:**
  - `systemd-timesyncd` stays disabled. Undo with `sudo systemctl enable --now systemd-timesyncd`.
  - Every measurement checks skew over its own span and rejects itself if the skew is over 2000 ppm (`common/clock_skew.hpp`).
  - `build/clockcheck 300` is the preflight before any long benchmark.
- **Reopen if:** `clockcheck` fails again, or any run prints `INVALID` or `refusing to run`.
- **Full evidence:** `docs/DESIGN.md` §2.1.

## B4 — The first clock guard could pass by luck

- **Symptom:** none observed. Found by reading the `adjtimex` log: the tick flipped between ~10003 and ~9500 every ~4 s.
- **Cause:** the guard measured skew for 200 ms, or 1 s in `clockcheck`, before the measurement started. If that window landed in a quiet moment it passed, and a measurement taken during the bad phase that followed was trusted.
- **Fix:** `pattern` reads a `ClockPair` when the run starts and another when it ends, and marks the run `INVALID` (exit 3) if the skew between them is over the limit. `clockcheck` now checks every one-second window for 40 s by default, which covers both the 4 s and the 30 s cycles.
- **Not yet exercised:** the `INVALID` exit path itself. The quick check before a run has always caught the skew first.
- **Lesson:** a check before a measurement says nothing about the measurement. Check across the measurement itself.

## B5 — Wrong diagnosis: blamed `systemd-timesyncd` for the clock steps

- **What happened:** `docs/DESIGN.md` said "Confirmed" that `systemd-timesyncd` caused the ~30 s steps, because its 32 s poll matched the cadence. After it was disabled, the steps carried on at the same cadence.
- **Fix:** `docs/DESIGN.md` §2.1 now marks the claim as disproved.
- **Lesson:** a matching rhythm is a correlation. "Confirmed" needs the test that removes the suspect and watches the symptom.

## B6 — `pattern contend` can report blocked time slightly below zero

- **Symptom:** one thread shows `blocked_ms` around −0.2 to −2.7 ms, with a clean clock.
- **Cause:** a flaw in how `pattern` measures. A thread stamps its end time, then still has to run a few instructions to go to sleep. In contend mode it can be preempted in between and wait up to one timeslice on the run queue. Schedstat counts that wait as runnable, but it falls outside the wall-time window, so the leftover "blocked" comes out negative.
- **Size:** under 0.1% of a 4000 ms run, well inside the 1% target.
- **Decision:** accepted, with a comment at the calculation in `testbed/targets/pattern.cpp`. Worth remembering for Shift 4: Autopsy measures the same intervals from events and should not show this error.

## B7 — An edit put raw line breaks inside a C++ string literal

- **Symptom:** build error `missing terminating " character` in `pattern.cpp`.
- **Cause:** a scripted edit wrote `\n` as real line breaks inside a string.
- **Fix:** replaced them with `\n` escapes. The compiler caught it before anything ran.
- **Lesson:** rebuild after every edit, and read the warnings.

## B8 — Other work on the machine distorts measurements

- **Symptom:** while checking Shift 0's results, CPU 2 was 100% busy and CPUs 1 and 7 were partly busy, with no Autopsy code running. The cause was other projects: a `winnow_edge` video replay using about two cores, and a Java process running on CPU 2.
- **Why it matters:** `pattern` pins its threads to CPU 2 by default. Another process sharing that core adds runnable time that the predictions do not include, and from the outside it looks like a measuring error. Later, the overhead benchmarks (Shift 13) would be skewed the same way.
- **Rule:** before measuring, check that the machine is quiet: `ps -eo pid,psr,pcpu,comm --sort=-pcpu | head`. Run measurements when other heavy work is finished, or give `pattern` a core that is idle (`./build/pattern solo 5`).
- **Status:** open. To be built in properly once the testbed exists: record per-CPU load before and after each benchmark, and reject runs where the target's cores were busy with anything else.

## B9 — Build broke after a `linux-tools` update, and the old program ran instead

- **Symptom:** `cmake --build build` failed with `/usr/lib/linux-tools-6.8.0-149/bpftool: not found`. The next command then ran `switchcount` normally, although its source had just been broken on purpose.
- **Cause, two parts:**
  1. Ubuntu updated `linux-tools` (now `6.8.0-155`) and removed the old directory. CMake's `find_program` had cached the old full path and never looked again. B1 claimed a fresh configure would pick up the new one; that was wrong, because the cache survives a reconfigure.
  2. The instructions listed build and run as separate lines, so the run went ahead after the build failed and used the old binary.
- **Fix:** `CMakeLists.txt` no longer caches the path. Every build re-checks which `linux-tools` directories exist and reconfigures if they changed. Tested in a scratch copy by renaming the tools directory between two builds.
- **Lesson:** join build and run with `&&`. A stale binary gives believable output for code that was never run.

## B10 — `switchcount` blamed missing root when the verifier rejected it

- **Symptom:** run with sudo, a program the verifier refused ended with `open/load failed: Permission denied (are you root?)`.
- **Cause:** the "are you root?" hint was printed for every load error. The kernel reports missing privileges as `EPERM` and a verifier rejection as `EACCES`, and both read like a permissions problem.
- **Fix:** `warmup/switchcount.cpp` now gives a different hint for each. The non-root case is tested; the verifier case has not been re-run.

## B11 — `pattern solo` takes about 1.3% longer than the arithmetic says

- **Symptom:** 100 × (10 ms CPU + 20 ms sleep) should be 3000 ms. Four runs gave 3034–3040 ms: on CPU about 1007 ms, blocked 2023–2032 ms. Blocked is up to 1.6% over, outside Shift 1's 1% target.
- **Cause (measured by timing each burn and sleep separately, three runs):**
  - `nanosleep` promises *at least* the time asked for. Each 20 ms sleep ran long, typically by 0.2 ms, adding 29–59 ms over 100 sleeps.
  - Entering and leaving each sleep costs CPU time, about 5.5 ms over the run. Burns overshot by another 2–10 ms.
- **Decision:** accepted. The simple arithmetic was too simple; the kernel's numbers are explained. Shift 4 compares Autopsy with schedstat on the same run, so this does not affect that check.
- **Watch for:** Shift 6 injects delays with sleeps. Ground truth must be the delay the server *measured*, never the delay it asked for.

## B12 — Thread ids in kernel events are not the ids seen inside WSL

- **Symptom:** the first root run of `tools/perf_check.sh contend` recorded 1.6 million events, then printed perf's table header and no rows for `pattern`.
- **Cause:** WSL runs Ubuntu in its own PID namespace (`readlink /proc/self/ns/pid` gives `4026532219`; the kernel's first one is `4026531836`). The same thread has one id inside Ubuntu and another, global id in the kernel. Scheduler events carry the global id, while perf's name records carry the inside id, so perf cannot put a name to the rows. My script kept only rows named `pattern:`, so it dropped them. The namespace is confirmed; the row names are inferred, because the recording had been deleted.
- **Fix in the script:** `tools/sched_summary.py` picks threads by the command name stored inside each event, never by id.
- **Fix in Autopsy (Shift 2):** its own filter would have hit the same trap, matching nothing or the wrong process. The probe now translates the id once, when the target starts (DESIGN.md section 4.2). Confirmed on a real run: the events showed the same ids as `pattern` (52722 and 52723), and none were about other programs.
- **Lesson:** a filter that hides everything it does not recognise should say that it did. The new script fails loudly if it finds no matching events.

## B13 — `perf sched latency` does not know the "preempted" state this kernel reports

- **Symptom:** none seen yet; found while reading into B12.
- **Cause:** kernel 6.6 marks a thread interrupted *while running kernel code* with state value 256. This perf (6.8.12) looks states up in the fixed table `RSDTtZXxKWP`, which has no such entry, so it should fail to count that thread as waiting.
- **Correction (Shift 2):** this entry first said nearly all the waiting in `contend` is of this kind. Wrong: every turn that ended in the events we printed had the ordinary "running" state, which perf does know. The gap is real but rarer than claimed, and its effect on `contend` was never measured.
- **Fix:** perf is now only a recorder. `tools/sched_summary.py` does the adding up and ignores the state value: no wakeup while off the CPU means the thread never slept, so it was runnable. Tested on hand-made events.
- **Lesson:** a second witness can be wrong too. Know how it gets its number before trusting it.

## B14 — Events and schedstat split the CPU between two threads slightly differently

- **Symptom:** in `perf_check.sh contend`, the events give one thread 2.9 ms more CPU than schedstat does, and the other 2.4 ms less. Runnable time moves the opposite way by about as much. Added over both threads, CPU time agrees within 0.5 ms (4000.59 against 4000.08).
- **Size:** at most 0.15%, inside the 1% target.
- **Cause:** not known. One run only, so it is not known whether it repeats.
- **Why it is kept:** Autopsy will also time threads from events, so Shift 4 may see the same gap. If it grows with the number of switches, it will matter for targets that switch often.
- **Shift 4:** not seen. In three `contend` runs Autopsy and the kernel's whole-life totals differed by at most 0.8 ms per thread. The cause of the original gap is still unknown.

The same run printed seven `'trace' not valid for ... events. Ignoring.` lines. They are harmless: perf is saying that one output column exists only for tracepoints, which are the only events recorded.

## B15 — A wakeup from an interrupt looks as if a bystander thread did it

- **Symptom:** none seen yet; found while writing the Shift 2 probes.
- **Cause:** when a sleep ends, a timer interrupt wakes the thread. To the kernel the "current thread" is then whoever was interrupted, who had nothing to do with it. Calling that thread the waker would be false blame.
- **Why it is not simply fixed:** the probe would have to ask "am I inside an interrupt?". That answer is in a per-CPU kernel variable (`pcpu_hot.preempt_count`), and this kernel's type information lists no per-CPU variables, so BPF cannot read it the normal way.
- **For now:** the collector prints "woken while X was running", not "woken by X". If the CPU was idle it says "interrupt".
- **Settled in Shift 8, by other evidence:** each wakeup now also carries the system call the "waker" was in. A thread is named only if it was inside a `futex` wake call for the very address the sleeper waited on. In three runs with 34 timeouts each, none of the 102 named anybody; in four runs with 34 real signals each, all 136 named the right thread.
- **What is left:** the raw event list still shows the bystander, worded "woken while X was running". A thread interrupted in the middle of waking the same address could still be named wrongly; not seen.

## B16 — The collector said "gave way" about threads that were pushed off the CPU

- **Symptom:** in `contend`, both threads only burn CPU and never offer it up, yet every turn ended with "gave way, still wants to run".
- **Cause:** the printer took the tracepoint's `preempt` flag to mean "forced off". It only means "interrupted while running kernel code". When a turn ends while a thread runs its own code, the kernel switches on the way back to the program and the flag is 0.
- **Effect:** wording only. "Still wants to run" comes from the run queue (`on_rq`) and was right.
- **Fix:** one message for both cases, "loses the CPU but still wants to run". The comment in `bpf/events.h` is corrected. The printer test passed before this fix because it was built on the same wrong belief.
- **Lesson:** a test written from the same misunderstanding as the code cannot catch it. Real output, read against what the program is known to do, did.

## B17 — ThreadSanitizer refuses to start on this kernel

- **Symptom:** `FATAL: ThreadSanitizer: unexpected memory mapping`, exit 66, before the test ran.
- **Cause:** the kernel places a program at random addresses, and GCC 13's ThreadSanitizer expects them in a narrower range.
- **Fix:** run it as `setarch -R <program>`, which turns the randomisation off for that one process. No system setting is changed. `ctest` does this.

## B18 — ThreadSanitizer hung instead of reporting a mistake it had found

- **Symptom:** the queue was broken on purpose in five ways. With one of them (the producer reads `popped_` without `acquire`) the test ran out of time and printed nothing, as if the mistake had not been noticed.
- **Cause:** it had been noticed. A profile showed the time going into `ReportRace`, which replays the thread's history to build its report, and that history was very long.
- **Fix:** the stress test runs the 2-slot queue first, so a mistake shows up early. ThreadSanitizer stops at its first report (`halt_on_error=1`), and `ctest` counts a hang as a failure. All five broken versions are now reported in under a second.
- **Lesson:** "no error reported" and "no error" are different. Also: at full speed, without ThreadSanitizer, four of the five broken versions passed. This processor hides most ordering mistakes, so a stress test alone proves little.

## B19 — After a wakeup, the kernel counts the wait for a CPU as CPU time

- **Symptom:** in `solo`, Autopsy said 5.0 ms runnable and the kernel 0.3 ms. CPU time differed by the same amount the other way, so the two together agreed within 0.01 ms.
- **Cause:** after a wakeup the kernel starts a thread's CPU time from the moment of the wakeup, not from the moment it gets the CPU. Most likely because it skips a clock update there to save work (`rq_clock_skip_update`); the effect is measured, the reason is from knowledge of the source.
- **How it was shown:** a throwaway probe recorded the kernel's own `exec_start` at each switch. Over 104 wakeups it was 2 µs away from the wakeup, while the switch itself came about 40 µs later. In `contend`, with no wakeups, the gap was 0.1 µs.
- **Decision:** Autopsy's number is the right one, so it stays. This changed Shift 4's check: a difference is accepted only if it has this direction and is no larger than the thread's total wait after wakeups. CPU plus runnable time, which this effect cannot change, must still agree within 1%, and the number of turns must be equal.
- **Lesson:** ground truth has its own errors. `schedstat` understates waiting for threads that sleep often.

## B20 — Autopsy misses about 1 µs per turn

- **Symptom:** a program with 60 threads, each doing about 11 ms of work in 53 to 129 turns, had 11 threads more than 1% off in CPU plus runnable time (worst 1.75%). Autopsy then printed DISAGREES, as it should.
- **Size:** a median of 1.02 µs per turn, always about the same, so it matters only when threads run very briefly. On `solo` and `contend` the total is off by at most 0.04%.
- **Shift 5, under heavy load:** `storm 4 2000` (8 threads, about 15,000 turns each in 2 s) lost no events and every turn count was equal, but CPU plus runnable time was 0.4 to 0.8 µs per turn short. That put 7 of 8 threads over the limit, the worst at 1.28%.
- **Likely cause, not proven:** the probe runs slightly after the kernel has taken its own timestamp for the same wakeup.
- **Improved in Shift 7:** the probes read the clock only after reserving buffer space, which takes time when several CPUs do it at once. They now read it first. In three alternating pairs of runs on the testbed server the median error fell from 1.4–2.3 to 0.8–1.4 µs per turn, and under `storm` the worst thread went from 1.04% to 0.35%.
- **What is left:** 1 to 2.5 µs per turn, depending on how fast the machine happens to run. A server thread runs only about 0.3 ms per turn, so it can still land near 1% on a noisy machine.
- **To do:** revisit in Shift 13, with the overhead work.
- **Shift 13:** the probes got faster (direct reads, notes kept with each thread), and the gap shrank with them. The helper thread of the `signal` test was 0.16 to 0.40 ms short in Shift 12, and is now 0.07 to 0.12 ms short. That is still a little over 1% of its 5 ms, so it still disagrees. The cause is still not proven.

## B21 — The first requests look up to 1.2 ms longer than they were

- **Symptom:** over 5,000 requests Autopsy's totals were a median of 5 µs longer than the server's. Request 0 was 1.24 ms longer and request 1 was 0.64 ms longer; 14 others were 0.1 to 0.35 ms longer.
- **Where it sits:** for the first two, nearly all of it lies between Autopsy's start event and the server starting its own stopwatch, so inside the probe call itself.
- **Likely cause, not proven:** the kernel sets up memory for a uprobe the first time a process hits it, and the code after it runs for the first time too. The smaller ones look like ordinary interruptions landing in that gap.
- **Decision:** accepted. It is time the thread really spent, but Autopsy caused part of it. Requests of 10 ms or more stayed within 0.2%. Benchmarks should ignore the first second (Shift 12).

## B22 — Windows pauses the virtual CPUs, and Linux cannot see it

- **Symptom:** with the testbed server, some runs ended with DISAGREES. In the worst, 13 of 32 threads differed from the kernel by more than 1%, some by 30 ms. In that run threads waited up to 99 ms for a CPU on a nearly idle machine, mostly within about 2 seconds, and events were up to 4 ms out of place.
- **Cause:** WSL2 is a virtual machine. When Windows wants a processor it stops one of ours. `build/pausecheck`, which only reads the clock, saw jumps of up to 12 ms that Linux had no part in: 12 to 14% of all CPU time while it kept every CPU busy, 2 to 11% at a quieter time, and 29% just after the computer woke from sleep. (It keeps every CPU busy itself, so a lighter program should lose less; not measured.)
- **Why the kernel and Autopsy then differ:** they read the clock a moment apart. If the pause falls in between, one counts it as running and the other as waiting.
- **What Autopsy does:** it compares with the kernel on every run and says DISAGREES. The requests themselves still matched the server's truth file in every run where both were recorded.
- **To do:** Shifts 12 and 13 must run `pausecheck` first, close other Windows programs, repeat runs and use medians. The machine should be plugged in.
- **Lesson:** the check against the kernel found this. The request numbers alone looked fine.

## B23 — One run delivered events 60 ms out of order

- **Symptom:** in one run of the `signal` fault, 121 events arrived out of order, up to 59.7 ms apart. The sorting window was 50 ms. The same run had 84 extra slow requests and threads that waited over 100 ms for a CPU.
- **Cause, likely but not proven:** pauses of the virtual CPUs (B22). `pausecheck`, run shortly afterwards, saw pauses up to 12.9 ms and 12% of CPU time taken. The recording was overwritten by the next run, so it can no longer be examined.
- **Change:** the window is now 250 ms. It only delays the analysis, not the watched program. Events that come later than that are still counted and make the run INCOMPLETE.
- **Also seen in that run:** some connections' first two requests spent up to 46 ms blocked outside any system call, after the server had finished but before the end marker. That looks like B21, only much larger; not explained.
- **Lesson:** keep the recording of a strange run under its own name before repeating it.

## B24 — The check against the kernel was too strict for threads that hardly waited

- **Symptom:** DISAGREES for threads whose CPU plus runnable time matched the kernel within 0.5%.
- **Cause:** a CPU/runnable split that differs by the kernel's habit (B19) is accepted, plus 1% slack. The slack was 1% of the line being compared. When the kernel says a thread waited 0.015 ms, that is next to nothing, and 2.6 µs too much failed.
- **Evidence:** of 9 disagreeing threads, 3 failed only for this reason, by 2.6 to 69 µs. The other 6 differ in total by 1.1 to 2.8% (B20, B22) and still fail, as they should.
- **Fix:** the slack is 1% of the thread's CPU and runnable time together. A test checks that differences of 2%, unexplained or in the wrong direction, are still refused.

## B25 — Autopsy can keep pushing the program it watches off the CPU

- **Symptom:** a request's thread changed places with Autopsy about 18 times within 0.4 ms.
- **Cause:** every event wakes Autopsy. If it wakes on the CPU of the watched thread, it pushes that thread off; that is a new event, which wakes Autopsy again, and so on.
- **Size:** in 7 of 12 server runs it never happened; in the other five, 5 to 305 times. A `pattern contend` run with 17,075 events instead of about 1,370 was probably this too, but it was not recorded.
- **Effect:** the reported waiting is real, but Autopsy caused it.
- **It got worse:** in a Shift 10 run it happened 32,000 times in one second. That made so many events that 74,367 were lost and the run was INCOMPLETE.
- **Fixed in Shift 10:** the probes no longer wake Autopsy. It looks by itself every 20 ms and takes everything at once; only when the buffer is a quarter full is it called. In alternating runs on the server it pushed our threads off 1,016, 146 and 0 times before, and 2, 0 and 0 times after.

## B26 — Blaming the thread that did the waking is wrong in a queue

- **Symptom:** the plan said "waker = holder". Checked against the server's log, that is right for only 7 to 8% of the waiting time.
- **Cause:** when many threads queue for a lock, each is woken by the one just ahead of it. That one held the lock for an instant. The thread that held it for 50 ms is further up the queue.
- **Fix:** Autopsy follows all the wakeups of a lock's waiters, not just the thread's own. Each one marks a change of hands, so a wait is cut into stretches, each with its own holder. That is right for 99.9% of the time during which somebody held the lock.
- **What is left:** a thread that takes and frees the lock before the woken one gets there leaves no trace (about 0.1% of the time).

## B27 — The first version of the blame check asked the wrong question

- **Symptom:** the check said only 42% of the stretches named the right holder, while 95% of the blamed time was right.
- **Cause:** it asked who held the lock in the exact middle of a stretch. Most stretches are short: about 50 µs of holding and 100 µs of handing over while the next thread wakes up. In the middle the lock was usually free, so there was no right answer.
- **Fix:** the logged holder of a stretch is now the thread that held the lock longest during it. The check also prints how much of the blamed time the lock was free (2 to 5%).
- **Note:** this changed a check after it had failed. The evidence for it: of the 5,681 rejected stretches, 4,728 had exactly one holder in the log, the blamed one, and only 84 plus 60 had other holders only.

## B28 — Recording every stranger's turn flooded the collector during a quota pause

- **Symptom:** the first real quota run produced 480,100 events, and 45,192 of them were lost because the collector's queue was full. The run was marked INCOMPLETE, as it should be.
- **Cause:** while one of our threads waits for a CPU, Autopsy records every switch on that CPU, to see who is in the way. With a quota our threads wait most of the time, and 462,936 of the events were strangers taking turns meanwhile.
- **Fix:** during a pause the quota is to blame, whoever runs. The probe now stays silent then, and the event that ends the pause says who has the CPU. Comparable runs have 10,000 to 22,000 events and lose none.
- **What is left:** waiting for a very busy CPU without a quota still records every turn. Shift 13 should measure the highest rate without loss.

## B29 — New bookkeeping ran before the probe read the clock (B20 again)

- **Symptom:** after Shift 9's probes were added, only 2 of 8 `storm` threads agreed with the kernel within 1%. Before, all 8 did. Every new test passed; only the old workload showed it.
- **Cause:** the probes first noted who waits for which CPU, and read the clock after that. That took about 0.4 µs per turn, charged to the wrong state. It is the mistake of B20, made again in a new place.
- **Fix:** every probe reads the clock first and passes the time on, so there is no longer a place to get it wrong.
- **How it was shown:** three versions in alternating runs. Median error per turn under `storm`: Shift 8 -0.02 to +0.03 µs, with the mistake -0.37 to -0.68 µs, fixed -0.07 to +0.03 µs.
- **Lesson:** after changing the probes, always rerun the old workloads too.

## B30 — The server's own stopwatch can miss a pause at the edge of a request

- **Symptom:** one request waited 300 ms according to Autopsy and 200 ms according to the server.
- **Cause:** the quota ran out 24 µs after the request began, before the server had read its own clock. Its stopwatch missed the whole first pause of 100 ms.
- **Decision:** Autopsy is right here, and the server cannot do better without changing what it measures. Two requests of about 2,400 in the four quota runs checked for this were affected; with the gap allowed for, none is more than 10% off.

## B31 — A growing list froze the collector for up to 355 ms, and events were lost

- **Symptom:** while saving a recording under `storm`, 1 of 3 runs and later 1 of 6 lost events in the collector's own queue, up to 53,749.
- **Cause:** the recording was kept in a `std::vector`. When it outgrows its space it copies itself to a bigger one, here up to 64 MB, and nothing else happens meanwhile. Measured alone: 40 to 355 ms for a single event. The queue in front of it held about 270 ms of events at that rate.
- **Fix:** the recording is a `std::deque`, which never copies (longest pause 1.5 ms), and the queue is four times as long (32 MB). After that, 10 of 10 runs under `storm` lost nothing, with up to 606,000 events in 2 seconds.

## B32 — Lock blame, counted per stretch, falls below 95% on a busy machine

- **Symptom:** one run named the logged holder in only 93.4% of the stretches; the goal is 95%.
- **Is it new?** No. In alternating runs the version before this shift's changes scored 92.7 to 98.4%, the one after them 95.0 to 98.2%. Shift 8's "at least 95% in every run" was partly luck.
- **Cause:** the wrong ones are short stretches, typically 3 to 230 µs, in which the lock changed hands faster than the wakeups show (see B26). A busy machine delays wakeups, which leaves more room for that.
- **Why it is accepted:** weighted by time, the blame was right for 99.87 to 99.93% in all of these runs, and time is what the ledger reports.
- **To do:** Shift 12 should judge blame by time, and say so.

## B33 — The fsync fault's stopwatch left out a wait for the disk

- **Symptom:** Autopsy reported 118 ms of disk time for a request, the server 90 ms.
- **Cause:** the server started its stopwatch after the small write that comes before `fsync`, on the assumption that a write only goes to memory. Sometimes the write has to wait for the disk too.
- **Fix:** the stopwatch covers both. Autopsy had been right.

## B34 — Waits outside a system call are not always for the disk

- **Symptom:** in one run with page faults, Autopsy reported 941 ms of waiting for pages; the server's stopwatch, allowing for CPU time only, said 1,716 ms.
- **First guess, wrong:** that the server timed its own preparation (throwing the pages out of memory) as well. It did, and that is fixed, but four new runs still failed.
- **Cause:** a thread that touches memory can also have to wait for its turn to use the program's memory map, which all threads share. Call stacks recorded from the kernel show both: 1,010 sleeps for a page from the disk, 7 for the memory map.
- **Fix:** the two are separate lines in the ledger. The second says "usually", because Autopsy knows only that the thread slept outside a system call without the disk flag, not which lock it wanted.

## B35 — The disk check had to guess how long a thread waited for a CPU

- **Symptom:** on a busy machine the check failed although Autopsy was right, or passed only after "allowing for" a wait that Autopsy itself had reported. That is no independent check.
- **Fix:** the server now reads the kernel's own count of that wait (`/proc/thread-self/schedstat`) before and after the fault. The true time is stopwatch minus CPU time minus that. Eight runs (page faults, calls, fsync, reads): median error at most 0.35%, 3 of 1,491 requests more than 10% off.

## B36 — Waiting on many sockets at once is not recognised as network (open)

- **What happens:** `poll`, `select` and `epoll_wait` watch a list of connections. Autopsy follows only calls on one socket, so these show as "in epoll_wait", without the other end or the packets sent again.
- **Effect:** correct but less helpful for servers built around an event loop. The testbed uses one thread per connection and is not affected.

## B37 — The check against the kernel failed, but the kernel's clock was old (fixed)

- **Symptom:** in testbed runs some of the 32 threads missed the 1% limit against the kernel's totals, so most runs ended with DISAGREES. The number of turns was right every time; only the times differed, typically by 1 to 4 ms per thread, once by 16 ms. Shift 10's version did it too.
- **First guess, wrong:** that the kernel subtracts CPU time taken by Windows. This kernel is built without that.
- **How it was found:** the error came in rare jumps. A separate copy of Autopsy noted the kernel's own clock at every switch. Each jump was the age of that clock: up to 2.6 ms old.
- **Cause:** when a woken thread is to take over, the kernel reads its clock at the wakeup and reuses that reading at the switch. If the old thread goes on inside the kernel for a while, the rest of its turn is credited to the next thread. It is B19 at the other end of a turn. In five runs, 66 of 84 switches that were late by 100 us or more carried the time of the last wakeup on that CPU (by chance: 1). The other 18 have no proven cause.
- **Fix:** Autopsy's times were right and stay. The probes now report how old the kernel's clock is, and the check allows for exactly that instead of B19's rough allowance. After a wakeup any amount counts, up to the whole wait; elsewhere only 5 us or more.
- **Does the check still find mistakes?** A version that notes the end of each turn 1 us late fails it under `storm`, and so does one that adds 2.5% to CPU time. A version that notes the *start* 1 us late passes: after a wakeup the kernel does not record that moment, so there is nothing to compare with. The old check was blind to that too.

## B38 — The load generator gave up before the server was up (fixed)

- **Symptom:** one run never ended. The server waited for clients, and the load generator was gone.
- **Cause:** most likely it gave up. It tried to connect for about 2 seconds; on that run Autopsy needed about 4 to start the server. Its error message was not kept, so this rests on the times.
- **Fix:** it now tries for 10 seconds.

## B39 — Other programs' resent packets were counted as ours (fixed)

- **Symptom:** in the first run with packet loss every request had the right number of resends, but the total for the program was 167 and the kernel's was 119.
- **Cause:** when one thread leaves the CPU and another gets it, the probe looked up the connection of the one leaving, even if only the other one was ours. So the load generator's and the backend's connections were followed too: 40 of 156 resend events.
- **Fix:** only our own threads' connections are noted. A connection is also forgotten when the kernel removes it, because its address can be used again for a stranger's. Resends from before a thread first waits, for example while connecting, are now counted too.

## B40 — The server read its clocks one after another, and could lose the CPU in between (fixed)

- **Symptom:** one network wait was 4.66 ms according to Autopsy and 1.76 ms according to the server.
- **Cause:** the server read how long it had queued for a CPU, then lost the CPU for 2.9 ms, and only then started its stopwatch. Those 2.9 ms were subtracted from a time that never contained them. The recorded events show it.
- **Fix:** it reads the queue counter before and after the clocks and starts again if it changed.
- **What is left:** about 1 request in 1,000 is still off for another reason: the kernel says it queued 5.7 ms, the events say 0.55 ms. That looks like B37.

## B41 — The server stopped counting resends before its connections were closed (fixed)

- **Symptom:** after B39 the totals were still 5 or 6 too high in three runs.
- **Cause:** closing a connection takes packets too, and they can get lost. These resends came 0.2 seconds or more after the thread had ended, when the server had already read the counter. Without them the totals were equal: 99, 102 and 99.
- **Fix:** the server ends its connections, waits until the other side has confirmed, and then reads the counter. Since then the totals are equal in 10 of 10 runs, 1,037 resends together.

## B42 — The kernel's waiting time can be too short for a thread that is moved (open)

- **Symptom:** with the fix for B37, 1 of 257 testbed threads still disagreed: the kernel's waiting time was 3 ms lower than Autopsy's.
- **What is known:** this thread was moved to another CPU three times while it waited. The kernel then stops counting on one CPU and starts again on the other, each with its own clock, so a gap is possible. Not proven.
- **Effect:** such a run still says DISAGREES for one thread.

## B43 — The slow test disk could not be removed (mitigated)

- **Symptom:** at the end of the full accuracy test the slow disk was unmounted but its device stayed: "Device or resource busy".
- **Cause:** `wsl-pro-service`, a service of Ubuntu on WSL, started while the disk was mounted and got its own copy of the list of mounted disks. `/proc/<pid>/mountinfo` shows it was the only one. The kernel keeps the device as long as that copy exists.
- **Fix:** `slow_disk.sh down` waits up to 3 minutes for such a service to end, and the accuracy test reports a failed cleanup instead of hiding it behind a good result.
- **Shift 13:** `slow_disk.sh down` then removed the leftover disk at once, with nothing left behind. The service had probably let go of it by itself in the meantime, so the waiting is still not proven to help.

## B44 — One stalled run stopped the whole accuracy test (fixed)

- **Symptom:** the first full test ended in its 48th run of 50, without a table.
- **Cause:** the machine was overloaded (load 22 on 12 CPUs), and the kernel reported an internal step that had been stuck for 10 seconds. Autopsy started the server so late that the load generator had given up; the server then waited for clients until the time limit.
- **Fix:** such a run is ended at once and repeated, and the table says how many there were.

## B45 — Waits for the memory map hit requests without a page fault (accepted)

- **Symptom:** the page-fault test has the lowest accuracy, 98.5% in its worst run. Of 160 ms of differences in all five runs, 146 ms are in six requests that had no fault injected.
- **Cause:** these waited outside a system call without the disk flag: B34, the memory map that all threads share. The requests with the fault throw pages out of memory, which changes that map, so it is most likely a side effect of the fault on its neighbours. It was not checked for these six.
- **Decision:** it stays counted as an error. The waiting is real, but the server has no stopwatch for it.

## B46 — The kernel refused to load the faster probes: one bit read directly (fixed)

- **Symptom:** after the probes were changed to read kernel data directly (Shift 13), loading failed: "struct task_struct doesn't have field at offset 2348". Autopsy stopped with "load failed: Invalid argument"; nothing was recorded.
- **Cause:** the flag "waits for the disk" (`in_iowait`) is a single bit, packed with others into one word. Reading it directly made the compiler read the whole word at an address that is not the start of any field, and the kernel's checker allows only reads of whole fields.
- **Fix:** that one read uses `BPF_CORE_READ_BITFIELD` again, which reads the word properly and cuts out the bit. Every other direct read was accepted.
- **Lesson:** a probe change is not finished until the kernel has loaded it; compiling proves nothing about that. The smoke runs (`pattern solo` and `contend`) now come first, before any measuring.

## B47 — This table stopped at B33; the entries after it had no row (fixed)

- **Symptom:** B34 to B45 were written up below, but the table at the top ended at B33, so anyone reading only the table missed twelve issues, three of them still open.
- **Fix:** the rows were added. Each shift's check now includes comparing the table with the entries.

## B48 — Above about 250,000 events a second the collector's analysis falls behind (open)

- **Symptom:** `storm 4 2000` usually gives about 460,000 events and loses none. Once, the storm program ran three times faster, and 1,105,558 events were lost. With 8 pairs of storm threads (600,000 to 900,000 events a second) every run loses some.
- **Where:** always in the collector's queue, between the thread that empties the kernel's buffer and the thread that analyses. The kernel's buffer lost 3,825 once, otherwise nothing. So the analysis is the slowest step, not the probes or the buffer. That is also why one buffer per CPU did not help (Shift 13).
- **Effect:** the run is marked INCOMPLETE, as it should be. The watched program is not slowed: Autopsy runs on its own CPUs.
- **Next step, not done:** find out with a profiler where the analysis spends its time. The sorting step keeps every event of the last 250 ms, 136 bytes each, in a heap; that is the first suspect.

## B49 — The first trace checker could not see a wrong lock holder (fixed)

- **Symptom:** a trace changed on purpose, with one lock holder in one request renamed, passed `tools/check_trace.py` once the summary was grouped by kind of cause.
- **Cause:** the text report names holders only for the slowest request and, in the summary, the biggest one of each kind. A wrong name anywhere else touched no line the checker compared. Before the grouping it happened to be caught, through the per-holder summary lines.
- **Fix:** the checker also compares every slice with the blame table (`-l`), which lists every holder, signaller and wait of every slow request, with exact start and end. Four deliberate breakages (a slice 1 ns longer, a wrong holder, a missing state, a wrong kind) are now all caught.
- **Lesson:** a check that passes on the first try has to be shown failing, once for each thing it claims to check.

## B50 — DESIGN.md listed files that were never made (fixed)

- **Symptom:** its repository layout named `reader.cpp`, `aggregator.cpp`, `ledger.cpp`, `perfetto.cpp` and a `bench/` folder. None exist; the plan changed while building and the layout was never updated.
- **Fix:** the section was rewritten from the files that are really there.

## B51 — The race-detector pipeline test ran past its time limit on a busy machine (fixed)

- **Symptom:** in the last test run of Shift 14, `pipeline_tsan` was stopped after 121.6 s, with no output. The other 7 tests passed, and the plain `pipeline` test took 25 s instead of 9 s.
- **Cause:** not the code. The test uses none of the files changed in that shift, and run alone it passed, with no race reported, in 3 minutes. Other programs kept the machine at a load of about 10 on 12 CPUs, and under the race detector this test is slow. Earlier the same day it took 45 s.
- **Fix:** its limit is now 600 s. The limit exists to stop a test that hangs, not to measure speed.

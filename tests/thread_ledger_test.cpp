// Feeds hand-made events to the state machine and checks every number.
// Also saves and reloads a recording. No root needed.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "recording.hpp"
#include "thread_ledger.hpp"

namespace {

using autopsy::ThreadLedger;
using autopsy::ThreadLedgers;

constexpr __u32 kProcess = 900;
int failures = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            std::printf("FAILED line %d: %s\n", __LINE__, #condition);    \
            failures++;                                                   \
        }                                                                 \
    } while (0)

// tid 0 is the idle thread; 900..949 belong to the target; others do not.
autopsy_task task(__u32 tid) {
    autopsy_task t{};
    t.tid = tid;
    t.tgid = tid >= 900 && tid < 950 ? kProcess : tid;
    std::snprintf(t.comm, sizeof t.comm, "t%u", tid);
    return t;
}

autopsy_event event(autopsy_event_type type, __u64 time, __u32 who, __u32 other = 0) {
    autopsy_event e{};
    e.type = type;
    e.time_ns = time;
    e.task = task(who);
    e.other = task(other);
    return e;
}
autopsy_event exec(__u64 time, __u32 who) { return event(EV_EXEC, time, who); }
autopsy_event born(__u64 time, __u32 who) { return event(EV_NEW, time, who, 900); }
autopsy_event wake(__u64 time, __u32 who) { return event(EV_WAKEUP, time, who); }
autopsy_event sleeps(__u64 time, __u32 who, __u32 next = 0) {
    autopsy_event e = event(EV_SWITCH, time, who, next);
    e.prev_state = 1;
    return e;
}
autopsy_event loses_cpu(__u64 time, __u32 who, __u32 next) {
    autopsy_event e = event(EV_SWITCH, time, who, next);
    e.runnable = 1;
    return e;
}
autopsy_event gets_cpu(__u64 time, __u32 who, __u32 after = 0) { return event(EV_SWITCH, time, after, who); }
autopsy_event dies(__u64 time, __u32 who, __u32 next = 0) {
    autopsy_event e = event(EV_SWITCH, time, who, next);
    e.prev_state = AUTOPSY_STATE_DEAD;
    e.kernel_on_cpu_ns = 7;
    e.kernel_runnable_ns = 8;
    e.kernel_turns = 9;
    return e;
}

ThreadLedgers run(const std::vector<autopsy_event> &events) {
    ThreadLedgers ledgers(kProcess);
    for (const autopsy_event &e : events) ledgers.add(e);
    // True for every sequence, sane or not: no time is lost or invented.
    for (const ThreadLedger &t : ledgers.threads()) CHECK(t.accounted_ns() == t.lifetime_ns());
    return ledgers;
}

bool times(const ThreadLedger &t, __u64 on_cpu, __u64 runnable, __u64 blocked, __u64 unknown) {
    return t.on_cpu_ns == on_cpu && t.runnable_ns == runnable && t.blocked_ns == blocked && t.unknown_ns == unknown;
}

void normal_life() {
    const auto l = run({born(100, 901), gets_cpu(103, 901), sleeps(113, 901), wake(133, 901), gets_cpu(134, 901),
                        event(EV_EXIT, 138, 901), dies(139, 901)});
    CHECK(l.threads().size() == 1 && l.impossible() == 0);
    const ThreadLedger &t = l.threads()[0];
    CHECK(times(t, 15, 4, 20, 0));
    CHECK(t.after_wakeup_ns == 4);  // 3 after being born, 1 after waking
    CHECK(t.turns == 2 && t.gone() && t.from_birth && t.lifetime_ns() == 39);
    CHECK(t.kernel_on_cpu_ns == 7 && t.kernel_runnable_ns == 8 && t.kernel_turns == 9);
}

void two_threads_swap_one_cpu() {
    const auto l = run({exec(0, 900), born(10, 901), loses_cpu(20, 900, 901), loses_cpu(50, 901, 900), dies(60, 900, 901),
                        dies(65, 901)});
    CHECK(l.threads().size() == 2 && l.impossible() == 0);
    CHECK(times(l.threads()[0], 30, 30, 0, 0) && !l.threads()[0].from_birth && l.threads()[0].turns == 2);
    CHECK(times(l.threads()[1], 35, 20, 0, 0) && l.threads()[1].turns == 2);
    // Waits that began by losing the CPU are not wakeup waits.
    CHECK(l.threads()[0].after_wakeup_ns == 0 && l.threads()[1].after_wakeup_ns == 10);
}

void harmless_oddities() {
    // Woken while running, and while waiting for a CPU: nothing changes.
    auto l = run({exec(0, 900), wake(5, 900), loses_cpu(10, 900, 77), wake(12, 900), gets_cpu(15, 900, 77), dies(20, 900)});
    CHECK(l.impossible() == 0 && times(l.threads()[0], 15, 5, 0, 0) && l.threads()[0].redundant_wakeups == 2);
    // About to sleep, but a signal was waiting: the state bits say asleep, the
    // run queue says runnable. The run queue is right.
    autopsy_event e = loses_cpu(10, 900, 77);
    e.prev_state = 1;
    l = run({exec(0, 900), e, gets_cpu(14, 900, 77), dies(15, 900)});
    CHECK(l.impossible() == 0 && times(l.threads()[0], 11, 4, 0, 0));
    // The kernel gives a finished thread's id to a new one.
    l = run({born(0, 901), gets_cpu(1, 901), dies(2, 901), born(10, 901), gets_cpu(13, 901), dies(20, 901)});
    CHECK(l.threads().size() == 2 && l.impossible() == 0 && times(l.threads()[1], 7, 3, 0, 0));
    // Other programs are ignored.
    l = run({exec(0, 900), event(EV_SWITCH, 5, 77, 78), dies(9, 900, 77)});
    CHECK(l.threads().size() == 1 && l.impossible() == 0 && times(l.threads()[0], 9, 0, 0, 0));
}

void impossible_sequences() {
    // A lost WAKEUP: on the CPU straight from sleep. 10..40 is not guessed at.
    auto l = run({exec(0, 900), sleeps(10, 900), gets_cpu(40, 900), dies(50, 900)});
    CHECK(l.impossible() == 1 && times(l.threads()[0], 20, 0, 0, 30));
    // A lost switch-out: gets the CPU while already on it.
    l = run({exec(0, 900), gets_cpu(30, 900), dies(40, 900)});
    CHECK(l.impossible() == 1 && times(l.threads()[0], 10, 0, 0, 30));
    // A lost switch-in: leaves a CPU it was not on.
    l = run({born(0, 901), sleeps(30, 901), wake(35, 901), gets_cpu(36, 901), dies(40, 901)});
    CHECK(l.impossible() == 1 && times(l.threads()[0], 4, 1, 5, 30));
    // Time running backwards.
    l = run({exec(100, 900), sleeps(90, 900), wake(120, 900), gets_cpu(121, 900), dies(130, 900)});
    CHECK(l.impossible() == 1 && times(l.threads()[0], 9, 1, 20, 0));
    // Events for a thread never announced, or already gone.
    CHECK(run({wake(5, 901)}).impossible() == 1);
    CHECK(run({exec(0, 900), dies(5, 900), wake(6, 900)}).impossible() == 1);
    // Born twice, exiting while asleep, and an unknown kind of event.
    CHECK(run({born(0, 901), born(1, 901)}).impossible() == 1);
    CHECK(run({exec(0, 900), sleeps(5, 900), event(EV_EXIT, 6, 900)}).impossible() == 1);
    CHECK(run({event(static_cast<autopsy_event_type>(99), 0, 900)}).impossible() == 1);
}

void recordings() {
    char path[] = "/tmp/autopsy-test-XXXXXX";
    close(mkstemp(path));
    const autopsy::Recording out{kProcess, 3, 4, 5, 17.5, {exec(0, 900), dies(9, 900)}};
    autopsy::Recording in;
    CHECK(autopsy::save_recording(path, out).empty());
    CHECK(autopsy::load_recording(path, in).empty());
    CHECK(in.target_tgid == kProcess && in.lost_in_kernel == 3 && in.lost_in_queue == 4 && in.probes_skipped == 5 && in.skew_ppm == 17.5 && in.events.size() == 2);
    CHECK(in.events.size() == 2 && in.events[1].time_ns == 9 && in.events[1].kernel_turns == 9);

    const long size = static_cast<long>(sizeof(autopsy::RecordingHeader) + 2 * sizeof(autopsy_event));
    for (const long cut : {size - 1, size - static_cast<long>(sizeof(autopsy_event)), 20L, 0L}) {
        CHECK(truncate(path, cut) == 0);
        CHECK(!autopsy::load_recording(path, in).empty());
    }
    CHECK(autopsy::save_recording(path, out).empty());
    if (std::FILE *f = std::fopen(path, "ab")) {  // one stray byte at the end
        std::fputc('x', f);
        std::fclose(f);
    }
    CHECK(!autopsy::load_recording(path, in).empty());
    unlink(path);
    CHECK(!autopsy::load_recording(path, in).empty());
    CHECK(!autopsy::save_recording("/no/such/directory/file", out).empty());
}

}  // namespace

int main() {
    normal_life();
    two_threads_swap_one_cpu();
    harmless_oddities();
    impossible_sequences();
    recordings();
    if (failures == 0) std::puts("thread_ledger_test: ok");
    return failures == 0 ? 0 : 1;
}

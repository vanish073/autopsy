// Feeds hand-made events to the state machine and checks every number.
// Also saves and reloads a recording. No root needed.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "recording.hpp"
#include "report.hpp"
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

autopsy_event request(autopsy_event_type type, __u64 time, __u32 who, __u64 id, __u64 lost = 0) {
    autopsy_event e = event(type, time, who);
    e.request_id = id;
    e.lost_so_far = lost;
    return e;
}
autopsy_event starts(__u64 time, __u32 who, __u64 id, __u64 lost = 0) { return request(EV_REQ_START, time, who, id, lost); }
autopsy_event ends(__u64 time, __u32 who, __u64 id, __u64 lost = 0) { return request(EV_REQ_END, time, who, id, lost); }

ThreadLedgers run(const std::vector<autopsy_event> &events, std::uint64_t slow_ns = 0) {
    ThreadLedgers ledgers(kProcess, slow_ns);
    for (const autopsy_event &e : events) ledgers.add(e);
    ledgers.finish();
    for (const autopsy::RequestLedger &r : ledgers.slow_requests()) CHECK(r.balanced() || r.inconsistent);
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
    CHECK(t.turns == 2 && t.gone() && t.from_birth && t.lifetime_ns() == 39);
    CHECK(t.kernel_on_cpu_ns == 7 && t.kernel_runnable_ns == 8 && t.kernel_turns == 9);
}

void two_threads_swap_one_cpu() {
    const auto l = run({exec(0, 900), born(10, 901), loses_cpu(20, 900, 901), loses_cpu(50, 901, 900), dies(60, 900, 901),
                        dies(65, 901)});
    CHECK(l.threads().size() == 2 && l.impossible() == 0);
    CHECK(times(l.threads()[0], 30, 30, 0, 0) && !l.threads()[0].from_birth && l.threads()[0].turns == 2);
    CHECK(times(l.threads()[1], 35, 20, 0, 0) && l.threads()[1].turns == 2);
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

bool spent(const autopsy::RequestLedger &r, __u64 on_cpu, __u64 runnable, __u64 blocked, __u64 unknown) {
    using autopsy::Spent;
    return r.spent_ns(Spent::OnCpu) == on_cpu && r.spent_ns(Spent::Runnable) == runnable &&
           r.spent_ns(Spent::Blocked) == blocked && r.spent_ns(Spent::Unknown) == unknown;
}

void requests() {
    // 3 on CPU, 20 blocked, 2 runnable, 5 on CPU. What the thread did before
    // and after the request is not part of it.
    auto l = run({exec(0, 900), starts(10, 900, 7), sleeps(13, 900), wake(33, 900), gets_cpu(35, 900),
                  ends(40, 900, 7), dies(60, 900)});
    CHECK(l.requests() == 1 && l.broken_requests() == 0 && l.impossible() == 0 && l.slow_requests().size() == 1);
    const autopsy::RequestLedger &r = l.slow_requests().at(0);
    CHECK(r.id == 7 && r.total_ns() == 30 && spent(r, 8, 2, 20, 0) && r.trusted() && r.intervals.size() == 4);
    CHECK(times(l.threads()[0], 38, 2, 20, 0));  // the thread's own ledger is not disturbed

    // Only requests of at least 20 are kept. One of exactly 20 is slow.
    l = run({exec(0, 900), starts(10, 900, 1), ends(29, 900, 1), starts(30, 900, 2), ends(50, 900, 2), dies(60, 900)}, 20);
    CHECK(l.requests() == 2 && l.slow_requests().size() == 1 && l.slow_requests()[0].id == 2);

    // Two threads, each with its own request, sharing one CPU.
    l = run({exec(0, 900), born(1, 901), starts(5, 900, 1), loses_cpu(10, 900, 901), starts(12, 901, 2),
             loses_cpu(20, 901, 900), ends(25, 900, 1), loses_cpu(26, 900, 901), ends(30, 901, 2), dies(31, 901, 900),
             dies(32, 900)});
    CHECK(l.requests() == 2 && l.impossible() == 0 && l.slow_requests().size() == 2);
    CHECK(spent(l.slow_requests()[0], 10, 10, 0, 0) && spent(l.slow_requests()[1], 12, 6, 0, 0));

    // Something was lost on the machine while request 1 ran, but not during 2.
    l = run({exec(0, 900), starts(1, 900, 1, 0), ends(2, 900, 1, 4), starts(3, 900, 2, 4), ends(4, 900, 2, 4), dies(5, 900)});
    CHECK(l.slow_requests().size() == 2);
    CHECK(l.slow_requests()[0].incomplete && !l.slow_requests()[0].trusted() && l.slow_requests()[1].trusted());

    // A lost WAKEUP inside request 1: its sleep becomes unknown. Request 2 is fine.
    l = run({exec(0, 900), starts(1, 900, 1), sleeps(2, 900), gets_cpu(9, 900), ends(10, 900, 1), starts(11, 900, 2),
             ends(12, 900, 2), dies(13, 900)});
    CHECK(l.slow_requests().size() == 2 && spent(l.slow_requests()[0], 2, 0, 0, 7));
    CHECK(l.slow_requests()[0].inconsistent && l.slow_requests()[1].trusted());

    // Missing markers: an end without a start, a start without an end, a thread
    // that dies in the middle, and a recording that stops in the middle.
    CHECK(run({exec(0, 900), ends(5, 900, 1), dies(9, 900)}).broken_requests() == 1);
    l = run({exec(0, 900), starts(1, 900, 1), starts(5, 900, 2), ends(8, 900, 2), dies(9, 900)});
    CHECK(l.broken_requests() == 1 && l.requests() == 1 && spent(l.slow_requests().at(0), 3, 0, 0, 0));
    CHECK(run({exec(0, 900), starts(1, 900, 1), dies(9, 900)}).broken_requests() == 1);
    CHECK(run({exec(0, 900), starts(1, 900, 1)}).broken_requests() == 1);
    // Markers with different ids do not belong together.
    l = run({exec(0, 900), starts(1, 900, 1), ends(5, 900, 2), dies(9, 900)});
    CHECK(l.broken_requests() == 2 && l.requests() == 0);
}

autopsy_event sleeps_in(__u64 time, __u32 who, autopsy_call call, __u32 next = 0) {
    autopsy_event e = sleeps(time, who, next);
    e.call = call;
    return e;
}
autopsy_event wakes_with(__u64 time, __u32 who, __u32 waker, autopsy_call call) {
    autopsy_event e = event(EV_WAKEUP, time, who, waker);
    e.call = call;
    return e;
}

void blame() {
    using Kind = autopsy::BlockedOn::Kind;
    constexpr __u64 kLock = 0x1000, kElse = 0x2000;
    const auto call = [](__u32 op, __u64 address, __u32 value, __u32 timeout = 0) {
        return autopsy_call{SYS_futex, op | FUTEX_PRIVATE_FLAG, address, value, timeout};
    };
    const autopsy_call lock = call(FUTEX_WAIT, kLock, 2), unlock = call(FUTEX_WAKE, kLock, 1);
    const autopsy_call cond = call(FUTEX_WAIT_BITSET | FUTEX_CLOCK_REALTIME, kLock, 0);
    // Each thread runs on a CPU of its own here.
    const auto one_wait = [](autopsy_call wait, autopsy_call wake) {
        return run({exec(0, 900), born(0, 901), gets_cpu(0, 901), starts(5, 900, 1), sleeps_in(10, 900, wait),
                    wakes_with(60, 900, 901, wake), gets_cpu(61, 900), ends(65, 900, 1), dies(70, 900), dies(71, 901)})
            .slow_requests()
            .at(0);
    };

    autopsy::RequestLedger r = one_wait(lock, unlock);
    CHECK(r.trusted() && r.blocks.size() == 1 && r.blocks[0].kind == Kind::Lock && r.blocks[0].length_ns() == 50);
    CHECK(r.blocks[0].held.size() == 1 && r.blocks[0].held[0].holder.name == "t901");
    CHECK(r.blocked_ns(Kind::Lock) == 50 && spent(r, 9, 1, 50, 0));

    // Woken by somebody who was doing something else: no holder is named.
    for (const autopsy_call &other : {call(FUTEX_WAKE, kElse, 1), call(FUTEX_WAIT, kLock, 2), autopsy_call{SYS_read, 0, 0, 0, 0},
                                      autopsy_call{AUTOPSY_NO_CALL, 0, 0, 0, 0}}) {
        r = one_wait(lock, other);
        CHECK(r.blocks.at(0).kind == Kind::Lock && r.blocks[0].held.size() == 1 && r.blocks[0].held[0].holder.name.empty());
    }
    // A condition variable is never "held by" anyone; a timeout names nobody.
    r = one_wait(cond, unlock);
    CHECK(r.blocks.at(0).kind == Kind::Signal && r.blocks[0].held.empty() && r.blocks[0].woken_by.name == "t901");
    r = one_wait(cond, {AUTOPSY_NO_CALL, 0, 0, 0, 0});
    CHECK(r.blocks.at(0).kind == Kind::Signal && r.blocks[0].woken_by.name.empty());
    // Plain futex waits that are not a mutex: another value, or a timeout.
    CHECK(one_wait(call(FUTEX_WAIT, kLock, 1), unlock).blocks.at(0).kind == Kind::Signal);
    CHECK(one_wait(call(FUTEX_WAIT, kLock, 2, 1), unlock).blocks.at(0).kind == Kind::Signal);
    CHECK(one_wait({SYS_clock_nanosleep, 0, 0, 0, 0}, {AUTOPSY_NO_CALL, 0, 0, 0, 0}).blocks.at(0).kind == Kind::Timer);
    CHECK(one_wait({SYS_recvfrom, 0, 0, 0, 0}, {AUTOPSY_NO_CALL, 0, 0, 0, 0}).blocks.at(0).kind == Kind::Call);
    CHECK(one_wait({AUTOPSY_NO_CALL, 0, 0, 0, 0}, {AUTOPSY_NO_CALL, 0, 0, 0, 0}).blocks.at(0).kind == Kind::NoCall);

    // The disk: by the call even without the kernel's flag, and by the flag in any call.
    const auto disk_wait = [](autopsy_call in, bool flag) {
        autopsy_event asleep = sleeps_in(10, 900, in);
        asleep.waits_for_disk = flag;
        return run({exec(0, 900), starts(5, 900, 1), asleep, wakes_with(60, 900, 0, {AUTOPSY_NO_CALL, 0, 0, 0, 0}),
                    gets_cpu(61, 900), ends(65, 900, 1), dies(70, 900)}).slow_requests().at(0).blocks.at(0);
    };
    CHECK(disk_wait({SYS_fsync, 0, 0, 0, 0}, false).kind == Kind::Disk && !disk_wait({SYS_fsync, 0, 0, 0, 0}, false).device);
    CHECK(disk_wait({SYS_fsync, 0, 0, 0, 0}, true).device && disk_wait({SYS_pread64, 0, 0, 0, 0}, true).kind == Kind::Disk);
    CHECK(disk_wait({AUTOPSY_NO_CALL, 0, 0, 0, 0}, true).kind == Kind::PageFault);
    CHECK(disk_wait({SYS_read, 0, 0, 0, 0}, false).kind == Kind::Call);

    // A queue. 901 holds the lock from the start until 100. 900 (from 10) and
    // 902 (from 20) wait. 900 gets it at 100 and lets go at 103, waking 902.
    // 902 waited 80 for 901 and only 3 for 900, although 900 woke it.
    const auto l = run({exec(0, 900), born(0, 901), gets_cpu(0, 901), born(0, 902), gets_cpu(0, 902), starts(1, 900, 1),
                        starts(1, 902, 2), sleeps_in(10, 900, lock), sleeps_in(20, 902, lock),
                        wakes_with(100, 900, 901, unlock), gets_cpu(101, 900), wakes_with(103, 902, 900, unlock),
                        gets_cpu(104, 902), ends(105, 900, 1), ends(110, 902, 2),
                        // Later the lock is free again; old history must not leak in.
                        starts(200, 902, 3), sleeps_in(210, 902, lock), wakes_with(250, 902, 900, unlock),
                        gets_cpu(251, 902), ends(252, 902, 3), dies(300, 900), dies(300, 901), dies(300, 902)});
    CHECK(l.impossible() == 0 && l.slow_requests().size() == 3);
    const auto &queue = l.slow_requests().at(1).blocks.at(0).held;
    CHECK(l.slow_requests()[1].id == 2 && queue.size() == 2);
    CHECK(queue.at(0).holder.name == "t901" && queue[0].begin_ns == 20 && queue[0].end_ns == 100);
    CHECK(queue.at(1).holder.name == "t900" && queue[1].begin_ns == 100 && queue[1].end_ns == 103);
    const auto &later = l.slow_requests().at(2).blocks.at(0).held;
    CHECK(later.size() == 1 && later[0].holder.name == "t900" && later[0].begin_ns == 210);

    // 5,000 changes of hands while one thread waits throughout: all of them
    // must still be there at the end, although the history is trimmed.
    std::vector<autopsy_event> events = {exec(0, 900), born(0, 901), gets_cpu(0, 901), born(0, 902), gets_cpu(0, 902),
                                         starts(1, 902, 7), sleeps_in(5, 902, lock)};
    __u64 now = 10;
    for (int i = 0; i < 5000; i++, now += 10) {
        events.push_back(sleeps_in(now, 900, lock));
        events.push_back(wakes_with(now + 8, 900, 901, unlock));
        events.push_back(gets_cpu(now + 9, 900));
    }
    for (const autopsy_event &e : {wakes_with(now, 902, 900, unlock), gets_cpu(now + 1, 902), ends(now + 2, 902, 7),
                                   dies(now + 3, 900), dies(now + 3, 901), dies(now + 3, 902)})
        events.push_back(e);
    const auto many = run(events);
    CHECK(many.slow_requests().at(0).blocks.at(0).held.size() == 5001 && many.slow_requests()[0].trusted());
}

autopsy_event quota(__u32 type, __u64 time, __u32 cpu, __u64 group = 7, autopsy_task running = {}) {
    autopsy_event e{};
    if (running.tid == 0) std::snprintf(running.comm, sizeof running.comm, "swapper/3");
    e.running = running;
    e.type = type;
    e.time_ns = time;
    e.cpu = cpu;
    e.group = group;
    return e;
}
// A thread of another program, named "x<tid>".
autopsy_task stranger(__u32 tid) {
    autopsy_task t{};
    t.tid = t.tgid = tid;
    std::snprintf(t.comm, sizeof t.comm, "x%u", tid);
    return t;
}
// On `cpu`, `from` leaves and `to` arrives.
autopsy_event turn(__u64 time, __u32 cpu, autopsy_task from, autopsy_task to, bool still_wants = true) {
    autopsy_event e{};
    e.type = EV_SWITCH;
    e.time_ns = time;
    e.cpu = cpu;
    e.task = from;
    e.other = to;
    e.runnable = still_wants;
    return e;
}
// `who` now waits for `cpu`, which `running` has.
autopsy_event queues(autopsy_event_type type, __u64 time, __u32 who, __u32 cpu, autopsy_task running) {
    autopsy_event e = event(type, time, who);
    e.queue_cpu = static_cast<__u16>(cpu);
    e.running = running;
    return e;
}

void waits_for_cpu() {
    using Cause = autopsy::Waited::Cause;
    const autopsy_task me = task(900), mate = task(901), a = stranger(50), b = stranger(51);
    autopsy_task idle{};
    std::snprintf(idle.comm, sizeof idle.comm, "swapper/3");
    const auto same = [](const autopsy::Waited &w, Cause cause, const char *who, __u32 cpu, __u64 begin, __u64 end) {
        return w.cause == cause && w.who.name == who && w.cpu == cpu && w.begin_ns == begin && w.end_ns == end;
    };
    // Loses CPU 3 to a at 10; a hands it to b at 30; gets it back at 45.
    // The switch on CPU 4 must not matter.
    auto l = run({exec(0, 900), starts(5, 900, 1), turn(10, 3, me, a), turn(20, 4, a, b), turn(30, 3, a, b),
                  turn(45, 3, b, me), ends(50, 900, 1), dies(60, 900)});
    const autopsy::RequestLedger r = l.slow_requests().at(0);
    CHECK(r.trusted() && r.waits.size() == 2 && r.waited_ns(Cause::Behind) == 35);
    CHECK(same(r.waits.at(0), Cause::Behind, "x50", 3, 10, 30) && same(r.waits.at(1), Cause::Behind, "x51", 3, 30, 45));
    CHECK(l.pauses() == 0 && l.paused_cpu_ns() == 0);

    // The quota: paused from 9 to 40, so the wait from 10 is the quota's. After
    // 40 it is that of the stranger who has the CPU by then. A pause on
    // another CPU, a resume without a pause and a repeated pause change nothing.
    l = run({exec(0, 900), starts(5, 900, 1), quota(EV_RESUME, 6, 3), quota(EV_PAUSE, 7, 4), quota(EV_PAUSE, 9, 3),
             quota(EV_PAUSE, 9, 3), turn(10, 3, me, idle), quota(EV_RESUME, 40, 3, 7, a),
             turn(47, 3, a, me), ends(50, 900, 1), dies(60, 900)});
    const autopsy::RequestLedger q = l.slow_requests().at(0);
    CHECK(q.trusted() && q.waits.size() == 2);
    CHECK(same(q.waits.at(0), Cause::Quota, "", 3, 10, 40) && same(q.waits.at(1), Cause::Behind, "x50", 3, 40, 47));
    CHECK(l.pauses() == 2 && l.paused_cpu_ns() == 30);

    // Paused at two levels: it can go on only when both have resumed.
    l = run({exec(0, 900), starts(5, 900, 1), quota(EV_PAUSE, 9, 3, 7), turn(10, 3, me, idle), quota(EV_PAUSE, 12, 3, 8),
             quota(EV_RESUME, 20, 3, 7), quota(EV_RESUME, 30, 3, 8), turn(32, 3, idle, me), ends(50, 900, 1), dies(60, 900)});
    CHECK(l.slow_requests().at(0).waited_ns(Cause::Quota) == 20 && l.slow_requests().at(0).waited_ns(Cause::Free) == 2);

    // Two of ours on one paused CPU: each waits, but the CPU counts once. Then
    // 901 is moved to CPU 5 behind b, while 900 waits on for CPU 3.
    l = run({exec(0, 900), starts(1, 900, 1), queues(EV_NEW, 10, 901, 3, me), quota(EV_PAUSE, 20, 3),
             turn(20, 3, me, idle), queues(EV_MOVE, 40, 901, 5, b), quota(EV_RESUME, 50, 3), turn(50, 3, idle, me),
             turn(70, 5, b, mate), ends(80, 900, 1), dies(90, 900), dies(90, 901)});
    const autopsy::ThreadLedger moved = l.threads().at(1);
    CHECK(l.impossible() == 0 && l.paused_cpu_ns() == 30 && moved.runnable_ns == 60);
    CHECK((moved.waited_ns == std::array<std::uint64_t, 3>{20, 10 + 30, 0}));
    CHECK(l.slow_requests().at(0).waited_ns(Cause::Quota) == 30);

    // Woken while somebody is using the CPU: behind them, without any switch.
    l = run({exec(0, 900), starts(1, 900, 1), turn(10, 3, me, idle, false), queues(EV_WAKEUP, 30, 900, 6, a),
             turn(36, 6, a, me), ends(40, 900, 1), dies(50, 900)});
    const autopsy::RequestLedger w = l.slow_requests().at(0);
    CHECK(w.waits.size() == 1 && same(w.waits.at(0), Cause::Behind, "x50", 6, 30, 36));
}

autopsy_peer connection(__u64 socket, __u32 resends) {
    autopsy_peer p{};
    p.socket = socket;
    p.family = AF_INET;
    p.address = htonl(INADDR_LOOPBACK);
    p.port = 7272;
    p.is_tcp = 1;
    p.resends = resends;
    return p;
}
autopsy_event resend(__u64 time, __u64 socket, __u32 count) {
    autopsy_event e{};
    e.type = EV_RESEND;
    e.time_ns = time;
    e.peer = connection(socket, count);
    return e;
}

void network() {
    using Kind = autopsy::BlockedOn::Kind;
    const autopsy_call recv{SYS_recvfrom, 0, 5, 0, 0};
    const auto receives = [&](__u64 time, __u32 who, __u64 socket, __u32 resends) {
        autopsy_event e = sleeps_in(time, who, recv);
        e.peer = connection(socket, resends);
        return e;
    };
    // 900 waits on socket 1 from 10 to 60 and again from 70 to 80, 901 on
    // socket 2 throughout. Socket 1 had 3 resends before; nobody waited then.
    // One event (count 4) was lost on the way; the count makes up for it. The
    // resend at 65 hits nobody, the one on socket 3 belongs to no wait at all.
    const auto l = run({exec(0, 900), born(0, 901), gets_cpu(0, 901), starts(1, 900, 1), starts(1, 901, 2),
                        receives(5, 901, 2, 0), receives(10, 900, 1, 3), resend(30, 1, 5), resend(35, 2, 1),
                        wakes_with(60, 900, 0, {AUTOPSY_NO_CALL, 0, 0, 0, 0}), gets_cpu(61, 900), resend(65, 1, 6),
                        receives(70, 900, 1, 6), wakes_with(80, 900, 0, {AUTOPSY_NO_CALL, 0, 0, 0, 0}),
                        gets_cpu(81, 900), ends(85, 900, 1), wakes_with(90, 901, 0, {AUTOPSY_NO_CALL, 0, 0, 0, 0}),
                        gets_cpu(91, 901), ends(95, 901, 2), dies(99, 900), dies(99, 901)});
    CHECK(l.impossible() == 0 && l.slow_requests().size() == 2);
    const autopsy::RequestLedger a = l.slow_requests().at(0), b = l.slow_requests().at(1);
    CHECK(a.trusted() && a.blocks.size() == 2 && a.blocks[0].kind == Kind::Network && a.blocked_ns(Kind::Network) == 60);
    CHECK(a.blocks.at(0).peer == "127.0.0.1:7272 over the network");
    CHECK(a.blocks.at(0).resends == 2 && a.blocks.at(1).resends == 0 && a.resends() == 2 && b.resends() == 1);
    CHECK(l.resends() == 7 && l.resends_nobody_waited() == 4);

    // Socket 1 is closed and its address used again: the count starts over.
    const auto again = run({exec(0, 900), receives(10, 900, 1, 3), wakes_with(20, 900, 0, {AUTOPSY_NO_CALL, 0, 0, 0, 0}),
                            gets_cpu(21, 900), receives(30, 900, 1, 0), resend(35, 1, 1),
                            wakes_with(40, 900, 0, {AUTOPSY_NO_CALL, 0, 0, 0, 0}), gets_cpu(41, 900), dies(50, 900)});
    CHECK(again.resends() == 4 && again.resends_nobody_waited() == 3);

    autopsy_peer p = connection(1, 0);
    p.port = 0;
    CHECK(autopsy::peer_name(p) == "somebody to connect");
    p.family = AF_UNIX;
    CHECK(autopsy::peer_name(p) == "another program, on a local socket");
}

// The comparison with the kernel: what it accepts, and what it must not.
void kernel_check() {
    const auto agrees = [](__u64 cpu, __u64 runnable, __s64 short_cpu, __s64 short_runnable, __u64 kernel_cpu,
                           __u64 kernel_runnable) {
        autopsy::ThreadLedger t;
        t.on_cpu_ns = cpu, t.runnable_ns = runnable;
        t.kernel_short_on_cpu_ns = short_cpu, t.kernel_short_runnable_ns = short_runnable;
        t.kernel_on_cpu_ns = kernel_cpu, t.kernel_runnable_ns = kernel_runnable;
        return autopsy::check_thread(t, false);
    };
    CHECK(agrees(100'000, 5'000, 0, 0, 100'000, 5'000));
    CHECK(agrees(95'000, 5'000, -5'000, 5'000, 100'000, 0));    // a turn booked from the wakeup (B19)
    CHECK(agrees(105'000, 0, 5'000, 0, 100'000, 0));            // the end of a turn booked too early (B37)
    CHECK(!agrees(95'000, 5'000, -3'000, 3'000, 100'000, 0));   // 2% more than that explains
    CHECK(!agrees(95'000, 5'000, 0, 0, 100'000, 0));            // not explained at all
    CHECK(!agrees(100'000, 0, -5'000, 5'000, 95'000, 5'000));   // the wrong way round
    CHECK(!agrees(100'000, 0, 5'000, 0, 100'000, 0));           // equal although it should not be
    CHECK(!agrees(93'000, 5'000, -5'000, 5'000, 100'000, 0));   // 2% of the time is missing
}

// The clocks may be any distance apart; only changes of the distance count, and
// only big ones. Here it passes zero, where the 32 bits wrap around.
void late_bookkeeping() {
    const auto lag = [](autopsy_event e, __s32 lag, __s32 other_lag = 0) {
        e.kernel_lag_ns = static_cast<__u32>(lag);
        if (e.type == EV_SWITCH) e.other_lag_ns = static_cast<__u32>(other_lag);
        return e;
    };
    const auto l = run({lag(born(0, 901), -20'000), lag(gets_cpu(50'000, 901), 777, 10'000),          // waited: 30 us more
                        lag(loses_cpu(100'000, 901, 800), 200'000), lag(gets_cpu(400'000, 901), 777, -20'000),  // turn: 190 more
                        lag(sleeps(500'000, 901), -16'000), lag(wake(600'000, 901), -20'000),         // turn: 4 more, too little
                        lag(gets_cpu(650'000, 901), 777, 20'000), lag(dies(900'000, 901), -20'000)});  // 40 more, then 40 less
    CHECK(l.impossible() == 0 && l.threads().size() == 1);
    CHECK(l.threads().at(0).kernel_short_on_cpu_ns == 190'000 - 40'000);
    CHECK(l.threads().at(0).kernel_short_runnable_ns == 30'000 - 220'000 + 40'000);

    // After a wakeup small amounts count too (2 us), but never more than the wait
    // (3 us, not 9). After losing the CPU small ones do not.
    const auto small = run({lag(born(0, 901), 0), lag(gets_cpu(50'000, 901), 0, 2'000), lag(sleeps(60'000, 901), 0),
                            lag(wake(70'000, 901), 0), lag(gets_cpu(73'000, 901), 0, 9'000),
                            lag(loses_cpu(80'000, 901, 800), 0), lag(gets_cpu(90'000, 901), 0, 4'000),
                            lag(dies(99'000, 901), 4'000)});
    CHECK(small.threads().at(0).kernel_short_runnable_ns == 2'000 + 3'000);
    CHECK(small.threads().at(0).kernel_short_on_cpu_ns == -2'000 - 3'000);

    // The wakeup itself was booked 70 us late: the kernel's wait is longer.
    const auto wakeup = run({lag(born(0, 901), 70'000), lag(gets_cpu(50'000, 901), 0, 0), lag(dies(60'000, 901), 0)});
    CHECK(wakeup.threads().at(0).kernel_short_runnable_ns == -70'000);
    CHECK(wakeup.threads().at(0).kernel_short_on_cpu_ns == 0);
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
    requests();
    blame();
    waits_for_cpu();
    network();
    kernel_check();
    late_bookkeeping();
    recordings();
    if (failures == 0) std::puts("thread_ledger_test: ok");
    return failures == 0 ? 0 : 1;
}

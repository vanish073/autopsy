// The state machine: turns scheduler events into time per thread.
//
// At any moment a thread is in exactly one state: RUNNING, RUNNABLE or BLOCKED.
// Each event ends one state and begins the next, and the time in between is
// added to the state that just ended. Nothing is estimated, so
//
//     on CPU + runnable + blocked + unknown = the thread's lifetime
//
// "unknown" stays zero unless an event arrives that cannot follow from the one
// before it, for example a thread getting the CPU while it was asleep. That
// means an event was lost or this code is wrong. The time is then not guessed
// at: it goes to "unknown" and the thread is marked inconsistent.
//
// This file never touches the kernel. Same events in, same answer out, so it
// can be tested with hand-made events and re-run on recorded ones.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "events.h"
#include "request_ledger.hpp"
#include "syscalls.hpp"

namespace autopsy {

enum class ThreadState { Running, Runnable, Blocked, Gone };

struct ThreadLedger {
    std::uint32_t tid = 0;        // the kernel's global id
    std::uint32_t inner_tid = 0;  // the id seen inside WSL
    std::string name;
    bool from_birth = false;  // false for the main thread: it existed before exec

    ThreadState state = ThreadState::Running;
    std::uint64_t start_ns = 0;  // when we first knew its state
    std::uint64_t since_ns = 0;  // when the current state began

    std::uint64_t on_cpu_ns = 0, runnable_ns = 0, blocked_ns = 0, unknown_ns = 0;
    // The kernel sometimes books a change at an older time than it happened
    // (bugs.md, B37). How much longer our times should be than the kernel's
    // because of that. Only for the check against the kernel.
    std::int64_t kernel_short_on_cpu_ns = 0, kernel_short_runnable_ns = 0;
    std::uint32_t usual_lag_ns = 0;       // between the two clocks, see autopsy_event
    std::int64_t booked_late_ns = 0;      // how late the kernel booked the last change
    bool woken = false;                   // RUNNABLE because of a wakeup, not a lost CPU
    std::uint64_t turns = 0;              // times it was given a CPU
    std::uint64_t impossible = 0;         // events that could not follow the previous one
    std::uint64_t redundant_wakeups = 0;  // woken while already awake; harmless

    std::optional<OpenRequest> request;  // the one it is working on now
    autopsy_call sleeps_in{};            // BLOCKED: the call it went to sleep in
    bool waits_for_disk = false;         // BLOCKED: the kernel's flag at that moment
    autopsy_peer peer{};                 // BLOCKED: the socket it waits on, if any
    std::uint32_t resends = 0;           // ... and packets sent again on it since then

    // RUNNABLE: the CPU it queues for, and the causes of this wait so far.
    std::uint32_t queue_cpu = 0;
    std::vector<Waited> waits;
    // All its waits for a CPU, by Waited::Cause. Together they are runnable_ns.
    std::array<std::uint64_t, 3> waited_ns{};

    // The kernel's own totals, filled in when the thread is gone.
    std::uint64_t kernel_on_cpu_ns = 0, kernel_runnable_ns = 0, kernel_turns = 0;

    bool gone() const { return state == ThreadState::Gone; }
    std::uint64_t lifetime_ns() const { return since_ns - start_ns; }
    std::uint64_t accounted_ns() const { return on_cpu_ns + runnable_ns + blocked_ns + unknown_ns; }
};

class ThreadLedgers {
public:
    // Requests that took at least `slow_ns` keep their ledger; the others are
    // only counted.
    explicit ThreadLedgers(std::uint32_t target_tgid, std::uint64_t slow_ns = 0)
        : tgid_(target_tgid), slow_ns_(slow_ns) {}

    void add(const autopsy_event &e) {
        switch (e.type) {
        case EV_EXEC: begin(e, ThreadState::Running, false); break;
        case EV_NEW: begin(e, ThreadState::Runnable, true); break;
        case EV_SWITCH:
            // Whoever waits for this CPU was behind the old thread until now,
            // and is behind the new one from here on.
            settle(e.cpu, e.time_ns);
            cpus_[e.cpu].running = e.other;
            if (ours(e.task)) leaves_cpu(e);
            if (ours(e.other)) gets_cpu(e);
            break;
        case EV_MOVE: moves(e); break;
        case EV_PAUSE:
        case EV_RESUME: changes_quota(e); break;
        case EV_WAKEUP: wakes(e); break;
        case EV_EXIT: exits(e); break;
        case EV_RESEND: sends_again(e); break;
        case EV_REQ_START: starts_request(e); break;
        case EV_REQ_END: ends_request(e); break;
        default: orphans_++;
        }
    }

    const std::vector<ThreadLedger> &threads() const { return threads_; }

    // The recording is over. Requests still open will never get their end.
    void finish() {
        for (ThreadLedger &t : threads_) abandon_request(t);
    }

    bool somebody_waits_for(std::uint32_t cpu) const {
        const auto it = cpus_.find(cpu);
        return it != cpus_.end() && !it->second.waiting.empty();
    }

    // CPU quota. `paused_cpu_ns` counts each CPU once, however many threads were
    // waiting for it; that is also how the kernel counts (cpu.stat).
    std::uint64_t pauses() const { return pauses_; }
    std::uint64_t paused_cpu_ns() const { return paused_cpu_ns_; }

    // Packets TCP sent again on our connections: all of them, and those during
    // which no thread was waiting on the connection.
    std::uint64_t resends() const { return resends_; }
    std::uint64_t resends_nobody_waited() const { return resends_unseen_; }

    const std::vector<RequestLedger> &slow_requests() const { return slow_requests_; }  // in order of their end
    std::uint64_t requests() const { return requests_; }                // complete ones, fast and slow
    std::uint64_t broken_requests() const { return broken_requests_; }  // start or end missing

    // Events that fit no known thread, or of no known type.
    std::uint64_t orphans() const { return orphans_; }

    std::uint64_t impossible() const {
        std::uint64_t n = orphans_;
        for (const ThreadLedger &t : threads_) n += t.impossible;
        return n;
    }

private:
    // A mutex that at least one thread is waiting for right now.
    struct Release {
        Other by;
        std::uint64_t time_ns;
    };
    struct Lock {
        int waiters = 0;
        std::vector<Release> releases;  // since the first of the current waiters arrived
        std::size_t trim_at = 1024;
    };

    // A CPU that our threads wait for.
    struct Cpu {
        autopsy_task running{};              // up to date only while somebody waits
        std::vector<std::size_t> waiting;    // indices into threads_
        std::vector<std::uint64_t> paused;   // the groups paused here right now
        std::uint64_t settled_ns = 0;        // all waits are accounted for up to here
    };

    bool ours(const autopsy_task &t) const { return t.tgid == tgid_; }

    // Gives every thread that waits for this CPU the time since the last change.
    void settle(std::uint32_t number, std::uint64_t now) {
        Cpu &cpu = cpus_[number];
        if (now <= cpu.settled_ns) return;
        const std::uint64_t from = cpu.settled_ns;
        cpu.settled_ns = now;
        if (cpu.waiting.empty()) return;
        Waited w{Waited::Cause::Free, {}, number, 0, now};
        if (!cpu.paused.empty()) {
            // Even if another program runs here meanwhile, the quota comes
            // first: without it we would get our share.
            w.cause = Waited::Cause::Quota;
            paused_cpu_ns_ += now - from;
        } else if (cpu.running.tid != 0 || cpu.running.comm[0] == '\0') {
            w.cause = Waited::Cause::Behind;  // no name if an event was lost
            w.who = other(cpu.running);
        }
        for (const std::size_t i : cpu.waiting) {
            ThreadLedger &t = threads_[i];
            w.begin_ns = std::max(from, t.since_ns);
            if (w.begin_ns >= now) continue;
            t.waited_ns[static_cast<std::size_t>(w.cause)] += w.length_ns();
            Waited *last = t.waits.empty() ? nullptr : &t.waits.back();
            if (last && last->end_ns == w.begin_ns && last->cause == w.cause && last->cpu == w.cpu &&
                last->who.tid == w.who.tid && last->who.name == w.who.name)
                last->end_ns = now;
            else
                t.waits.push_back(w);
        }
    }

    void joins_queue(ThreadLedger &t, std::uint32_t number, std::uint64_t now) {
        settle(number, now);
        t.queue_cpu = number;
        cpus_[number].waiting.push_back(static_cast<std::size_t>(&t - threads_.data()));
    }
    void leaves_queue(ThreadLedger &t, std::uint64_t now) {
        settle(t.queue_cpu, now);
        std::erase(cpus_[t.queue_cpu].waiting, static_cast<std::size_t>(&t - threads_.data()));
    }

    void moves(const autopsy_event &e) {
        ThreadLedger *t = find(e.task);
        if (!t) return;
        if (t->state != ThreadState::Runnable) {
            t->impossible++;
            return;
        }
        leaves_queue(*t, e.time_ns);
        joins_queue(*t, e.queue_cpu, e.time_ns);
        cpus_[e.queue_cpu].running = e.running;
    }

    void changes_quota(const autopsy_event &e) {
        settle(e.cpu, e.time_ns);
        Cpu &cpu = cpus_[e.cpu];
        const auto it = std::find(cpu.paused.begin(), cpu.paused.end(), e.group);
        if (e.type == EV_PAUSE && it == cpu.paused.end()) {
            cpu.paused.push_back(e.group);
            pauses_++;
        } else if (e.type == EV_RESUME && it != cpu.paused.end()) {
            cpu.paused.erase(it);
        }
        // Nobody reported the switches during the pause.
        if (e.type == EV_RESUME) cpu.running = e.running;
        // Otherwise the pause began before the target did, or an event was lost.
    }

    ThreadLedger *find(const autopsy_task &who) {
        const auto it = current_.find(who.tid);
        if (it != current_.end() && !threads_[it->second].gone()) return &threads_[it->second];
        orphans_++;
        return nullptr;
    }

    void begin(const autopsy_event &e, ThreadState state, bool from_birth) {
        // The kernel reuses the ids of finished threads, so an old ledger under
        // this id is normal if that thread is gone, and impossible if not.
        const auto it = current_.find(e.task.tid);
        if (it != current_.end() && !threads_[it->second].gone()) {
            threads_[it->second].impossible++;
            return;
        }
        ThreadLedger t;
        t.tid = e.task.tid;
        t.inner_tid = e.inner_tid;
        t.name = e.task.comm;
        t.from_birth = from_birth;
        t.state = state;
        t.usual_lag_ns = e.kernel_lag_ns;
        t.woken = state == ThreadState::Runnable;  // being born counts as a wakeup
        t.start_ns = t.since_ns = e.time_ns;
        t.turns = state == ThreadState::Running ? 1 : 0;
        current_[t.tid] = threads_.size();
        threads_.push_back(t);
        if (state == ThreadState::Runnable) {
            joins_queue(threads_.back(), e.queue_cpu, e.time_ns);
            cpus_[e.queue_cpu].running = e.running;
        }
    }

    static Spent spent_as(ThreadState state) {
        return state == ThreadState::Running    ? Spent::OnCpu
               : state == ThreadState::Runnable ? Spent::Runnable
                                                : Spent::Blocked;
    }

    // End the current state at `now` and begin `next`. `possible` says whether
    // this event can follow from the current state.
    void move(ThreadLedger &t, std::uint64_t now, ThreadState next, bool possible) {
        if (now < t.since_ns) {  // time ran backwards
            possible = false;
            now = t.since_ns;
        }
        const std::uint64_t spent = now - t.since_ns;
        if (t.state == ThreadState::Runnable) {
            leaves_queue(t, now);
            if (t.request && possible)
                t.request->waits.insert(t.request->waits.end(), t.waits.begin(), t.waits.end());
            t.waits.clear();
        }
        // A block that ended with a wakeup is added by wakes(), which knows why.
        const bool explained = possible && t.state == ThreadState::Blocked;
        if (t.request && !explained)
            t.request->add(possible ? spent_as(t.state) : Spent::Unknown, t.since_ns, now);
        if (!possible) {
            t.impossible++;
            t.unknown_ns += spent;
        } else if (t.state == ThreadState::Running) {
            t.on_cpu_ns += spent;
        } else if (t.state == ThreadState::Runnable) {
            t.runnable_ns += spent;
        } else {
            t.blocked_ns += spent;
        }
        t.state = next;
        t.since_ns = now;
        t.woken = false;
    }

    // Called before each change of state: at what (older) time did the kernel
    // book it? `late` is measured from the last wakeup, so it is negative if that one
    // was booked late as well.
    static void compare_clocks(ThreadLedger &t, std::uint64_t now, std::uint32_t lag_ns) {
        constexpr std::int64_t kSmall = 5'000;
        if (t.state == ThreadState::Blocked) {
            t.usual_lag_ns = lag_ns;
            t.booked_late_ns = 0;
            return;
        }
        std::int64_t late = static_cast<std::int32_t>(lag_ns - t.usual_lag_ns);
        if (t.state == ThreadState::Runnable && t.woken && late > 0) {
            // Here the kernel books the start at the wakeup (B19): any amount is
            // possible, but not more than the whole wait.
            late = std::min(late, now > t.since_ns ? static_cast<std::int64_t>(now - t.since_ns) : 0);
        } else if (late > -kSmall && late < kSmall) {
            // Not put down to the kernel: our own mistakes were of that size
            // (B20, B29), and the check must go on finding those.
            t.usual_lag_ns = lag_ns;
            late = 0;
        }
        const std::int64_t longer = late - t.booked_late_ns;
        t.booked_late_ns = late;
        if (t.state == ThreadState::Running) t.kernel_short_on_cpu_ns += longer;
        if (t.state == ThreadState::Runnable) t.kernel_short_runnable_ns += longer;
    }

    void leaves_cpu(const autopsy_event &e) {
        ThreadLedger *t = find(e.task);
        if (!t) return;
        if (t->state == ThreadState::Blocked) stops_waiting(*t);  // its wakeup was lost
        const bool dead = (e.prev_state & AUTOPSY_STATE_DEAD) != 0;
        if (t->state == ThreadState::Running && !dead && !e.runnable) {
            t->sleeps_in = e.call;
            t->waits_for_disk = e.waits_for_disk;
            t->peer = e.peer;
            t->resends = 0;
            // Those from before the wait, for example while connecting.
            if (e.peer.is_tcp) resends_unseen_ += new_resends(e.peer);
            if (waits_for_mutex(e.call)) locks_[e.call.arg0].waiters++;
        }
        const ThreadState next = dead         ? ThreadState::Gone
                                 : e.runnable ? ThreadState::Runnable
                                              : ThreadState::Blocked;
        compare_clocks(*t, e.time_ns, e.kernel_lag_ns);
        move(*t, e.time_ns, next, t->state == ThreadState::Running);
        if (next == ThreadState::Runnable) joins_queue(*t, e.cpu, t->since_ns);
        if (dead) {
            abandon_request(*t);
            t->kernel_on_cpu_ns = e.kernel_on_cpu_ns;
            t->kernel_runnable_ns = e.kernel_runnable_ns;
            t->kernel_turns = e.kernel_turns;
        }
    }

    void gets_cpu(const autopsy_event &e) {
        ThreadLedger *t = find(e.other);
        if (!t) return;
        if (t->state == ThreadState::Blocked) stops_waiting(*t);  // its wakeup was lost
        compare_clocks(*t, e.time_ns, e.other_lag_ns);
        move(*t, e.time_ns, ThreadState::Running, t->state == ThreadState::Runnable);
        t->turns++;
    }

    void wakes(const autopsy_event &e) {
        ThreadLedger *t = find(e.task);
        if (!t) return;
        // A thread can be woken just before it falls asleep. It then simply
        // carries on, and its state does not change.
        if (t->state == ThreadState::Blocked) {
            BlockedOn why = explain(*t, e);
            if (t->request && e.time_ns >= t->since_ns) t->request->add_blocked(std::move(why));
            compare_clocks(*t, e.time_ns, e.kernel_lag_ns);
            move(*t, e.time_ns, ThreadState::Runnable, true);
            t->woken = true;
            joins_queue(*t, e.queue_cpu, t->since_ns);
            cpus_[e.queue_cpu].running = e.running;
        } else {
            t->redundant_wakeups++;
        }
    }

    Other other(const autopsy_task &who) const {
        const auto it = current_.find(who.tid);
        return {ours(who) && it != current_.end() ? threads_[it->second].inner_tid : 0, who.comm};
    }

    // Why was this thread blocked? Called when it is woken, because the waker
    // is half of the evidence.
    BlockedOn explain(ThreadLedger &t, const autopsy_event &wakeup) {
        BlockedOn b;
        b.call = t.sleeps_in.number;
        b.begin_ns = t.since_ns;
        b.end_ns = wakeup.time_ns;
        if (t.waits_for_disk || saves_to_disk(b.call)) {
            b.kind = BlockedOn::Kind::Disk;
            b.device = t.waits_for_disk;
            if (b.call == AUTOPSY_NO_CALL) b.kind = BlockedOn::Kind::PageFault;
        } else if (b.call == SYS_nanosleep || b.call == SYS_clock_nanosleep) {
            b.kind = BlockedOn::Kind::Timer;
        } else if (waits_for_mutex(t.sleeps_in)) {
            b.kind = BlockedOn::Kind::Lock;
            b.address = t.sleeps_in.arg0;
            explain_lock(t, wakeup, b);
        } else if (b.call == SYS_futex) {
            b.kind = BlockedOn::Kind::Signal;
            b.address = t.sleeps_in.arg0;
            // Name the waker only if it was waking this very address. If not,
            // the wait timed out and "the waker" is a bystander (bugs.md, B15).
            if (wakes_address(wakeup.call, b.address)) b.woken_by = other(wakeup.other);
        } else if (t.peer.socket != 0) {
            b.kind = BlockedOn::Kind::Network;
            b.peer = peer_name(t.peer);
            b.resends = t.resends;
        } else {
            b.kind = b.call == AUTOPSY_NO_CALL ? BlockedOn::Kind::NoCall : BlockedOn::Kind::Call;
        }
        return b;
    }

    // Who held the lock while this thread waited?
    //
    // As long as somebody waits for a mutex, every unlock wakes a waiter. So
    // the wakeups of all its waiters, not just this thread's own, show every
    // change of hands: whoever did the waking held the lock until then.
    // Blaming only this thread's own waker would be wrong in a queue: that is
    // the thread just ahead of it, which may have held the lock for an instant.
    void explain_lock(ThreadLedger &t, const autopsy_event &wakeup, BlockedOn &b) {
        Lock &lock = locks_[b.address];
        if (unlocks_mutex(wakeup.call, b.address))
            lock.releases.push_back({other(wakeup.other), wakeup.time_ns});
        if (lock.releases.size() >= lock.trim_at) trim(b.address, lock);
        std::uint64_t from = b.begin_ns;
        for (const Release &r : lock.releases) {
            if (r.time_ns <= from) continue;
            b.held.push_back({r.by, from, r.time_ns});
            from = r.time_ns;
        }
        if (from < b.end_ns) b.held.push_back({{}, from, b.end_ns});  // nobody can be named
        stops_waiting(t);
    }

    // A lock that always has a waiter would collect releases for ever. Drop those
    // from before the oldest wait that is still going on.
    void trim(std::uint64_t address, Lock &lock) {
        std::uint64_t oldest = UINT64_MAX;
        for (const ThreadLedger &t : threads_)
            if (t.state == ThreadState::Blocked && waits_for_mutex(t.sleeps_in) && t.sleeps_in.arg0 == address)
                oldest = std::min(oldest, t.since_ns);
        std::erase_if(lock.releases, [oldest](const Release &r) { return r.time_ns <= oldest; });
        lock.trim_at = std::max<std::size_t>(1024, 2 * lock.releases.size());
    }

    // Forget a lock as soon as nobody waits for it, to save memory. Its old
    // releases are no longer needed: the next wait starts after all of them.
    void stops_waiting(ThreadLedger &t) {
        if (!waits_for_mutex(t.sleeps_in)) return;
        const auto it = locks_.find(t.sleeps_in.arg0);
        if (it != locks_.end() && --it->second.waiters == 0) locks_.erase(it);
        t.sleeps_in = {};
    }

    // How many more than last time. A lower count means a new connection that got
    // the address of an old one.
    std::uint32_t new_resends(const autopsy_peer &p) {
        std::uint32_t &seen = resends_seen_[p.socket];
        const std::uint32_t fresh = p.resends >= seen ? p.resends - seen : p.resends;
        seen = p.resends;
        resends_ += fresh;
        return fresh;
    }

    // TCP sent a packet again. Whoever waits on that connection at the moment is
    // affected. The event carries the kernel's running count, so even a lost
    // event would not be missed for long.
    void sends_again(const autopsy_event &e) {
        const std::uint32_t fresh = new_resends(e.peer);
        bool somebody_waits = false;
        for (ThreadLedger &t : threads_)
            if (t.state == ThreadState::Blocked && t.peer.socket == e.peer.socket) {
                t.resends += fresh;
                somebody_waits = true;
            }
        if (!somebody_waits) resends_unseen_ += fresh;
    }

    void exits(const autopsy_event &e) {
        ThreadLedger *t = find(e.task);
        // Only a running thread can exit. Its last switch still follows.
        if (t && t->state != ThreadState::Running) t->impossible++;
    }

    void starts_request(const autopsy_event &e) {
        ThreadLedger *t = find(e.task);
        if (!t) return;
        // It is executing the probe, so it must be running.
        if (t->state != ThreadState::Running || e.time_ns < t->since_ns) t->impossible++;
        abandon_request(*t);  // its end was lost
        OpenRequest r;
        r.id = e.request_id;
        r.begin_ns = e.time_ns;
        r.lost_before = e.lost_so_far;
        r.impossible_before = t->impossible;
        t->request = std::move(r);
    }

    void ends_request(const autopsy_event &e) {
        ThreadLedger *t = find(e.task);
        if (!t) return;
        if (t->state != ThreadState::Running || e.time_ns < t->since_ns) t->impossible++;
        if (!t->request || t->request->id != e.request_id || e.time_ns < t->request->begin_ns) {
            broken_requests_++;  // an end without its start
            abandon_request(*t);
            return;
        }
        requests_++;
        OpenRequest &r = *t->request;
        const std::uint64_t end = e.time_ns;
        if (end - r.begin_ns >= slow_ns_) {
            // The interval that is still going on belongs to the request up to now.
            r.add(t->state == ThreadState::Running ? Spent::OnCpu : Spent::Unknown, t->since_ns, end);
            RequestLedger slow;
            slow.id = r.id;
            slow.inner_tid = t->inner_tid;
            slow.begin_ns = r.begin_ns;
            slow.end_ns = end;
            slow.incomplete = e.lost_so_far != r.lost_before;
            slow.inconsistent = t->impossible != r.impossible_before;
            slow.intervals = std::move(r.intervals);
            slow.blocks = std::move(r.blocks);
            slow.waits = std::move(r.waits);
            slow_requests_.push_back(std::move(slow));
        }
        t->request.reset();
    }

    void abandon_request(ThreadLedger &t) {
        broken_requests_ += t.request.has_value();
        t.request.reset();
    }

    std::uint32_t tgid_;
    std::uint64_t slow_ns_;
    std::unordered_map<std::uint64_t, Lock> locks_;  // by address
    std::unordered_map<std::uint32_t, Cpu> cpus_;
    std::uint64_t pauses_ = 0, paused_cpu_ns_ = 0;
    std::unordered_map<std::uint64_t, std::uint32_t> resends_seen_;  // by socket
    std::uint64_t resends_ = 0, resends_unseen_ = 0;
    std::vector<RequestLedger> slow_requests_;
    std::uint64_t requests_ = 0, broken_requests_ = 0;
    std::vector<ThreadLedger> threads_;                         // in order of appearance
    std::unordered_map<std::uint32_t, std::size_t> current_;  // global tid -> index above
    std::uint64_t orphans_ = 0;
};

}  // namespace autopsy

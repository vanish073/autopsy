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
    bool woken = false;          // RUNNABLE because of a wakeup, not a lost CPU
    std::uint64_t start_ns = 0;  // when we first knew its state
    std::uint64_t since_ns = 0;  // when the current state began

    std::uint64_t on_cpu_ns = 0, runnable_ns = 0, blocked_ns = 0, unknown_ns = 0;
    std::uint64_t after_wakeup_ns = 0;    // the part of runnable_ns spent between a wakeup and the next CPU
    std::uint64_t turns = 0;              // times it was given a CPU
    std::uint64_t impossible = 0;         // events that could not follow the previous one
    std::uint64_t redundant_wakeups = 0;  // woken while already awake; harmless

    std::optional<OpenRequest> request;  // the one it is working on now
    autopsy_call sleeps_in{};            // BLOCKED: the call it went to sleep in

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
            if (ours(e.task)) leaves_cpu(e);
            if (ours(e.other)) gets_cpu(e);
            break;
        case EV_WAKEUP: wakes(e); break;
        case EV_EXIT: exits(e); break;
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

    bool ours(const autopsy_task &t) const { return t.tgid == tgid_; }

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
        t.woken = state == ThreadState::Runnable;  // being born counts as a wakeup
        t.start_ns = t.since_ns = e.time_ns;
        t.turns = state == ThreadState::Running ? 1 : 0;
        current_[t.tid] = threads_.size();
        threads_.push_back(t);
    }

    static Spent spent_as(ThreadState state) {
        return state == ThreadState::Running    ? Spent::OnCpu
               : state == ThreadState::Runnable ? Spent::Runnable
                                                : Spent::Blocked;
    }

    // End the current state at `now` and begin `next`. `possible` says whether
    // this event can follow from the current state.
    static void move(ThreadLedger &t, std::uint64_t now, ThreadState next, bool possible) {
        if (now < t.since_ns) {  // time ran backwards
            possible = false;
            now = t.since_ns;
        }
        const std::uint64_t spent = now - t.since_ns;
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
            if (t.woken) t.after_wakeup_ns += spent;
        } else {
            t.blocked_ns += spent;
        }
        t.state = next;
        t.since_ns = now;
        t.woken = false;
    }

    void leaves_cpu(const autopsy_event &e) {
        ThreadLedger *t = find(e.task);
        if (!t) return;
        if (t->state == ThreadState::Blocked) stops_waiting(*t);  // its wakeup was lost
        const bool dead = (e.prev_state & AUTOPSY_STATE_DEAD) != 0;
        if (t->state == ThreadState::Running && !dead && !e.runnable) {
            t->sleeps_in = e.call;
            if (waits_for_mutex(e.call)) locks_[e.call.arg0].waiters++;
        }
        const ThreadState next = dead         ? ThreadState::Gone
                                 : e.runnable ? ThreadState::Runnable
                                              : ThreadState::Blocked;
        move(*t, e.time_ns, next, t->state == ThreadState::Running);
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
            move(*t, e.time_ns, ThreadState::Runnable, true);
            t->woken = true;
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
        if (b.call == SYS_nanosleep || b.call == SYS_clock_nanosleep) {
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
    std::vector<RequestLedger> slow_requests_;
    std::uint64_t requests_ = 0, broken_requests_ = 0;
    std::vector<ThreadLedger> threads_;                         // in order of appearance
    std::unordered_map<std::uint32_t, std::size_t> current_;  // global tid -> index above
    std::uint64_t orphans_ = 0;
};

}  // namespace autopsy

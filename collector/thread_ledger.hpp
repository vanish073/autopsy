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

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "events.h"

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

    // The kernel's own totals, filled in when the thread is gone.
    std::uint64_t kernel_on_cpu_ns = 0, kernel_runnable_ns = 0, kernel_turns = 0;

    bool gone() const { return state == ThreadState::Gone; }
    std::uint64_t lifetime_ns() const { return since_ns - start_ns; }
    std::uint64_t accounted_ns() const { return on_cpu_ns + runnable_ns + blocked_ns + unknown_ns; }
};

class ThreadLedgers {
public:
    explicit ThreadLedgers(std::uint32_t target_tgid) : tgid_(target_tgid) {}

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
        default: orphans_++;
        }
    }

    const std::vector<ThreadLedger> &threads() const { return threads_; }

    // Events that fit no known thread, or of no known type.
    std::uint64_t orphans() const { return orphans_; }

    std::uint64_t impossible() const {
        std::uint64_t n = orphans_;
        for (const ThreadLedger &t : threads_) n += t.impossible;
        return n;
    }

private:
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

    // End the current state at `now` and begin `next`. `possible` says whether
    // this event can follow from the current state.
    static void move(ThreadLedger &t, std::uint64_t now, ThreadState next, bool possible) {
        if (now < t.since_ns) {  // time ran backwards
            possible = false;
            now = t.since_ns;
        }
        const std::uint64_t spent = now - t.since_ns;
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
        const bool dead = (e.prev_state & AUTOPSY_STATE_DEAD) != 0;
        const ThreadState next = dead         ? ThreadState::Gone
                                 : e.runnable ? ThreadState::Runnable
                                              : ThreadState::Blocked;
        move(*t, e.time_ns, next, t->state == ThreadState::Running);
        if (dead) {
            t->kernel_on_cpu_ns = e.kernel_on_cpu_ns;
            t->kernel_runnable_ns = e.kernel_runnable_ns;
            t->kernel_turns = e.kernel_turns;
        }
    }

    void gets_cpu(const autopsy_event &e) {
        ThreadLedger *t = find(e.other);
        if (!t) return;
        move(*t, e.time_ns, ThreadState::Running, t->state == ThreadState::Runnable);
        t->turns++;
    }

    void wakes(const autopsy_event &e) {
        ThreadLedger *t = find(e.task);
        if (!t) return;
        // A thread can be woken just before it falls asleep. It then simply
        // carries on, and its state does not change.
        if (t->state == ThreadState::Blocked) {
            move(*t, e.time_ns, ThreadState::Runnable, true);
            t->woken = true;
        } else {
            t->redundant_wakeups++;
        }
    }

    void exits(const autopsy_event &e) {
        ThreadLedger *t = find(e.task);
        // Only a running thread can exit. Its last switch still follows.
        if (t && t->state != ThreadState::Running) t->impossible++;
    }

    std::uint32_t tgid_;
    std::vector<ThreadLedger> threads_;                         // in order of appearance
    std::unordered_map<std::uint32_t, std::size_t> current_;  // global tid -> index above
    std::uint64_t orphans_ = 0;
};

}  // namespace autopsy

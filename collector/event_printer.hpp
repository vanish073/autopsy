// Turns events into lines a person can read. No kernel access, so it can be
// tested with hand-made events.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>
#include <unordered_map>

#include "events.h"
#include "syscalls.hpp"

static_assert(sizeof(autopsy_event) == 128, "kernel and collector must agree on the layout");
static_assert(std::is_trivially_copyable_v<autopsy_event>);

namespace autopsy {

class EventPrinter {
public:
    EventPrinter(std::FILE *out, std::uint32_t target_tgid) : out_(out), tgid_(target_tgid) {}

    void header() const {
        std::fprintf(out_, "%5s %11s %4s  %-7s %7s  %s\n", "event", "time_ms", "cpu", "what", "thread",
                     "detail");
    }

    // One event prints one line, or two when a switch is between two threads of
    // the target: both lines then carry the same event number.
    void print(const autopsy_event &e) {
        number_++;
        if (number_ == 1) start_ns_ = e.time_ns;
        switch (e.type) {
        case EV_EXEC:
            inner_[e.task.tid] = e.inner_tid;
            line(e, "START", e.task, "program starts; this is its main thread, on the CPU now");
            break;
        case EV_NEW:
            inner_[e.task.tid] = e.inner_tid;
            line(e, "NEW", e.task, "created by " + name(e.other) + ", now waiting for a CPU");
            break;
        case EV_SWITCH:
            if (ours(e.task)) line(e, "OFF", e.task, why_off(e));
            if (ours(e.other)) line(e, "ON", e.other, "gets the CPU after " + name(e.task));
            if (!ours(e.task) && !ours(e.other))
                line(e, "(other)", e.other, name_next(e.other) + " gets the CPU; one of ours is waiting for it");
            break;
        case EV_WAKEUP:
            line(e, "WAKE", e.task, "can run again, now waiting for a CPU; " + woken_by(e.other));
            break;
        case EV_EXIT:
            line(e, "EXIT", e.task, "is finishing");
            break;
        case EV_REQ_START:
            line(e, "REQ>", e.task, "starts request " + std::to_string(e.request_id));
            break;
        case EV_REQ_END:
            line(e, "<REQ", e.task, "finishes request " + std::to_string(e.request_id));
            break;
        case EV_MOVE:
            line(e, "MOVE", e.task, "still waiting, now for CPU " + std::to_string(e.queue_cpu));
            break;
        case EV_PAUSE: plain_line(e, "PAUSE", "CPU quota used up: our threads may not run on this CPU"); break;
        case EV_RESUME: plain_line(e, "RESUME", "new CPU quota: our threads may run on this CPU again"); break;
        case EV_RESEND:
            plain_line(e, "RESEND", "TCP sent a packet again on one of our connections");
            break;
        default:
            line(e, "?", e.task, "unknown event type " + std::to_string(e.type));
        }
    }

    bool ours(const autopsy_task &t) const { return t.tgid == tgid_; }

private:
    void line(const autopsy_event &e, const char *what, const autopsy_task &who,
              const std::string &detail) const {
        // Signed, because records from different CPUs can be slightly out of
        // order until the reorder window exists (Shift 5).
        const auto since = static_cast<std::int64_t>(e.time_ns - start_ns_);
        std::fprintf(out_, "%5llu %11.3f %4u  %-7s %7u  %s\n",
                     static_cast<unsigned long long>(number_), static_cast<double>(since) / 1e6, e.cpu,
                     what, shown_id(who), detail.c_str());
    }

    void plain_line(const autopsy_event &e, const char *what, const char *detail) const { line(e, what, e.task, detail); }

    // Our own threads are shown with the id they have inside WSL, the one `ps`
    // and `pattern` print.
    std::uint32_t shown_id(const autopsy_task &t) const {
        const auto it = inner_.find(t.tid);
        return it == inner_.end() ? t.tid : it->second;
    }

    std::string name(const autopsy_task &t) const {
        if (t.tid == 0) return "idle (nothing was running)";
        if (ours(t)) return "our thread " + std::to_string(shown_id(t));
        return std::string(t.comm);
    }

    std::string woken_by(const autopsy_task &t) const {
        if (t.comm[0] == '\0') return "waker unknown";
        if (t.tid == 0) return "woken by an interrupt (that CPU was idle)";
        return "woken while " + name(t) + " was running";
    }

    std::string why_off(const autopsy_event &e) const {
        constexpr std::uint32_t kInterruptible = 0x1, kUninterruptible = 0x2;
        const std::string to = "; CPU goes to " + name_next(e.other);
        // Not split into "pushed" and "volunteered": e.preempt cannot tell them
        // apart (bugs.md, B16).
        if (e.runnable) return "loses the CPU but still wants to run" + to;
        if (e.prev_state & AUTOPSY_STATE_DEAD) return "gone for good" + to;
        if (e.prev_state & kInterruptible) return "goes to sleep in " + call_name(e.call.number) + to;
        if (e.prev_state & kUninterruptible) return "goes to sleep in " + call_name(e.call.number) + " (cannot be interrupted)" + to;
        char raw[16];
        std::snprintf(raw, sizeof raw, "0x%x", e.prev_state);
        return std::string("stopped, state ") + raw + to;
    }

    std::string name_next(const autopsy_task &t) const { return t.tid == 0 ? "idle" : name(t); }

    std::FILE *out_;
    std::uint32_t tgid_;
    std::uint64_t number_ = 0;
    std::uint64_t start_ns_ = 0;
    std::unordered_map<std::uint32_t, std::uint32_t> inner_;  // global tid -> id inside WSL
};

}  // namespace autopsy

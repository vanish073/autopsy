// Everything that is worked out from the events of one run: reorder them, feed
// the state machine, and keep count of what does not belong.
//
// A live run and a replay both go through this class, in the same order, so
// they give the same answer.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "events.h"
#include "reorder.hpp"
#include "thread_ledger.hpp"

namespace autopsy {

class Analysis {
public:
    // Keeps the first `keep_first` events, in time order, for printing.
    // Requests that took at least `slow_ns` get a ledger.
    Analysis(std::uint32_t target_tgid, std::size_t keep_first, std::uint64_t slow_ns)
        : tgid_(target_tgid), keep_first_(keep_first), ledgers_(target_tgid, slow_ns) {}

    void add(const autopsy_event &e) {
        events_++;
        reorder_.add(e, [this](const autopsy_event &next) { take(next); });
    }
    void finish() {
        reorder_.finish([this](const autopsy_event &next) { take(next); });
        ledgers_.finish();
    }

    std::uint64_t events() const { return events_; }
    std::uint64_t foreign() const { return foreign_; }  // not about the target at all
    std::uint64_t bystanders() const { return bystanders_; }  // others taking turns on a CPU we wait for
    const ReorderWindow &reorder() const { return reorder_; }
    const ThreadLedgers &ledgers() const { return ledgers_; }
    const std::vector<autopsy_event> &first_events() const { return first_; }

private:
    void take(const autopsy_event &e) {
        if (first_.size() < keep_first_) first_.push_back(e);
        const bool about_target = e.task.tgid == tgid_ || (e.type == EV_SWITCH && e.other.tgid == tgid_);
        // A switch between two others is sent only while one of ours waits.
        const bool bystander = !about_target && e.type == EV_SWITCH && ledgers_.somebody_waits_for(e.cpu);
        bystanders_ += bystander;
        foreign_ += !about_target && !bystander && e.type != EV_PAUSE && e.type != EV_RESUME &&
                    e.type != EV_RESEND;
        ledgers_.add(e);
    }

    std::uint32_t tgid_;
    std::size_t keep_first_;
    std::uint64_t events_ = 0, foreign_ = 0, bystanders_ = 0;
    ReorderWindow reorder_;
    ThreadLedgers ledgers_;
    std::vector<autopsy_event> first_;
};

}  // namespace autopsy

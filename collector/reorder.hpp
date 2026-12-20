// Puts events back in time order.
//
// A probe reads the clock and then reserves its place in the ring buffer. Two
// CPUs can do that at the same moment, and Windows can even pause a CPU between
// the two steps (bugs.md, B22), so a record may arrive before one with an
// earlier time. This holds each event back until events at least
// `window` newer have been seen, and releases them oldest first.
//
// An event that turns up after a newer one was already released is "late". It
// is counted and still passed on; a run with late events is not trusted.
#pragma once

#include <algorithm>
#include <cstdint>
#include <queue>
#include <vector>

#include "events.h"

namespace autopsy {

class ReorderWindow {
public:
    static constexpr std::uint64_t kDefaultWindowNs = 250'000'000;  // 250 ms

    explicit ReorderWindow(std::uint64_t window_ns = kDefaultWindowNs) : window_ns_(window_ns) {}

    template <typename Release>
    void add(const autopsy_event &e, Release &&release) {
        const std::uint64_t time = e.time_ns;
        if (time < newest_ns_) {
            out_of_order_++;
            worst_ns_ = std::max(worst_ns_, newest_ns_ - time);
        }
        if (time < released_ns_) {
            late_++;
            release(e);
            return;
        }
        newest_ns_ = std::max(newest_ns_, time);
        waiting_.push({e, arrival_++});
        while (!waiting_.empty() && newest_ns_ - waiting_.top().event.time_ns > window_ns_) release_oldest(release);
    }

    // The recording is over: release everything that is still waiting.
    template <typename Release>
    void finish(Release &&release) {
        while (!waiting_.empty()) release_oldest(release);
    }

    std::uint64_t late() const { return late_; }
    std::uint64_t out_of_order() const { return out_of_order_; }  // repaired or late
    std::uint64_t worst_ns() const { return worst_ns_; }          // how far back the worst one was

private:
    struct Waiting {
        autopsy_event event;
        std::uint64_t arrival;  // keeps events with equal times in arrival order
    };
    struct Newer {
        bool operator()(const Waiting &a, const Waiting &b) const {
            return a.event.time_ns != b.event.time_ns ? a.event.time_ns > b.event.time_ns : a.arrival > b.arrival;
        }
    };

    template <typename Release>
    void release_oldest(Release &&release) {
        const autopsy_event e = waiting_.top().event;
        waiting_.pop();
        released_ns_ = e.time_ns;
        release(e);
    }

    std::uint64_t window_ns_;
    std::uint64_t newest_ns_ = 0, released_ns_ = 0;
    std::uint64_t arrival_ = 0;
    std::uint64_t late_ = 0, out_of_order_ = 0, worst_ns_ = 0;
    std::priority_queue<Waiting, std::vector<Waiting>, Newer> waiting_;  // oldest on top
};

}  // namespace autopsy

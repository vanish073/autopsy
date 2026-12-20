// The two threads of a live run:
//
//   reader (the caller)  --- SpscQueue --->  aggregator (started here)
//
// The reader must empty the kernel's ring buffer quickly, so all it does is
// copy. If the queue is full it counts a lost event and moves on; it never
// waits, because then the kernel's buffer would overflow instead.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "analysis.hpp"
#include "recording.hpp"
#include "spsc_queue.hpp"

namespace autopsy {

// 32 MB: about a second of the fastest event stream seen so far.
template <std::size_t Capacity = 262144>
class Pipeline {
public:
    // `save_to`: also keep every event there, in arrival order. May be null.
    Pipeline(std::size_t keep_first, std::uint64_t slow_ns, EventList *save_to)
        : keep_first_(keep_first), slow_ns_(slow_ns), save_to_(save_to) {}
    ~Pipeline() { stop(); }
    Pipeline(const Pipeline &) = delete;
    Pipeline &operator=(const Pipeline &) = delete;

    void start() {
        aggregator_ = std::thread([this] { aggregate(); });
    }

    // Reader thread only. Call set_target() before the first offer().
    void set_target(std::uint32_t tgid) { tgid_ = tgid; }
    void offer(const autopsy_event &e) { lost_ += !queue_.try_push(e); }

    // Reader thread only: no more events. Waits for the aggregator to finish.
    void stop() {
        done_.store(true, std::memory_order_release);
        if (aggregator_.joinable()) aggregator_.join();
    }

    // Only after stop().
    std::uint64_t lost() const { return lost_; }
    const std::optional<Analysis> &analysis() const { return analysis_; }  // empty if no event came

private:
    void aggregate() {
        for (;;) {
            // Read `done_` first: whatever was pushed before it was set is then
            // certain to be seen by the loop below.
            const bool done = done_.load(std::memory_order_acquire);
            autopsy_event e;
            while (queue_.try_pop(e)) {
                // tgid_ was written before the first push, so it is visible here.
                if (!analysis_) analysis_.emplace(tgid_, keep_first_, slow_ns_);
                if (save_to_) save_to_->push_back(e);
                analysis_->add(e);
            }
            if (done) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (analysis_) analysis_->finish();
    }

    std::size_t keep_first_;
    std::uint64_t slow_ns_;
    EventList *save_to_;
    SpscQueue<autopsy_event, Capacity> queue_;
    std::atomic<bool> done_{false};
    std::uint32_t tgid_ = 0;
    std::uint64_t lost_ = 0;
    std::optional<Analysis> analysis_;
    std::thread aggregator_;
};

}  // namespace autopsy

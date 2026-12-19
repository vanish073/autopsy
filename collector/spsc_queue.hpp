// A fixed-size queue between exactly two threads: one only pushes, the other
// only pops. SPSC = single producer, single consumer.
//
// Why it needs no lock: each counter has exactly one writer. The producer alone
// changes pushed_, the consumer alone changes popped_, and a slot belongs to
// one side at a time. The counters say whose turn it is.
//
// Why the order of operations matters: the producer writes the item first and
// announces it second. Without an explicit rule, the compiler or the CPU may
// swap those two, and the consumer would read a slot that is not filled yet.
//   store(release)  "everything I wrote before this is finished"
//   load(acquire)   "if I see that value, I also see everything before it"
// The same pair works in the other direction: the consumer finishes copying an
// item out before it announces that the slot is free.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <type_traits>

namespace autopsy {

template <typename T, std::size_t Capacity>
class SpscQueue {
    static_assert(Capacity > 0 && (Capacity & (Capacity - 1)) == 0, "Capacity must be a power of two");
    static_assert(std::is_trivially_copyable_v<T>, "items are copied byte by byte");
    static_assert(std::atomic<std::size_t>::is_always_lock_free);

public:
    SpscQueue() = default;
    SpscQueue(const SpscQueue &) = delete;
    SpscQueue &operator=(const SpscQueue &) = delete;

    // Producer thread only. Puts a copy of `item` at the back of the queue.
    // Returns false, and changes nothing, if the queue is full. The caller must
    // count that as a drop; the queue never waits and never overwrites.
    bool try_push(const T &item) {
        const std::size_t pushed = pushed_.load(std::memory_order_relaxed);  // our own counter
        if (pushed - popped_seen_ == Capacity) {
            // Looks full, going by the last value we saw. Look again.
            popped_seen_ = popped_.load(std::memory_order_acquire);
            if (pushed - popped_seen_ == Capacity) return false;
        }
        slots_[pushed % Capacity] = item;
        pushed_.store(pushed + 1, std::memory_order_release);
        return true;
    }

    // Consumer thread only. Copies the oldest item into `out`.
    // Returns false, and changes nothing, if the queue is empty.
    bool try_pop(T &out) {
        const std::size_t popped = popped_.load(std::memory_order_relaxed);  // our own counter
        if (popped == pushed_seen_) {
            pushed_seen_ = pushed_.load(std::memory_order_acquire);
            if (popped == pushed_seen_) return false;
        }
        out = slots_[popped % Capacity];
        popped_.store(popped + 1, std::memory_order_release);
        return true;
    }

private:
    // CPUs move memory between cores in blocks of 64 bytes (cache lines). If
    // both threads wrote to the same block, it would bounce between their cores
    // although they share no data ("false sharing"). So each side gets its own.
    static constexpr std::size_t kCacheLine = 64;

    // Written by the producer. Both counters only go up; 64 bits never run out.
    alignas(kCacheLine) std::atomic<std::size_t> pushed_{0};
    std::size_t popped_seen_ = 0;  // the last popped_ the producer looked at

    // Written by the consumer.
    alignas(kCacheLine) std::atomic<std::size_t> popped_{0};
    std::size_t pushed_seen_ = 0;  // the last pushed_ the consumer looked at

    alignas(kCacheLine) std::array<T, Capacity> slots_{};
};

}  // namespace autopsy

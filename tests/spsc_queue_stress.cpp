// Two threads push numbered records through the queue as fast as they can.
// Every record must arrive once, in order, and in one piece.
//
//   spsc_queue_stress [millions of records, default 100]
//
// The records have the size of a real autopsy_event.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>

#include "events.h"
#include "spsc_queue.hpp"

namespace {

// Many copies of the same number: if a record were read while it was still being
// written, the copies would differ.
struct Record {
    std::uint64_t copies[sizeof(autopsy_event) / sizeof(std::uint64_t)];
};
static_assert(sizeof(Record) == sizeof(autopsy_event));

template <std::size_t Capacity>
using SpscQueueFor = autopsy::SpscQueue<Record, Capacity>;

template <std::size_t Capacity>
void run(std::uint64_t count) {
    auto queue = std::make_unique<SpscQueueFor<Capacity>>();
    std::uint64_t full = 0, empty = 0;
    const auto begin = std::chrono::steady_clock::now();

    std::thread producer([&] {
        for (std::uint64_t n = 0; n < count; n++) {
            Record r;
            for (auto &c : r.copies) c = n;
            while (!queue->try_push(r)) {  // this test must not lose any, so retry
                full++;
                std::this_thread::yield();
            }
        }
    });
    for (std::uint64_t n = 0; n < count; n++) {
        Record r;
        while (!queue->try_pop(r)) {
            empty++;
            std::this_thread::yield();
        }
        for (const auto c : r.copies)
            if (c != n) {
                std::printf("FAILED: expected record %llu, got a piece of %llu\n",
                            static_cast<unsigned long long>(n), static_cast<unsigned long long>(c));
                std::fflush(stdout);
                std::_Exit(1);
            }
    }
    producer.join();
    Record extra;
    if (queue->try_pop(extra)) {
        std::puts("FAILED: more records came out than went in");
        std::_Exit(1);
    }

    const std::chrono::duration<double> took = std::chrono::steady_clock::now() - begin;
    std::printf("capacity %6zu: %llu records in order, %.1f million/s (found full %llu times, empty %llu)\n",
                Capacity, static_cast<unsigned long long>(count),
                static_cast<double>(count) / took.count() / 1e6, static_cast<unsigned long long>(full),
                static_cast<unsigned long long>(empty));
}

}  // namespace

int main(int argc, char **argv) {
    const long millions = argc > 1 ? std::atol(argv[1]) : 100;
    if (millions <= 0) {
        std::fprintf(stderr, "usage: %s [millions of records]\n", argv[0]);
        return 2;
    }
    const std::uint64_t count = static_cast<std::uint64_t>(millions) * 1'000'000;
    // Smallest first. A mistake then shows up within a few records, while
    // ThreadSanitizer still has a short history to search for its report.
    run<2>(count / 20);  // nearly always full or empty: the edge cases
    run<65536>(count);   // the normal case
    std::puts("spsc_queue_stress: ok");
    return 0;
}

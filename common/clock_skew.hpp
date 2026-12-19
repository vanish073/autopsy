// Guard against the kernel's two timebases disagreeing.
//
// Linux keeps time in two families of clocks:
//
//   ADJUSTED  CLOCK_MONOTONIC, CLOCK_REALTIME, timers and sleeps, and
//             bpf_ktime_get_ns(), which stamps every Autopsy event.
//             Time-sync software is allowed to speed these up or slow them down.
//
//   RAW       CLOCK_MONOTONIC_RAW, and everything the scheduler accounts:
//             schedstat, thread CPU time, perf timestamps, cgroup cpu.stat.
//             Nothing adjusts these.
//
// Normally the two differ by a few parts per million and nobody notices. But an
// adjustment of up to 10% is legal, and it has been observed on this WSL2
// machine (see DESIGN.md §2.1). When that happens, a duration measured on one
// family cannot be compared with, or subtracted from, a duration measured on
// the other.
//
// The adjustment on that machine changed every few seconds, so a short check
// before a measurement proves nothing about the measurement itself. The rule is:
// read a ClockPair when the measurement starts and another when it ends, and
// throw the measurement away if skew_ppm() between them is not acceptable.

#pragma once

#include <sys/timex.h>
#include <time.h>

#include <cmath>
#include <cstdint>

namespace autopsy {

// Normal clock discipline stays under about 500 ppm (0.05%). The project's
// accuracy target is 1%, so anything above 0.2% is refused.
inline constexpr double kMaxClockSkewPpm = 2000.0;

inline std::int64_t clock_now_ns(clockid_t id) {
    timespec ts{};
    clock_gettime(id, &ts);
    return ts.tv_sec * 1'000'000'000LL + ts.tv_nsec;
}

// Both clocks, read at (nearly) the same instant.
struct ClockPair {
    std::int64_t adjusted_ns = 0;  // CLOCK_MONOTONIC
    std::int64_t raw_ns = 0;       // CLOCK_MONOTONIC_RAW
};

// Reads raw, adjusted, raw. If the two raw readings are far apart this thread
// was interrupted in the middle and the pairing is poor, so it tries again.
inline ClockPair read_clock_pair() {
    ClockPair pair;
    for (int attempt = 0; attempt < 100; attempt++) {
        const std::int64_t raw_before = clock_now_ns(CLOCK_MONOTONIC_RAW);
        const std::int64_t adjusted = clock_now_ns(CLOCK_MONOTONIC);
        const std::int64_t raw_after = clock_now_ns(CLOCK_MONOTONIC_RAW);
        pair = {adjusted, raw_before + (raw_after - raw_before) / 2};
        if (raw_after - raw_before < 20'000) break;
    }
    return pair;
}

// How much faster the ADJUSTED clock ran than the RAW clock between two
// readings, in parts per million. Negative means ADJUSTED ran slow.
// Pairing error is a few microseconds, so give it at least ~100 ms of span.
inline double skew_ppm(const ClockPair &begin, const ClockPair &end) {
    const double raw = static_cast<double>(end.raw_ns - begin.raw_ns);
    const double adjusted = static_cast<double>(end.adjusted_ns - begin.adjusted_ns);
    if (raw <= 0) return 0;
    return (adjusted / raw - 1.0) * 1e6;
}

inline bool skew_acceptable(double ppm) { return std::fabs(ppm) <= kMaxClockSkewPpm; }

// What the kernel's clock discipline is set to right now (read-only).
struct KernelClockAdjustment {
    long tick = 0;        // microseconds per tick; 10000 means no adjustment
    double freq_ppm = 0;  // fine frequency adjustment
};

inline KernelClockAdjustment read_kernel_adjustment() {
    KernelClockAdjustment k;
    timex tx{};  // modes == 0: read the settings, change nothing
    if (adjtimex(&tx) != -1) {
        k.tick = tx.tick;
        k.freq_ppm = static_cast<double>(tx.freq) / 65536.0;
    }
    return k;
}

// Sleeps for `span_ns` and returns the skew over that span. A quick fail-fast
// check only; see the rule at the top of this file.
inline double measure_skew_ppm(std::int64_t span_ns) {
    const ClockPair begin = read_clock_pair();
    timespec span{span_ns / 1'000'000'000LL, span_ns % 1'000'000'000LL};
    while (nanosleep(&span, &span) != 0) {
    }
    return skew_ppm(begin, read_clock_pair());
}

}  // namespace autopsy

// Preflight: do the kernel's two timebases agree? See common/clock_skew.hpp.
//
//   clockcheck [seconds]     default 40
//
// Measures the skew in every one-second window, because on the machine this
// was written for the clock's adjustment changed every ~4 s and a time-sync
// daemon stepped the clock every ~32 s. 40 s covers both cycles.
// Exit status 0 = every window was acceptable, 1 = at least one was not.

#include <time.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "clock_skew.hpp"

int main(int argc, char **argv) {
    const int seconds = argc > 1 ? std::atoi(argv[1]) : 40;
    if (seconds < 1) {
        std::fprintf(stderr, "usage: %s [seconds >= 1]\n", argv[0]);
        return 2;
    }

    std::printf("%4s %12s %8s %12s\n", "sec", "skew_ppm", "tick", "freq_ppm");
    const autopsy::ClockPair first = autopsy::read_clock_pair();
    autopsy::ClockPair prev = first;
    double worst = 0;
    int bad_windows = 0;

    for (int s = 1; s <= seconds; s++) {
        timespec one_second{1, 0};
        while (nanosleep(&one_second, &one_second) != 0) {
        }
        const autopsy::ClockPair now = autopsy::read_clock_pair();
        const double ppm = autopsy::skew_ppm(prev, now);
        const autopsy::KernelClockAdjustment k = autopsy::read_kernel_adjustment();
        const bool ok = autopsy::skew_acceptable(ppm);
        std::printf("%4d %+12.0f %8ld %+12.1f%s\n", s, ppm, k.tick, k.freq_ppm, ok ? "" : "   <-- too far");
        std::fflush(stdout);
        if (std::fabs(ppm) > std::fabs(worst)) worst = ppm;
        if (!ok) bad_windows++;
        prev = now;
    }

    const double overall = autopsy::skew_ppm(first, prev);
    std::printf("\noverall %+.0f ppm, worst one-second window %+.0f ppm, limit %.0f ppm\n", overall, worst,
                autopsy::kMaxClockSkewPpm);
    if (bad_windows == 0) {
        std::printf("OK: timestamps and scheduler accounting are comparable.\n");
        return 0;
    }
    std::printf("FAIL: %d of %d windows over the limit. Something is adjusting the clock's rate.\n"
                "      See docs/DESIGN.md section 2.1.\n",
                bad_windows, seconds);
    return 1;
}

// Does Windows take virtual CPUs away from this machine?
//
//   pausecheck [seconds, default 10]
//
// WSL2 is a virtual machine. When Windows needs a processor for itself it stops
// one of ours, and Linux cannot see that: the running thread simply makes no
// progress for a while. One thread per CPU reads the clock in a tight loop and
// looks for jumps. A jump while the thread was NOT switched out by Linux was
// caused below Linux: by Windows, or by a long interrupt.
//
// Exit status: 0 = quiet, 1 = pauses of 1 ms or more were seen.
#include <sched.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

namespace {

struct Seen {
    long pauses = 0;             // of 0.1 ms or more
    long long_pauses = 0;        // of 1 ms or more
    std::int64_t lost_ns = 0, worst_ns = 0;
};

std::int64_t now_ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return ts.tv_sec * 1'000'000'000LL + ts.tv_nsec;
}

long times_switched_out() {
    rusage u{};
    getrusage(RUSAGE_THREAD, &u);
    return u.ru_nvcsw + u.ru_nivcsw;
}

void watch(int cpu, std::int64_t until_ns, Seen &seen) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof set, &set) != 0) return;
    long switches = times_switched_out();
    for (std::int64_t last = now_ns(); last < until_ns;) {
        const std::int64_t now = now_ns();
        const std::int64_t gap = now - last;
        last = now;
        if (gap < 100'000) continue;
        const long s = times_switched_out();
        if (s == switches) {  // Linux did not do it
            seen.pauses++;
            seen.long_pauses += gap >= 1'000'000;
            seen.lost_ns += gap;
            seen.worst_ns = std::max(seen.worst_ns, gap);
        }
        switches = s;
        last = now_ns();
    }
}

}  // namespace

int main(int argc, char **argv) {
    const int seconds = argc > 1 ? std::atoi(argv[1]) : 10;
    if (seconds < 1 || seconds > 3600) {
        std::fprintf(stderr, "usage: %s [seconds 1..3600]\n", argv[0]);
        return 2;
    }
    const int cpus = static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN));
    std::vector<Seen> seen(static_cast<std::size_t>(cpus));
    std::vector<std::thread> threads;
    const std::int64_t until = now_ns() + seconds * 1'000'000'000LL;
    for (int c = 0; c < cpus; c++) threads.emplace_back(watch, c, until, std::ref(seen[static_cast<std::size_t>(c)]));
    for (std::thread &t : threads) t.join();

    Seen all;
    std::printf("%4s %12s %10s %12s %10s\n", "cpu", "over 0.1 ms", "over 1 ms", "time lost ms", "worst ms");
    for (int c = 0; c < cpus; c++) {
        const Seen &s = seen[static_cast<std::size_t>(c)];
        std::printf("%4d %12ld %10ld %12.1f %10.2f\n", c, s.pauses, s.long_pauses, static_cast<double>(s.lost_ns) / 1e6,
                    static_cast<double>(s.worst_ns) / 1e6);
        all.pauses += s.pauses;
        all.long_pauses += s.long_pauses;
        all.lost_ns += s.lost_ns;
        all.worst_ns = std::max(all.worst_ns, s.worst_ns);
    }
    std::printf("%4s %12ld %10ld %12.1f %10.2f   (%.2f%% of all CPU time)\n", "all", all.pauses, all.long_pauses,
                static_cast<double>(all.lost_ns) / 1e6, static_cast<double>(all.worst_ns) / 1e6,
                100.0 * static_cast<double>(all.lost_ns) / (1e9 * seconds * cpus));
    return all.long_pauses > 0 ? 1 : 0;
}

// Shift 1: a program whose scheduling you can predict on paper.
//
//   pattern solo    [core]   1 thread:  100 x (burn 10 ms of CPU, sleep 20 ms)
//   pattern contend [core]   2 threads on ONE core: each burns 2000 ms of CPU
//
// It reports, per thread, what the KERNEL's own accounting says happened:
// time on a CPU, time runnable (waiting for a CPU), and the remainder, blocked.
// No Autopsy code is involved. These numbers are the ground truth that
// Autopsy has to reproduce in Shift 4.

#include <pthread.h>
#include <sched.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <latch>
#include <string>
#include <thread>
#include <vector>

#include "clock_skew.hpp"

namespace {

constexpr std::int64_t kMs = 1'000'000;  // nanoseconds in a millisecond

// Wall time is taken from the RAW clock because that is the timebase the
// scheduler's own accounting uses. "blocked = wall - on_cpu - runnable" is only
// a valid subtraction when all three terms come from the same timebase.
constexpr clockid_t kWallClock = CLOCK_MONOTONIC_RAW;

struct Plan {
    const char *name;
    int threads;
    std::int64_t burn_ns;   // CPU time to consume per iteration
    std::int64_t sleep_ns;  // then sleep this long (0 = do not sleep)
    int iterations;
};

constexpr Plan kPlans[] = {
    {"solo", 1, 10 * kMs, 20 * kMs, 100},
    {"contend", 2, 2000 * kMs, 0, 1},
};

std::int64_t clock_ns(clockid_t id) {
    timespec ts{};
    clock_gettime(id, &ts);
    return ts.tv_sec * 1'000'000'000LL + ts.tv_nsec;
}

// Consume `amount` of CPU time, measured on this thread's own CPU-time clock.
// That clock only advances while the thread is actually running, so if the
// thread is kicked off the CPU half way, it still burns the full amount.
// (A loop that watched the wall clock instead would do less work under
// contention, and the prediction would no longer be possible.)
void burn_cpu(std::int64_t amount) {
    const std::int64_t target = clock_ns(CLOCK_THREAD_CPUTIME_ID) + amount;
    volatile std::uint64_t sink = 0;
    while (clock_ns(CLOCK_THREAD_CPUTIME_ID) < target)
        for (int i = 0; i < 2000; i++) sink = sink + i;
}

void sleep_for(std::int64_t amount) {
    timespec ts{amount / 1'000'000'000LL, amount % 1'000'000'000LL};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

// /proc/<pid>/task/<tid>/schedstat holds three numbers:
//   1. nanoseconds this thread has spent on a CPU
//   2. nanoseconds it has spent runnable, waiting on a run queue
//   3. how many times it has been given a CPU
struct SchedStat {
    std::int64_t on_cpu_ns = 0;
    std::int64_t runnable_ns = 0;
    std::int64_t times_scheduled = 0;
};

SchedStat read_schedstat(pid_t tid) {
    const std::string path = "/proc/self/task/" + std::to_string(tid) + "/schedstat";
    SchedStat s;
    FILE *f = std::fopen(path.c_str(), "r");
    if (!f || std::fscanf(f, "%ld %ld %ld", &s.on_cpu_ns, &s.runnable_ns, &s.times_scheduled) != 3) {
        std::fprintf(stderr, "cannot read %s\n", path.c_str());
        std::exit(1);
    }
    std::fclose(f);
    return s;
}

// The kernel updates a thread's on-CPU counter when the thread leaves the CPU
// (and at timer ticks), so reading it while the thread is still running gives
// a stale value. The fix is to read only once the thread is asleep. Its state
// letter is the first field after "(name)" in /proc/.../stat; 'S' = sleeping.
void wait_until_asleep(pid_t tid) {
    const std::string path = "/proc/self/task/" + std::to_string(tid) + "/stat";
    for (int attempt = 0; attempt < 20000; attempt++) {
        char buf[512] = {};
        if (FILE *f = std::fopen(path.c_str(), "r")) {
            const std::size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
            std::fclose(f);
            const char *close_paren = std::strrchr(buf, ')');
            if (n > 0 && close_paren && close_paren[1] == ' ' && close_paren[2] == 'S') return;
        }
        usleep(100);
    }
    std::fprintf(stderr, "thread %d never went to sleep\n", tid);
    std::exit(1);
}

struct Worker {
    std::thread thread;
    pid_t tid = 0;
    std::int64_t end_ns = 0;  // kWallClock when its work was finished
};

}  // namespace

int main(int argc, char **argv) {
    const Plan *plan = nullptr;
    for (const Plan &p : kPlans)
        if (argc > 1 && std::strcmp(argv[1], p.name) == 0) plan = &p;
    const int ncpu = static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN));
    const int core = argc > 2 ? std::atoi(argv[2]) : 2 % ncpu;
    if (!plan || core < 0 || core >= ncpu) {
        std::fprintf(stderr, "usage: %s solo|contend [core 0..%d]\n", argv[0], ncpu - 1);
        return 2;
    }

    // The sleeps below are timed by the adjusted clock, the accounting by the
    // raw one. If the two disagree the predictions cannot hold. This quick
    // check fails fast; the check that counts is the one over the whole run.
    if (const double ppm = autopsy::measure_skew_ppm(200'000'000); !autopsy::skew_acceptable(ppm)) {
        std::fprintf(stderr,
                     "refusing to run: the system clock is skewed %+.0f ppm against the raw clock.\n"
                     "Run build/clockcheck and see docs/DESIGN.md section 2.1.\n",
                     ppm);
        return 3;
    }

    // Keep the main thread off the workers' core, so that the bookkeeping
    // below never competes with them for CPU time.
    cpu_set_t main_set;
    sched_getaffinity(0, sizeof(main_set), &main_set);
    CPU_CLR(core, &main_set);
    if (CPU_COUNT(&main_set) > 0) sched_setaffinity(0, sizeof(main_set), &main_set);

    const int n = plan->threads;
    std::latch ready(n);     // workers -> main: "I am pinned and waiting"
    std::latch start(1);     // main -> workers: "go"
    std::latch finished(n);  // workers -> main: "my work is done"
    std::latch release(1);   // main -> workers: "you may exit"

    std::vector<Worker> workers(n);
    for (Worker &w : workers) {
        w.thread = std::thread([&w, &ready, &start, &finished, &release, plan, core] {
            cpu_set_t set;
            CPU_ZERO(&set);
            CPU_SET(core, &set);
            if (sched_setaffinity(0, sizeof(set), &set) != 0) {
                std::perror("sched_setaffinity");
                std::exit(1);
            }
            w.tid = static_cast<pid_t>(syscall(SYS_gettid));
            ready.count_down();
            start.wait();

            for (int i = 0; i < plan->iterations; i++) {
                burn_cpu(plan->burn_ns);
                if (plan->sleep_ns > 0) sleep_for(plan->sleep_ns);
            }

            w.end_ns = clock_ns(kWallClock);
            finished.count_down();
            release.wait();  // stay alive (asleep) so main can read our stats
        });
    }

    // Baseline: every worker is asleep on the start latch, counters are exact.
    ready.wait();
    std::vector<SchedStat> before(n), after(n);
    for (int i = 0; i < n; i++) {
        wait_until_asleep(workers[i].tid);
        before[i] = read_schedstat(workers[i].tid);
    }

    const autopsy::ClockPair run_begin = autopsy::read_clock_pair();
    static_assert(kWallClock == CLOCK_MONOTONIC_RAW, "start_ns below is taken from the raw clock");
    const std::int64_t start_ns = run_begin.raw_ns;
    start.count_down();

    // Final reading: every worker is asleep on the release latch.
    finished.wait();
    for (int i = 0; i < n; i++) {
        wait_until_asleep(workers[i].tid);
        after[i] = read_schedstat(workers[i].tid);
    }
    const double run_skew_ppm = autopsy::skew_ppm(run_begin, autopsy::read_clock_pair());
    const bool valid = autopsy::skew_acceptable(run_skew_ppm);

    std::printf("mode %s, core %d, pid %d, clock skew during run %+.0f ppm\n", plan->name, core, getpid(),
                run_skew_ppm);
    std::printf("%8s %10s %10s %12s %11s %10s\n", "tid", "wall_ms", "on_cpu_ms", "runnable_ms",
                "blocked_ms", "scheduled");
    for (int i = 0; i < n; i++) {
        const double wall = static_cast<double>(workers[i].end_ns - start_ns) / kMs;
        const double on_cpu = static_cast<double>(after[i].on_cpu_ns - before[i].on_cpu_ns) / kMs;
        const double runnable = static_cast<double>(after[i].runnable_ns - before[i].runnable_ns) / kMs;
        // The kernel does not count blocked time for us. It is what is left.
        // The two schedstat readings bracket slightly more than `wall`: after a
        // thread stamps end_ns it still has to run a few instructions to go to
        // sleep, and in contend mode it can be preempted there and wait up to
        // one timeslice (~1-3 ms) on the run queue. That time is counted in
        // runnable_ms but not in wall_ms, so blocked_ms can read a little
        // below zero. It is an error of the method, under 0.1% here.
        const double blocked = wall - on_cpu - runnable;
        std::printf("%8d %10.2f %10.2f %12.2f %11.2f %10ld\n", workers[i].tid, wall, on_cpu, runnable,
                    blocked, after[i].times_scheduled - before[i].times_scheduled);
    }

    release.count_down();
    for (Worker &w : workers) w.thread.join();

    if (!valid) {
        std::fprintf(stderr,
                     "INVALID: the clock's rate was adjusted by %+.0f ppm during the run (limit %.0f).\n"
                     "The sleeps were not the length asked for; do not use these numbers.\n",
                     run_skew_ppm, autopsy::kMaxClockSkewPpm);
        return 3;
    }
    return 0;
}

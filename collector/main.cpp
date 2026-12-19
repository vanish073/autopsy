// Autopsy's collector: start a program, record its scheduler events,
// and say where each thread's time went.
//
//   sudo build/autopsy [-n count] [-o file] [-b bytes] -- program [args...]
//   build/autopsy [-n count] -r file         (replay a recording; no root)
//
//   -n count   also print the first `count` events
//   -o file    save the recording
//   -b bytes   size of the kernel's ring buffer (a power of two, at least 4096)
//
// The target is started by the collector, after the probes are in place. A
// thread that was already running would have an unknown state until its first
// event.

#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "autopsy_bpf.skel.h"
#include "clock_skew.hpp"
#include "event_printer.hpp"
#include "pipeline.hpp"
#include "recording.hpp"
#include "thread_ledger.hpp"

namespace {

struct SkeletonDeleter {
    void operator()(autopsy_bpf *s) const { autopsy_bpf__destroy(s); }
};
struct RingDeleter {
    void operator()(ring_buffer *r) const { ring_buffer__free(r); }
};

// The target, held at the starting line until release() is called. If the
// collector fails first, the pipe closes and the child leaves without running.
class HeldChild {
public:
    explicit HeldChild(char **argv) {
        int fds[2];
        if (pipe2(fds, O_CLOEXEC) != 0) return;
        pid_ = fork();
        if (pid_ == 0) {
            close(fds[1]);
            char go = 0;
            if (read(fds[0], &go, 1) != 1) _exit(125);
            execvp(argv[0], argv);
            std::fprintf(stderr, "cannot run %s: %s\n", argv[0], std::strerror(errno));
            _exit(127);
        }
        close(fds[0]);
        go_fd_ = fds[1];
    }
    ~HeldChild() {
        if (go_fd_ >= 0) close(go_fd_);
        if (pid_ > 0) waitpid(pid_, nullptr, 0);
    }
    HeldChild(const HeldChild &) = delete;
    HeldChild &operator=(const HeldChild &) = delete;

    pid_t pid() const { return pid_; }

    bool release() {
        const bool ok = write(go_fd_, "g", 1) == 1;
        close(go_fd_);
        go_fd_ = -1;
        return ok;
    }

    // True once the child has ended; its exit status is then in status().
    bool finished() {
        if (pid_ > 0 && waitpid(pid_, &status_, WNOHANG) == pid_) pid_ = -1;
        return pid_ <= 0;
    }
    int status() const { return status_; }

private:
    pid_t pid_ = -1;
    int go_fd_ = -1;
    int status_ = 0;
};

// What the ring buffer callback needs.
struct Reader {
    autopsy::Pipeline<> &pipeline;
    const autopsy_bpf *skel;
    bool started = false;
    std::uint64_t malformed = 0;
};

// Called by libbpf for each record, on the reader thread.
int on_record(void *ctx, void *data, size_t size) {
    Reader &reader = *static_cast<Reader *>(ctx);
    if (size < sizeof(autopsy_event)) {
        reader.malformed++;
        return 0;
    }
    if (!reader.started) {
        // The probe stores the target's global id before it sends anything.
        reader.pipeline.set_target(reader.skel->bss->target_tgid);
        reader.started = true;
    }
    autopsy_event e;
    std::memcpy(&e, data, sizeof e);
    reader.pipeline.offer(e);
    return 0;
}

// How often the kernel skipped one of our probes because the same probe was
// already running on that CPU. Such an event leaves no other trace.
// Returns false if the kernel does not say.
bool count_skipped(const autopsy_bpf *skel, std::uint64_t &skipped) {
    skipped = 0;
    const bpf_program *program = nullptr;
    while ((program = bpf_object__next_program(skel->obj, const_cast<bpf_program *>(program)))) {
        bpf_prog_info info{};
        __u32 length = sizeof info;
        if (bpf_obj_get_info_by_fd(bpf_program__fd(program), &info, &length) != 0) return false;
        skipped += info.recursion_misses;
    }
    return true;
}

int usage(const char *self) {
    std::fprintf(stderr,
                 "usage: sudo %s [-n count] [-o file] [-b bytes] -- program [args...]\n"
                 "       %s [-n count] -r file\n",
                 self, self);
    return 2;
}

// Runs the target under the probes. Returns false if nothing usable came out;
// the reason has then been printed.
bool record(char **command, std::uint32_t ring_bytes, autopsy::Pipeline<> &pipeline,
            autopsy::Recording &recording) {
    HeldChild child(command);
    if (child.pid() < 0) {
        std::perror("cannot start the target");
        return false;
    }
    // Ctrl-C reaches the target too. Let it end, then report what was recorded.
    std::signal(SIGINT, SIG_IGN);
    std::signal(SIGPIPE, SIG_IGN);

    std::unique_ptr<autopsy_bpf, SkeletonDeleter> skel(autopsy_bpf__open());
    struct stat ns{};
    if (!skel || stat("/proc/self/ns/pid", &ns) != 0) {
        std::perror("setup failed");
        return false;
    }
    skel->rodata->wanted_tgid = static_cast<__u32>(child.pid());
    skel->rodata->pidns_dev = ns.st_dev;
    skel->rodata->pidns_ino = ns.st_ino;
    if (ring_bytes > 0) bpf_map__set_max_entries(skel->maps.events, ring_bytes);

    if (const int err = autopsy_bpf__load(skel.get()); err) {
        const char *hint = err == -EPERM    ? " (are you root?)"
                           : err == -EACCES ? " (rejected by the verifier, see the log above)"
                                            : "";
        std::fprintf(stderr, "load failed: %s%s\n", std::strerror(-err), hint);
        return false;
    }
    if (const int err = autopsy_bpf__attach(skel.get()); err) {
        std::fprintf(stderr, "attach failed: %s\n", std::strerror(-err));
        return false;
    }

    Reader reader{pipeline, skel.get()};
    std::unique_ptr<ring_buffer, RingDeleter> ring(
        ring_buffer__new(bpf_map__fd(skel->maps.events), on_record, &reader, nullptr));
    if (!ring) {
        std::perror("ring buffer");
        return false;
    }

    pipeline.start();
    const autopsy::ClockPair begin = autopsy::read_clock_pair();
    if (!child.release()) {
        std::perror("cannot release the target");
        return false;
    }
    while (!child.finished()) {
        if (const int n = ring_buffer__poll(ring.get(), 100); n < 0 && n != -EINTR) {
            std::fprintf(stderr, "ring buffer: %s\n", std::strerror(-n));
            return false;
        }
    }
    recording.skew_ppm = autopsy::skew_ppm(begin, autopsy::read_clock_pair());
    // The parent can be told "it ended" just before the last thread's final
    // switch, so give that a moment, then stop the probes and empty the buffer.
    usleep(50'000);
    autopsy_bpf__detach(skel.get());
    ring_buffer__consume(ring.get());
    pipeline.stop();

    recording.target_tgid = skel->bss->target_tgid;
    recording.lost_in_kernel = skel->bss->dropped + reader.malformed;
    recording.lost_in_queue = pipeline.lost();
    if (!count_skipped(skel.get(), recording.probes_skipped)) {
        std::perror("cannot ask the kernel about skipped probes");
        return false;
    }
    if (recording.target_tgid == 0) {
        std::fprintf(stderr, "the target never started; nothing was recorded\n");
        return false;
    }

    if (child.status() != 0)
        std::printf("note: the target did not exit cleanly (status 0x%x)\n", child.status());
    return true;
}

double ms(std::uint64_t ns) { return static_cast<double>(ns) / 1e6; }

// Autopsy's number against the kernel's, with a limit of 1%.
//
// The kernel has one known bias (bugs.md, B19): after a wakeup it counts the
// wait for a CPU as CPU time. `bias_ns` is how much of that there can be. A
// difference is accepted as "explained" only in that direction and only up to
// that amount. Returns false if the difference is neither small nor explained.
bool compare(const char *what, std::uint64_t ours, std::uint64_t kernel, double bias_ns) {
    constexpr double kLimit = 0.01;
    const double diff = static_cast<double>(ours) - static_cast<double>(kernel);
    const double slack = kLimit * static_cast<double>(kernel);
    const bool small = std::fabs(diff) <= slack;
    const double low = std::fmin(0.0, bias_ns) - slack, high = std::fmax(0.0, bias_ns) + slack;
    const bool explained = diff >= low && diff <= high;
    std::printf("   %-12s %10.3f %10.3f %+9.3f  %s\n", what, ms(ours), ms(kernel), diff / 1e6,
                small ? "ok" : explained ? "ok, kernel's known bias (B19)" : "OVER 1%");
    return small || explained;
}

// Prints the result. Returns the process exit status: 0 = trustworthy,
// 3 = the recording cannot be trusted, 4 = it disagrees with the kernel.
int report(const autopsy::Recording &recording, const autopsy::Analysis &analysis) {
    const autopsy::ThreadLedgers &ledgers = analysis.ledgers();
    if (!analysis.first_events().empty()) {
        autopsy::EventPrinter printer(stdout, recording.target_tgid);
        printer.header();
        for (const autopsy_event &e : analysis.first_events()) printer.print(e);
    }

    std::printf("\nWhere each thread's time went (ms):\n");
    std::printf("%8s %-15s %10s %10s %10s %10s %8s %7s\n", "thread", "name", "lifetime", "on_cpu", "runnable",
                "blocked", "unknown", "turns");
    long unfinished = 0, unbalanced = 0;
    for (const autopsy::ThreadLedger &t : ledgers.threads()) {
        std::printf("%8u %-15s %10.3f %10.3f %10.3f %10.3f %8.3f %7llu%s\n", t.inner_tid, t.name.c_str(),
                    ms(t.lifetime_ns()), ms(t.on_cpu_ns), ms(t.runnable_ns), ms(t.blocked_ns), ms(t.unknown_ns),
                    static_cast<unsigned long long>(t.turns), t.impossible ? "  INCONSISTENT" : "");
        unfinished += !t.gone();
        unbalanced += t.accounted_ns() != t.lifetime_ns();
    }

    // The main thread is left out: the kernel's totals for it include the time
    // before the program started.
    bool agrees = true, compared = false;
    for (const autopsy::ThreadLedger &t : ledgers.threads()) {
        if (!t.from_birth || !t.gone()) continue;
        if (!compared)
            std::printf("\nChecked against the kernel's own totals (ms):\n   %-12s %10s %10s %9s\n", "",
                        "autopsy", "kernel", "diff");
        compared = true;
        std::printf("thread %u\n", t.inner_tid);
        const auto bias = static_cast<double>(t.after_wakeup_ns);
        agrees &= compare("on_cpu", t.on_cpu_ns, t.kernel_on_cpu_ns, -bias);
        agrees &= compare("runnable", t.runnable_ns, t.kernel_runnable_ns, bias);
        // The bias only moves time between the two, so their sum has no excuse.
        agrees &= compare("both", t.on_cpu_ns + t.runnable_ns, t.kernel_on_cpu_ns + t.kernel_runnable_ns, 0);
        const bool same_turns = t.turns == t.kernel_turns;
        std::printf("   %-12s %10llu %10llu %9s  %s\n", "turns", static_cast<unsigned long long>(t.turns),
                    static_cast<unsigned long long>(t.kernel_turns), "", same_turns ? "ok" : "DIFFERENT");
        agrees &= same_turns;
    }

    const autopsy::ReorderWindow &order = analysis.reorder();
    const auto n = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    std::printf("\nHealth of this recording (all but the first line should be 0):\n");
    std::printf("   %-34s %llu\n", "events received", n(analysis.events()));
    std::printf("   %-34s %llu\n", "lost: kernel buffer full", n(recording.lost_in_kernel));
    std::printf("   %-34s %llu\n", "lost: collector queue full", n(recording.lost_in_queue));
    std::printf("   %-34s %llu\n", "lost: probe skipped by the kernel", n(recording.probes_skipped));
    std::printf("   %-34s %llu\n", "arrived too late to sort", n(order.late()));
    std::printf("   %-34s %llu\n", "impossible for the thread's state", n(ledgers.impossible()));
    std::printf("   %-34s %llu\n", "about other programs", n(analysis.foreign()));
    std::printf("   %-34s %ld\n", "threads whose end was not seen", unfinished);
    std::printf("(%llu arrived out of order and were sorted, at most %.1f us apart; clock skew %+.0f ppm)\n",
                n(order.out_of_order() - order.late()), static_cast<double>(order.worst_ns()) / 1e3,
                recording.skew_ppm);

    if (recording.lost_anything()) {
        std::printf("INCOMPLETE: events were lost. Do not use these numbers.\n");
        return 3;
    }
    if (order.late() > 0 || ledgers.impossible() > 0 || analysis.foreign() > 0 || unfinished > 0 ||
        unbalanced > 0 || ledgers.threads().empty() || !autopsy::skew_acceptable(recording.skew_ppm)) {
        std::printf("INVALID: do not use these numbers.\n");
        return 3;
    }
    if (!agrees) {
        std::printf("DISAGREES with the kernel by more than the limit; see above.\n");
        return 4;
    }
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    long events_to_print = 0;
    long ring_bytes = 0;  // 0 = the size compiled into the probes
    std::string save_to, replay_from;
    int opt;
    while ((opt = getopt(argc, argv, "+n:o:r:b:")) != -1) {
        if (opt == 'o') {
            save_to = optarg;
        } else if (opt == 'r') {
            replay_from = optarg;
        } else if (opt == 'n' || opt == 'b') {
            char *end = nullptr;
            const long value = std::strtol(optarg, &end, 10);
            if (*optarg == '\0' || *end != '\0' || value < 0) return usage(argv[0]);
            (opt == 'n' ? events_to_print : ring_bytes) = value;
            if (opt == 'b' && (value < 4096 || value > (1L << 30) || (value & (value - 1)) != 0))
                return usage(argv[0]);
        } else {
            return usage(argv[0]);
        }
    }
    const bool has_command = optind < argc;
    if (has_command == !replay_from.empty() || (!replay_from.empty() && !save_to.empty())) return usage(argv[0]);

    const auto keep_first = static_cast<std::size_t>(events_to_print);
    autopsy::Recording recording;
    if (!has_command) {
        if (const std::string problem = autopsy::load_recording(replay_from, recording); !problem.empty()) {
            std::fprintf(stderr, "%s\n", problem.c_str());
            return 1;
        }
        autopsy::Analysis analysis(recording.target_tgid, keep_first);
        for (const autopsy_event &e : recording.events) analysis.add(e);
        analysis.finish();
        return report(recording, analysis);
    }

    // The queue inside is several megabytes: too big for the stack.
    const auto pipeline =
        std::make_unique<autopsy::Pipeline<>>(keep_first, save_to.empty() ? nullptr : &recording.events);
    if (!record(argv + optind, static_cast<std::uint32_t>(ring_bytes), *pipeline, recording)) return 1;
    if (!save_to.empty()) {
        if (const std::string problem = autopsy::save_recording(save_to, recording); !problem.empty()) {
            std::fprintf(stderr, "%s\n", problem.c_str());
            return 1;
        }
    }
    if (!pipeline->analysis()) {
        std::printf("INCOMPLETE: no event arrived (%llu lost).\n",
                    static_cast<unsigned long long>(recording.lost_in_kernel));
        return 3;
    }
    return report(recording, *pipeline->analysis());
}

// Autopsy's collector. Shift 2: start a program, record its scheduler events,
// print them.
//
//   sudo build/autopsy [-n lines] -- program [args...]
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
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "autopsy_bpf.skel.h"
#include "clock_skew.hpp"
#include "event_printer.hpp"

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

// Called by libbpf for each record. Only stores it: printing while the target
// runs would compete with it for CPU time.
int store_event(void *ctx, void *data, size_t size) {
    if (size < sizeof(autopsy_event)) return 0;
    autopsy_event e;
    std::memcpy(&e, data, sizeof e);
    static_cast<std::vector<autopsy_event> *>(ctx)->push_back(e);
    return 0;
}

int usage(const char *self) {
    std::fprintf(stderr, "usage: sudo %s [-n lines] -- program [args...]\n", self);
    return 2;
}

}  // namespace

int main(int argc, char **argv) {
    long max_events = -1;  // print everything
    int opt;
    while ((opt = getopt(argc, argv, "+n:")) != -1) {
        if (opt != 'n') return usage(argv[0]);
        char *end = nullptr;
        max_events = std::strtol(optarg, &end, 10);
        if (*optarg == '\0' || *end != '\0' || max_events < 0) return usage(argv[0]);
    }
    if (optind >= argc) return usage(argv[0]);

    HeldChild child(argv + optind);
    if (child.pid() < 0) {
        std::perror("cannot start the target");
        return 1;
    }
    // Ctrl-C reaches the target too. Let it end, then print what was recorded.
    std::signal(SIGINT, SIG_IGN);
    std::signal(SIGPIPE, SIG_IGN);

    std::unique_ptr<autopsy_bpf, SkeletonDeleter> skel(autopsy_bpf__open());
    struct stat ns{};
    if (!skel || stat("/proc/self/ns/pid", &ns) != 0) {
        std::perror("setup failed");
        return 1;
    }
    skel->rodata->wanted_tgid = static_cast<__u32>(child.pid());
    skel->rodata->pidns_dev = ns.st_dev;
    skel->rodata->pidns_ino = ns.st_ino;

    if (const int err = autopsy_bpf__load(skel.get()); err) {
        const char *hint = err == -EPERM    ? " (are you root?)"
                           : err == -EACCES ? " (rejected by the verifier, see the log above)"
                                            : "";
        std::fprintf(stderr, "load failed: %s%s\n", std::strerror(-err), hint);
        return 1;
    }
    if (const int err = autopsy_bpf__attach(skel.get()); err) {
        std::fprintf(stderr, "attach failed: %s\n", std::strerror(-err));
        return 1;
    }

    std::vector<autopsy_event> events;
    events.reserve(100'000);
    std::unique_ptr<ring_buffer, RingDeleter> ring(
        ring_buffer__new(bpf_map__fd(skel->maps.events), store_event, &events, nullptr));
    if (!ring) {
        std::perror("ring buffer");
        return 1;
    }

    const autopsy::ClockPair begin = autopsy::read_clock_pair();
    if (!child.release()) {
        std::perror("cannot release the target");
        return 1;
    }
    while (!child.finished()) {
        if (const int n = ring_buffer__poll(ring.get(), 100); n < 0 && n != -EINTR) {
            std::fprintf(stderr, "ring buffer: %s\n", std::strerror(-n));
            return 1;
        }
    }
    const double skew = autopsy::skew_ppm(begin, autopsy::read_clock_pair());
    // The parent can be told "it ended" just before the last thread's final
    // switch, so give that a moment, then stop the probes and empty the buffer.
    usleep(50'000);
    autopsy_bpf__detach(skel.get());
    ring_buffer__consume(ring.get());

    const __u32 target = skel->bss->target_tgid;
    const __u64 dropped = skel->bss->dropped;
    if (target == 0) {
        std::fprintf(stderr, "the target never started; nothing was recorded\n");
        return 1;
    }

    autopsy::EventPrinter printer(stdout, target);
    long foreign = 0;
    if (max_events != 0) printer.header();
    for (std::size_t i = 0; i < events.size(); i++) {
        if (max_events < 0 || static_cast<long>(i) < max_events) printer.print(events[i]);
        foreign += !printer.ours(events[i].task) &&
                   !(events[i].type == EV_SWITCH && printer.ours(events[i].other));
    }

    std::printf("\nevents recorded: %zu   dropped: %llu   not about our program: %ld   clock skew: %+.0f ppm\n",
                events.size(), static_cast<unsigned long long>(dropped), foreign, skew);
    if (dropped > 0 || foreign > 0 || !autopsy::skew_acceptable(skew)) {
        std::printf("INVALID: do not use this recording.\n");
        return 3;
    }
    if (child.status() != 0) std::printf("note: the target did not exit cleanly (status 0x%x)\n", child.status());
    return 0;
}

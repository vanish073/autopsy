// Autopsy's collector: start a program, record its scheduler events,
// and say where each thread's time went.
//
//   sudo build/autopsy [options] [-o file] [-b bytes] -- program [args...]
//   build/autopsy [options] -r file          (replay a recording; no root)
//
//   -t ms      a request is slow if it took at least this long (default 10)
//   -c file    write the slow requests as a table (CSV)
//   -l file    write who is blamed for each wait in them (CSV)
//   -p file    write them as a trace for the Perfetto UI (ui.perfetto.dev)
//   -n count   also print the first `count` events
//   -a         with requests: print the table of all threads too
//   -o file    save the recording
//   -m file    the program with the request markers, if `program` only starts it
//              (for example taskset or systemd-run)
//   -b bytes   size of the kernel's ring buffer (a power of two, at least 4096)
//
// If the program has functions called request_start(id) and request_end(id),
// Autopsy reports on its slow requests. Otherwise it reports on its threads.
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

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "autopsy_bpf.skel.h"
#include "clock_skew.hpp"
#include "pipeline.hpp"
#include "recording.hpp"
#include "report.hpp"
#include "trace.hpp"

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
                 "usage: sudo %s [options] [-o file] [-b bytes] [-m file] -- program [args...]\n"
                 "       %s [options] -r file\n"
                 "options: [-t slow_ms] [-c csv_file] [-l csv_file] [-p trace_file] [-n events] [-a]\n",
                 self, self);
    return 2;
}

// The file execvp() will run for `name`. Empty if there is none.
std::string find_program(const std::string &name) {
    if (name.find('/') != std::string::npos) return name;
    const char *path = std::getenv("PATH");
    std::string dirs = path ? path : "/usr/bin:/bin";
    for (std::size_t at = 0; at <= dirs.size();) {
        const std::size_t end = std::min(dirs.find(':', at), dirs.size());
        const std::string file = (end == at ? "." : dirs.substr(at, end - at)) + "/" + name;
        if (access(file.c_str(), X_OK) == 0) return file;
        at = end + 1;
    }
    return "";
}

int silent(libbpf_print_level, const char *, va_list) { return 0; }

struct LinkDeleter {
    void operator()(bpf_link *l) const { bpf_link__destroy(l); }
};
using Link = std::unique_ptr<bpf_link, LinkDeleter>;

// Attaches the request probes to the target's program file. Both or neither:
// with only one of them no request could ever be complete. Returns an empty
// string on success, or why it did not work.
std::string attach_request_probes(const autopsy_bpf *skel, const std::string &file, Link (&links)[2]) {
    struct {
        const bpf_program *program;
        const char *function;
    } const probes[2] = {{skel->progs.on_request_start, "request_start"},
                         {skel->progs.on_request_end, "request_end"}};
    // A program without these functions is normal, so keep libbpf quiet.
    const libbpf_print_fn_t print = libbpf_set_print(silent);
    std::string problem;
    for (int i = 0; i < 2 && problem.empty(); i++) {
        LIBBPF_OPTS(bpf_uprobe_opts, options, .func_name = probes[i].function);
        links[i].reset(bpf_program__attach_uprobe_opts(probes[i].program, -1, file.c_str(), 0, &options));
        if (!links[i])
            problem = errno == ENOENT ? "it has no function " + std::string(probes[i].function)
                                      : std::string(probes[i].function) + ": " + std::strerror(errno);
    }
    libbpf_set_print(print);
    if (!problem.empty()) links[0].reset();
    return problem;
}

// Runs the target under the probes. Returns false if nothing usable came out;
// the reason has then been printed.
// With `need_requests`, a target without request markers is an error.
bool record(char **command, const std::string &markers_in, std::uint32_t ring_bytes, bool need_requests, autopsy::Pipeline<> &pipeline,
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
    skel->rodata->wake_at_bytes = bpf_map__max_entries(skel->maps.events) / 4;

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

    Link request_links[2];
    const std::string marked = markers_in.empty() ? find_program(command[0]) : markers_in;
    if (const std::string problem = attach_request_probes(skel.get(), marked, request_links);
        !problem.empty()) {
        std::fprintf(stderr, "%s: no request markers (%s)%s\n", marked.c_str(), problem.c_str(),
                     need_requests ? "" : "; reporting on threads only");
        if (need_requests) return false;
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
        // Sleeps for 20 ms, or until the probes call because the buffer fills
        // up, and then takes everything there is.
        int n = ring_buffer__poll(ring.get(), 20);
        if (n >= 0) n = ring_buffer__consume(ring.get());
        if (n < 0 && n != -EINTR) {
            std::fprintf(stderr, "ring buffer: %s\n", std::strerror(-n));
            return false;
        }
    }
    recording.skew_ppm = autopsy::skew_ppm(begin, autopsy::read_clock_pair());
    // The parent can be told "it ended" just before the last thread's final
    // switch, so give that a moment, then stop the probes and empty the buffer.
    usleep(50'000);
    autopsy_bpf__detach(skel.get());
    for (Link &link : request_links) link.reset();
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

}  // namespace

int main(int argc, char **argv) {
    long events_to_print = 0;
    long ring_bytes = 0;  // 0 = the size compiled into the probes
    double slow_ms = 10;
    bool slow_given = false, all_threads = false;
    std::string save_to, replay_from, csv_to, blame_to, trace_to, markers_in;
    int opt;
    while ((opt = getopt(argc, argv, "+n:o:r:b:t:c:l:p:m:a")) != -1) {
        char *end = nullptr;
        switch (opt) {
        case 'o': save_to = optarg; break;
        case 'r': replay_from = optarg; break;
        case 'c': csv_to = optarg; break;
        case 'l': blame_to = optarg; break;
        case 'p': trace_to = optarg; break;
        case 'm': markers_in = optarg; break;
        case 'a': all_threads = true; break;
        case 'n':
            events_to_print = std::strtol(optarg, &end, 10);
            if (*optarg == '\0' || *end != '\0' || events_to_print < 0) return usage(argv[0]);
            break;
        case 'b':
            ring_bytes = std::strtol(optarg, &end, 10);
            if (*optarg == '\0' || *end != '\0' || ring_bytes < 4096 || ring_bytes > (1L << 30) ||
                (ring_bytes & (ring_bytes - 1)) != 0)
                return usage(argv[0]);
            break;
        case 't':
            slow_ms = std::strtod(optarg, &end);
            slow_given = true;
            if (*optarg == '\0' || *end != '\0' || !(slow_ms >= 0 && slow_ms <= 1e9)) return usage(argv[0]);
            break;
        default: return usage(argv[0]);
        }
    }
    const bool has_command = optind < argc;
    if (has_command == !replay_from.empty() || (!replay_from.empty() && !save_to.empty())) return usage(argv[0]);

    const auto keep_first = static_cast<std::size_t>(events_to_print);
    const auto slow_ns = static_cast<std::uint64_t>(slow_ms * 1e6);
    // Both a live run and a replay end here.
    const auto finish = [&](const autopsy::Recording &recording, const autopsy::Analysis &analysis) {
        const int status = autopsy::report(recording, analysis, slow_ms, all_threads);
        std::string problem;
        if (!csv_to.empty()) problem = autopsy::write_requests(csv_to, analysis.ledgers());
        if (problem.empty() && !blame_to.empty()) problem = autopsy::write_blame(blame_to, analysis.ledgers());
        if (problem.empty() && !trace_to.empty()) {
            // What to call it in the trace: the program with the markers.
            std::string program = !markers_in.empty() ? markers_in : has_command ? argv[optind] : replay_from;
            program = program.substr(program.find_last_of('/') + 1);
            problem = autopsy::write_trace(trace_to, program, analysis.ledgers());
        }
        if (!problem.empty()) std::fprintf(stderr, "%s\n", problem.c_str());
        return problem.empty() ? status : 1;
    };
    autopsy::Recording recording;
    if (!has_command) {
        if (const std::string problem = autopsy::load_recording(replay_from, recording); !problem.empty()) {
            std::fprintf(stderr, "%s\n", problem.c_str());
            return 1;
        }
        autopsy::Analysis analysis(recording.target_tgid, keep_first, slow_ns);
        for (const autopsy_event &e : recording.events) analysis.add(e);
        analysis.finish();
        return finish(recording, analysis);
    }

    // The queue inside is several megabytes: too big for the stack.
    const auto pipeline =
        std::make_unique<autopsy::Pipeline<>>(keep_first, slow_ns, save_to.empty() ? nullptr : &recording.events);
    if (!record(argv + optind, markers_in, static_cast<std::uint32_t>(ring_bytes), slow_given || !markers_in.empty(), *pipeline, recording)) return 1;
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
    return finish(recording, *pipeline->analysis());
}

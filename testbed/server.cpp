// The testbed server: one thread per connection, and that thread handles each
// of the connection's requests from start to finish.
//
//   server [--port N] [--work-us N] [--inject sleep=50ms@1%] [--truth FILE] [--until-idle]
//
//   --work-us     CPU time every request burns (default 200)
//   --truth       write one line per request: what really happened
//   --until-idle  exit once every client has disconnected
//
// The truth is measured by the server itself and is what Autopsy is judged
// against. It records the delay that happened, not the delay that was asked
// for: a 50 ms sleep takes a little longer than 50 ms (bugs.md, B11).

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/signalfd.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "clock_skew.hpp"
#include "faults/inject.hpp"
#include "protocol.hpp"

// The two places where Autopsy attaches its request probes. They do nothing.
//   extern "C"  keeps the name in the program exactly as written here
//   noipa       the compiler may not inline, copy, or see through them
extern "C" {
[[gnu::noipa, gnu::used]] void request_start(std::uint64_t id) { asm volatile("" : : "r"(id)); }
[[gnu::noipa, gnu::used]] void request_end(std::uint64_t id) { asm volatile("" : : "r"(id)); }
}

namespace {

using autopsy::clock_now_ns;

struct Truth {
    std::uint64_t id;
    std::int64_t start_ns, end_ns;  // CLOCK_MONOTONIC, the clock of Autopsy's events
    std::int64_t cpu_ns;            // CPU time this thread used in between
    std::int64_t injected_ns;       // how long the injected fault really took, or 0
};

struct Options {
    std::uint16_t port = testbed::kDefaultPort;
    std::int64_t work_ns = 200'000;
    std::optional<testbed::Fault> fault;
    std::string truth_path;
    bool until_idle = false;
};

struct Connection {
    int fd = -1;
    pid_t tid = 0;
    std::vector<Truth> truth;  // written only by its own thread
    std::thread thread;
};

void burn_cpu(std::int64_t amount_ns) {
    const std::int64_t target = clock_now_ns(CLOCK_THREAD_CPUTIME_ID) + amount_ns;
    volatile std::uint64_t sink = 0;
    while (clock_now_ns(CLOCK_THREAD_CPUTIME_ID) < target)
        for (int i = 0; i < 200; i++) sink = sink + i;
}

// Returns how long the fault really took.
std::int64_t suffer(const testbed::Fault &fault) {
    const std::int64_t begin = clock_now_ns(CLOCK_MONOTONIC);
    timespec left{fault.amount_ns / 1'000'000'000, fault.amount_ns % 1'000'000'000};
    while (nanosleep(&left, &left) != 0 && errno == EINTR) {
    }
    return clock_now_ns(CLOCK_MONOTONIC) - begin;
}

void serve(Connection &c, const Options &options, std::atomic<int> &open_connections, int wake_fd) {
    c.tid = static_cast<pid_t>(syscall(SYS_gettid));
    testbed::Message m{};
    while (testbed::receive_message(c.fd, m)) {
        request_start(m.id);
        Truth t{m.id, clock_now_ns(CLOCK_MONOTONIC), 0, 0, 0};
        const std::int64_t cpu_begin = clock_now_ns(CLOCK_THREAD_CPUTIME_ID);

        burn_cpu(options.work_ns);
        if (options.fault && options.fault->hits(m.id)) t.injected_ns = suffer(*options.fault);
        const bool sent = testbed::send_message(c.fd, m);

        t.cpu_ns = clock_now_ns(CLOCK_THREAD_CPUTIME_ID) - cpu_begin;
        t.end_ns = clock_now_ns(CLOCK_MONOTONIC);
        request_end(m.id);
        c.truth.push_back(t);
        if (!sent) break;
    }
    if (open_connections.fetch_sub(1) == 1) {
        const char last = 1;
        if (write(wake_fd, &last, 1) != 1) std::perror("wake main thread");
    }
}

bool write_truth(const std::string &path, const std::vector<std::unique_ptr<Connection>> &connections) {
    std::FILE *f = std::fopen(path.c_str(), "w");
    if (!f) return false;
    std::fputs("id,tid,start_ns,end_ns,cpu_ns,injected_ns\n", f);
    for (const auto &c : connections)
        for (const Truth &t : c->truth)
            std::fprintf(f, "%llu,%d,%lld,%lld,%lld,%lld\n", static_cast<unsigned long long>(t.id), c->tid,
                         static_cast<long long>(t.start_ns), static_cast<long long>(t.end_ns),
                         static_cast<long long>(t.cpu_ns), static_cast<long long>(t.injected_ns));
    const bool ok = !std::ferror(f);
    return std::fclose(f) == 0 && ok;
}

bool parse_number(const char *text, long low, long high, long &out) {
    char *end = nullptr;
    errno = 0;
    out = std::strtol(text, &end, 10);
    return errno == 0 && *text != '\0' && *end == '\0' && out >= low && out <= high;
}

bool parse_options(int argc, char **argv, Options &o) {
    for (int i = 1; i < argc; i++) {
        const std::string name = argv[i];
        if (name == "--until-idle") {
            o.until_idle = true;
            continue;
        }
        if (i + 1 >= argc) return false;
        const char *value = argv[++i];
        long number = 0;
        if (name == "--port") {
            if (!parse_number(value, 1, 65535, number)) return false;
            o.port = static_cast<std::uint16_t>(number);
        } else if (name == "--work-us") {
            if (!parse_number(value, 0, 1'000'000, number)) return false;
            o.work_ns = number * 1000;
        } else if (name == "--truth") {
            o.truth_path = value;
        } else if (name == "--inject") {
            o.fault = testbed::parse_fault(value);
            if (!o.fault || o.fault->kind != "sleep") return false;
        } else {
            return false;
        }
    }
    return true;
}

int fail(const char *what) {
    std::perror(what);
    return 1;
}

}  // namespace

int main(int argc, char **argv) {
    Options options;
    if (!parse_options(argc, argv, options)) {
        std::fprintf(stderr,
                     "usage: %s [--port N] [--work-us N] [--inject sleep=50ms@1%%] [--truth FILE] [--until-idle]\n",
                     argv[0]);
        return 2;
    }

    // Take SIGINT and SIGTERM as something to read, not as an interruption.
    // Blocked before any thread starts, so every thread inherits it.
    sigset_t stop_signals;
    sigemptyset(&stop_signals);
    sigaddset(&stop_signals, SIGINT);
    sigaddset(&stop_signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &stop_signals, nullptr);
    const int signal_fd = signalfd(-1, &stop_signals, SFD_CLOEXEC);
    int idle_pipe[2];
    if (signal_fd < 0 || pipe(idle_pipe) != 0) return fail("setup");

    const int listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    const int on = 1;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(options.port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // this machine only
    if (listener < 0 || setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on) != 0 ||
        bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof address) != 0 || listen(listener, 256) != 0)
        return fail("listen");
    std::printf("server: listening on 127.0.0.1:%d\n", options.port);
    std::fflush(stdout);

    std::vector<std::unique_ptr<Connection>> connections;
    std::atomic<int> open_connections{0};
    const autopsy::ClockPair begin = autopsy::read_clock_pair();
    for (;;) {
        pollfd fds[] = {{listener, POLLIN, 0}, {signal_fd, POLLIN, 0}, {idle_pipe[0], POLLIN, 0}};
        if (poll(fds, 3, -1) < 0) {
            if (errno == EINTR) continue;
            return fail("poll");
        }
        if (fds[1].revents) break;
        if (fds[0].revents & POLLIN) {
            const int fd = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
            if (fd < 0) {
                std::perror("accept");
                continue;
            }
            // Send small replies at once instead of waiting to fill a packet.
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
            connections.push_back(std::make_unique<Connection>());
            Connection &c = *connections.back();
            c.fd = fd;
            open_connections++;
            c.thread = std::thread([&c, &options, &open_connections, wake = idle_pipe[1]] {
                serve(c, options, open_connections, wake);
            });
            continue;  // look for more connections before deciding to leave
        }
        if (fds[2].revents & POLLIN) {
            char ignored;
            if (read(idle_pipe[0], &ignored, 1) != 1) return fail("idle pipe");
            if (options.until_idle && open_connections == 0) break;
        }
    }

    for (const auto &c : connections) shutdown(c->fd, SHUT_RD);  // ends recv() in threads still waiting
    for (const auto &c : connections) c->thread.join();
    const double skew = autopsy::skew_ppm(begin, autopsy::read_clock_pair());
    std::size_t requests = 0, hit = 0;
    for (const auto &c : connections) {
        close(c->fd);
        requests += c->truth.size();
        for (const Truth &t : c->truth) hit += t.injected_ns > 0;
    }
    std::printf("server: %zu requests on %zu connections, %zu with an injected fault, clock skew %+.0f ppm\n",
                requests, connections.size(), hit, skew);
    if (!options.truth_path.empty() && !write_truth(options.truth_path, connections)) return fail("truth file");
    if (!autopsy::skew_acceptable(skew)) {
        std::fprintf(stderr, "INVALID: the clock was adjusted too much during this run.\n");
        return 3;
    }
    return 0;
}

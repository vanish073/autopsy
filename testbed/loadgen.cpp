// The load generator. It sends requests on a fixed timetable and measures how
// long each one took.
//
//   loadgen [--port N] [--rate N] [--seconds N] [--connections N] [--out FILE]
//
// The timetable is decided in advance ("open loop"): request i is due at
// start + i / rate, however slow the server is. Latency is counted from when
// the request was DUE, not from when it was sent. A generator that waits for a
// slow reply and then starts its clock again leaves out exactly the requests
// that were stuck behind the slow one ("coordinated omission").

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "clock_skew.hpp"
#include "protocol.hpp"

namespace {

using autopsy::clock_now_ns;

struct Options {
    long port = testbed::kDefaultPort, rate = 500, seconds = 10, connections = 32;
    std::string out;
};

struct Result {
    std::int64_t due_ns = 0, sent_ns = 0, done_ns = 0;  // done_ns 0 = no valid reply
};

void sleep_until(std::int64_t when_ns) {
    const timespec ts{when_ns / 1'000'000'000, when_ns % 1'000'000'000};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
    }
}

int connect_to(long port) {
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int on = 1;
    if (connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof address) != 0 ||
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

double ms(std::int64_t ns) { return static_cast<double>(ns) / 1e6; }

// The value that a fraction `q` of the sorted numbers do not exceed.
std::int64_t quantile(const std::vector<std::int64_t> &sorted, double q) {
    const auto rank = static_cast<std::size_t>(std::max(0.0, std::ceil(q * static_cast<double>(sorted.size())) - 1));
    return sorted[std::min(rank, sorted.size() - 1)];
}

void print_histogram(const std::vector<std::int64_t> &sorted) {
    std::printf("\n  latency (ms)          requests\n");
    std::size_t done = 0;
    std::int64_t low = 0;
    for (std::int64_t high = 125'000; done < sorted.size(); low = high, high *= 2) {
        const auto end = static_cast<std::size_t>(std::upper_bound(sorted.begin(), sorted.end(), high) - sorted.begin());
        const std::size_t n = end - done;
        done = end;
        if (n == 0) continue;
        const auto bar = std::max<std::size_t>(1, n * 50 / sorted.size());
        std::printf("  %8.3f - %8.3f  %9zu  %s\n", ms(low), ms(high), n, std::string(bar, '#').c_str());
    }
}

bool parse_options(int argc, char **argv, Options &o) {
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string name = argv[i];
        if (name == "--out") {
            o.out = argv[i + 1];
            continue;
        }
        long *target = name == "--port"          ? &o.port
                       : name == "--rate"        ? &o.rate
                       : name == "--seconds"     ? &o.seconds
                       : name == "--connections" ? &o.connections
                                                 : nullptr;
        char *end = nullptr;
        if (!target) return false;
        *target = std::strtol(argv[i + 1], &end, 10);
        if (*argv[i + 1] == '\0' || *end != '\0') return false;
    }
    return argc % 2 == 1 && o.port >= 1 && o.port <= 65535 && o.rate >= 1 && o.rate <= 100'000 && o.seconds >= 1 &&
           o.seconds <= 3600 && o.connections >= 1 && o.connections <= 1000;
}

}  // namespace

int main(int argc, char **argv) {
    Options o;
    if (!parse_options(argc, argv, o)) {
        std::fprintf(stderr, "usage: %s [--port N] [--rate N] [--seconds N] [--connections N] [--out FILE]\n", argv[0]);
        return 2;
    }

    // Connect first, so that connection setup is not part of any latency. The
    // server may have been started a moment ago: give it two seconds.
    std::vector<int> sockets;
    for (int attempt = 0; static_cast<long>(sockets.size()) < o.connections;) {
        const int fd = connect_to(o.port);
        if (fd >= 0) {
            sockets.push_back(fd);
        } else if (errno != ECONNREFUSED || ++attempt > 200) {
            std::perror("connect");
            return 1;
        } else {
            usleep(10'000);
        }
    }

    const std::size_t total = static_cast<std::size_t>(o.rate) * static_cast<std::size_t>(o.seconds);
    std::vector<Result> results(total);  // each entry is written by one thread
    std::atomic<std::size_t> next{0};
    const autopsy::ClockPair begin = autopsy::read_clock_pair();
    const std::int64_t start_ns = clock_now_ns(CLOCK_MONOTONIC) + 50'000'000;

    std::vector<std::thread> threads;
    for (const int fd : sockets)
        threads.emplace_back([&, fd] {
            for (std::size_t i; (i = next.fetch_add(1)) < total;) {
                Result &r = results[i];
                r.due_ns = start_ns + static_cast<std::int64_t>(i) * 1'000'000'000 / o.rate;
                sleep_until(r.due_ns);  // returns at once if we are already late
                r.sent_ns = clock_now_ns(CLOCK_MONOTONIC);
                testbed::Message m{i}, reply{};
                if (!testbed::send_message(fd, m) || !testbed::receive_message(fd, reply) || reply.id != i) {
                    std::fprintf(stderr, "request %zu failed; closing its connection\n", i);
                    break;
                }
                r.done_ns = clock_now_ns(CLOCK_MONOTONIC);
            }
            close(fd);
        });
    for (std::thread &t : threads) t.join();
    const double skew = autopsy::skew_ppm(begin, autopsy::read_clock_pair());

    std::vector<std::int64_t> latency, from_send, lateness;
    for (const Result &r : results) {
        if (r.done_ns == 0) continue;
        latency.push_back(r.done_ns - r.due_ns);
        from_send.push_back(r.done_ns - r.sent_ns);
        lateness.push_back(r.sent_ns - r.due_ns);
    }
    const std::size_t failed = total - latency.size();
    std::printf("loadgen: %zu requests at %ld/s, %zu failed, clock skew %+.0f ppm\n", total, o.rate, failed, skew);
    if (!latency.empty()) {
        std::sort(latency.begin(), latency.end());
        std::sort(from_send.begin(), from_send.end());
        std::sort(lateness.begin(), lateness.end());
        std::printf("%24s %9s %9s %9s %9s %9s\n", "ms", "p50", "p90", "p99", "p99.9", "max");
        const auto row = [](const char *name, const std::vector<std::int64_t> &v) {
            std::printf("%24s %9.3f %9.3f %9.3f %9.3f %9.3f\n", name, ms(quantile(v, 0.5)), ms(quantile(v, 0.9)),
                        ms(quantile(v, 0.99)), ms(quantile(v, 0.999)), ms(v.back()));
        };
        row("latency, from when due", latency);
        row("from when sent", from_send);
        row("sent late by", lateness);
        print_histogram(latency);
    }

    if (!o.out.empty()) {
        std::FILE *f = std::fopen(o.out.c_str(), "w");
        if (!f) {
            std::perror("output file");
            return 1;
        }
        std::fputs("id,due_ns,sent_ns,done_ns\n", f);
        for (std::size_t i = 0; i < total; i++)
            std::fprintf(f, "%zu,%lld,%lld,%lld\n", i, static_cast<long long>(results[i].due_ns),
                         static_cast<long long>(results[i].sent_ns), static_cast<long long>(results[i].done_ns));
        if (std::fclose(f) != 0) {
            std::perror("output file");
            return 1;
        }
    }
    if (failed > 0) return 1;
    if (!autopsy::skew_acceptable(skew)) {
        std::fprintf(stderr, "INVALID: the clock was adjusted too much during this run.\n");
        return 3;
    }
    return 0;
}

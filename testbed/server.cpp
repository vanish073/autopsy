// The testbed server: one thread per connection, and that thread handles each
// of the connection's requests from start to finish.
//
//   server [--port N] [--work-us N] [--inject KIND=50ms@1%]
//          [--truth FILE] [--holds FILE] [--until-idle]
//
//   --work-us     CPU time every request burns (default 200)
//   --inject      a fault to add on purpose, see faults/inject.hpp
//   --dir         where the disk faults keep their files (default /var/tmp); it
//                 must be on the disk to be tested
//   --backend     port of the server that `call` asks (default 7272); a second
//                 copy of this program will do
//   --truth       write one line per request: what really happened
//   --holds       write one line each time a thread held the shared lock
//   --until-idle  exit once every client has disconnected
//
// The truth is measured by the server itself and is what Autopsy is judged
// against. It records the delay that happened, not the delay that was asked
// for: a 50 ms sleep takes a little longer than 50 ms (bugs.md, B11).

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/signalfd.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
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
//   nop         the first instruction is the one the kernel replaces with a trap, and
//               then has to carry out itself. A nop it just skips; for most others it
//               traps a second time.
//   nocf_check  otherwise the compiler puts another instruction before the nop
extern "C" {
[[gnu::noipa, gnu::used, gnu::nocf_check]] void request_start(std::uint64_t id) { asm volatile("nop" : : "r"(id)); }
[[gnu::noipa, gnu::used, gnu::nocf_check]] void request_end(std::uint64_t id) { asm volatile("nop" : : "r"(id)); }
}

namespace {

using autopsy::clock_now_ns;

struct Truth {
    std::uint64_t id;
    std::int64_t start_ns, end_ns;  // CLOCK_MONOTONIC, the clock of Autopsy's events
    std::int64_t cpu_ns;            // CPU time this thread used in between
    bool hit;                       // was this request chosen for the fault?
    // The wait caused by the fault, as this thread saw it. For `lock` every
    // request has one: the time lock() took.
    std::int64_t fault_begin_ns, fault_ns;
    std::int64_t fault_cpu_ns;      // CPU time spent inside it
    std::int64_t fault_queue_ns;    // time spent in it waiting for a CPU, by the kernel's own count
    long resends;                   // `call`: packets this side sent again during it
    long major_faults;              // pages loaded from the disk during it
};

struct Hold {
    std::int64_t begin_ns, end_ns;  // right after lock(), right before unlock()
};

struct Options {
    std::uint16_t port = testbed::kDefaultPort;
    std::int64_t work_ns = 200'000;
    std::optional<testbed::Fault> fault;
    std::string truth_path, holds_path, dir = "/var/tmp";
    std::uint16_t backend_port = 7272;
    bool until_idle = false;
};

// A file of one connection's own. It is deleted at once and lives on, without a
// name, until the server closes it.
class DiskFile {
public:
    static constexpr std::size_t kBlock = 4096, kRead = 65536, kSize = 64 * kRead;

    // `kind`: the fault it is for, "fsync", "read" or "pagefault".
    DiskFile(const std::string &dir, const std::string &kind) {
        std::string path = dir + "/autopsy-XXXXXX";
        fd_ = mkostemp(path.data(), O_CLOEXEC);
        if (fd_ < 0) fail("cannot create a file in --dir");
        unlink(path.c_str());
        if (posix_memalign(&buffer_, kBlock, kRead) != 0) fail("memory");
        std::memset(buffer_, 'a', kRead);
        if (kind == "fsync") return;
        for (std::size_t at = 0; at < kSize; at += kRead)
            if (pwrite(fd_, buffer_, kRead, static_cast<off_t>(at)) != static_cast<ssize_t>(kRead)) fail("write");
        if (fsync(fd_) != 0) fail("fsync");
        if (kind == "pagefault") {
            map_ = mmap(nullptr, kSize, PROT_READ, MAP_PRIVATE, fd_, 0);
            // Without this the kernel loads the neighbours of each page too.
            if (map_ == MAP_FAILED || madvise(map_, kSize, MADV_RANDOM) != 0) fail("mmap");
            return;
        }
        // O_DIRECT goes to the disk itself, never to a copy in memory.
        if (fcntl(fd_, F_SETFL, O_DIRECT) != 0) fail("O_DIRECT");
    }
    ~DiskFile() {
        if (map_ && map_ != MAP_FAILED) munmap(map_, kSize);
        close(fd_);
        std::free(buffer_);
    }
    DiskFile(const DiskFile &) = delete;
    DiskFile &operator=(const DiskFile &) = delete;

    void write_block() {
        if (pwrite(fd_, buffer_, kBlock, static_cast<off_t>(next_ % kSize)) != static_cast<ssize_t>(kBlock))
            fail("write");
        next_ += kBlock;
    }
    void save() {
        if (fsync(fd_) != 0) fail("fsync");
    }
    void read_from_disk() {
        if (pread(fd_, buffer_, kRead, static_cast<off_t>(next_ % kSize)) != static_cast<ssize_t>(kRead))
            fail("read");
        next_ += 7 * kRead;
    }
    // Throws the pages out of this program, then out of memory altogether. This
    // can wait for the kernel, but not for a page: keep it out of the measurement.
    void drop_pages() {
        if (madvise(map_, kSize, MADV_DONTNEED) != 0 || posix_fadvise(fd_, 0, 0, POSIX_FADV_DONTNEED) != 0)
            fail("drop pages");
    }
    void touch_pages() {
        for (int i = 0; i < 8; i++, next_ += 37 * kBlock)
            if (static_cast<const volatile char *>(map_)[next_ % kSize] != 'a') fail("page content");
    }

private:
    [[noreturn]] static void fail(const char *what) {
        std::perror(what);
        std::exit(1);
    }
    int fd_ = -1;
    void *buffer_ = nullptr, *map_ = nullptr;
    std::size_t next_ = 0;
};

struct Connection {
    int fd = -1;
    pid_t tid = 0;
    std::vector<Truth> truth;  // written only by its own thread, like `holds`
    std::vector<Hold> holds;
    std::unique_ptr<DiskFile> file;  // for the disk faults
    int schedstat = -1;              // this thread's /proc/.../schedstat
    int backend = -1;                // for `call`: its own connection to the other server
    long resends = 0;                // packets sent again on both, over their whole life
    std::thread thread;
};

void burn_cpu(std::int64_t amount_ns) {
    const std::int64_t target = clock_now_ns(CLOCK_THREAD_CPUTIME_ID) + amount_ns;
    volatile std::uint64_t sink = 0;
    while (clock_now_ns(CLOCK_THREAD_CPUTIME_ID) < target)
        for (int i = 0; i < 200; i++) sink = sink + i;
}

void sleep_for(std::int64_t ns) {
    timespec left{ns / 1'000'000'000, ns % 1'000'000'000};
    while (nanosleep(&left, &left) != 0 && errno == EINTR) {
    }
}

// Wakes requests that wait for a signal, each after the same delay.
class Signaller {
public:
    explicit Signaller(std::int64_t delay_ns) : delay_ns_(delay_ns), thread_([this] { run(); }) {}
    ~Signaller() {
        {
            std::lock_guard guard(mutex_);
            stop_ = true;
        }
        changed_.notify_one();
        thread_.join();
    }

    // Blocks the caller until the helper thread has signalled it.
    void wait_for_signal() {
        Waiter w;
        {
            std::lock_guard guard(mutex_);
            queue_.push_back({&w, clock_now_ns(CLOCK_MONOTONIC) + delay_ns_});
        }
        changed_.notify_one();
        std::unique_lock guard(w.mutex);
        w.ready.wait(guard, [&w] { return w.done; });
    }

    pid_t tid() const { return tid_; }

private:
    struct Waiter {
        std::mutex mutex;
        std::condition_variable ready;
        bool done = false;
    };
    struct Entry {
        Waiter *waiter;
        std::int64_t due_ns;
    };

    void run() {
        tid_ = static_cast<pid_t>(syscall(SYS_gettid));
        std::unique_lock guard(mutex_);
        for (;;) {
            changed_.wait(guard, [this] { return stop_ || !queue_.empty(); });
            if (queue_.empty()) return;
            const Entry next = queue_.front();
            queue_.pop_front();
            guard.unlock();
            sleep_for(std::max<std::int64_t>(0, next.due_ns - clock_now_ns(CLOCK_MONOTONIC)));
            {
                // Signal while holding the mutex: the waiter lives on the stack
                // of the request, which must not return before we are done.
                std::lock_guard waiter_guard(next.waiter->mutex);
                next.waiter->done = true;
                next.waiter->ready.notify_one();
            }
            guard.lock();
        }
    }

    std::int64_t delay_ns_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Entry> queue_;
    bool stop_ = false;
    std::atomic<pid_t> tid_{0};
    std::thread thread_;
};

// What the requests share.
struct Shared {
    std::mutex lock;
    std::unique_ptr<Signaller> signaller;
};

// How long this thread has waited for a CPU in its life, says the scheduler.
std::int64_t queue_time_so_far(int schedstat) {
    char text[128] = {};
    long long on_cpu = 0, waited = 0;
    if (pread(schedstat, text, sizeof text - 1, 0) <= 0 || std::sscanf(text, "%lld %lld", &on_cpu, &waited) != 2) {
        std::perror("server: schedstat");
        std::exit(1);
    }
    return waited;
}

struct Reading {
    std::int64_t time_ns, cpu_ns, queue_ns;
};

// The three clocks at the same moment. If the thread lost its CPU between two of
// them they do not belong together (bugs.md, B40), so read them again.
Reading read_clocks(int schedstat) {
    for (;;) {
        const std::int64_t queued = queue_time_so_far(schedstat);
        const Reading r{clock_now_ns(CLOCK_MONOTONIC), clock_now_ns(CLOCK_THREAD_CPUTIME_ID), queued};
        if (queue_time_so_far(schedstat) == queued) return r;
    }
}

// Packets sent again on this connection since it was opened, says the kernel.
long resends_so_far(int fd) {
    tcp_info info{};
    socklen_t length = sizeof info;
    if (getsockopt(fd, IPPROTO_TCP, TCP_INFO, &info, &length) != 0) return 0;
    return info.tcpi_total_retrans;
}

// All packets sent again in the connection's life. Saying goodbye can take some
// too, so end it first and wait until the other side has confirmed that.
long resends_in_total(int fd) {
    shutdown(fd, SHUT_WR);
    for (int i = 0; i < 1000; i++) {
        tcp_info info{};
        socklen_t length = sizeof info;
        if (getsockopt(fd, IPPROTO_TCP, TCP_INFO, &info, &length) != 0) break;
        if (info.tcpi_state == TCP_FIN_WAIT2 || info.tcpi_state == TCP_TIME_WAIT || info.tcpi_state == TCP_CLOSE)
            return info.tcpi_total_retrans;
        sleep_for(10'000'000);
    }
    std::fprintf(stderr, "server: a connection did not close within 10 s; its count of resends may be too low\n");
    return resends_so_far(fd);
}

long major_faults_so_far() {
    rusage usage{};
    getrusage(RUSAGE_THREAD, &usage);
    return usage.ru_majflt;
}

void suffer(const testbed::Fault &fault, Shared &shared, Connection &c, Truth &t) {
    constexpr std::int64_t kNormalHoldNs = 20'000;
    t.hit = fault.hits(t.id);
    if (!t.hit && fault.kind != "lock") return;
    if (fault.kind == "pagefault") c.file->drop_pages();
    const long resends_before = c.backend >= 0 ? resends_so_far(c.backend) : 0;
    const long faults_before = major_faults_so_far();
    const Reading before = read_clocks(c.schedstat);
    t.fault_begin_ns = before.time_ns;
    if (fault.kind == "sleep") {
        sleep_for(fault.amount_ns);
    } else if (fault.kind == "signal") {
        shared.signaller->wait_for_signal();
    } else if (fault.kind == "fsync") {
        c.file->write_block();  // usually just into memory, but it can have to wait for the disk too
        c.file->save();
    } else if (fault.kind == "read") {
        c.file->read_from_disk();
    } else if (fault.kind == "pagefault") {
        c.file->touch_pages();
    } else if (fault.kind == "call") {
        testbed::Message m{t.id};
        if (!testbed::send_message(c.backend, m) || !testbed::receive_message(c.backend, m) || m.id != t.id) {
            std::fprintf(stderr, "server: the backend failed\n");
            std::exit(1);
        }
    } else if (fault.kind == "timeout") {
        std::mutex mutex;
        std::condition_variable never;
        std::unique_lock guard(mutex);
        never.wait_for(guard, std::chrono::nanoseconds(fault.amount_ns), [] { return false; });
    } else {
        shared.lock.lock();
        const Reading locked = read_clocks(c.schedstat);
        const std::int64_t got_it = locked.time_ns;
        t.fault_ns = got_it - before.time_ns;
        t.fault_cpu_ns = locked.cpu_ns - before.cpu_ns;
        t.fault_queue_ns = locked.queue_ns - before.queue_ns;
        if (t.hit)
            sleep_for(fault.amount_ns);  // the classic mistake: something slow while holding a lock
        else
            burn_cpu(kNormalHoldNs);
        c.holds.push_back({got_it, clock_now_ns(CLOCK_MONOTONIC)});
        shared.lock.unlock();
        return;
    }
    const Reading after = read_clocks(c.schedstat);
    t.fault_ns = after.time_ns - before.time_ns;
    t.fault_cpu_ns = after.cpu_ns - before.cpu_ns;
    t.fault_queue_ns = after.queue_ns - before.queue_ns;
    t.resends = c.backend >= 0 ? resends_so_far(c.backend) - resends_before : 0;
    t.major_faults = major_faults_so_far() - faults_before;
}

void serve(Connection &c, const Options &options, Shared &shared, std::atomic<int> &open_connections, int wake_fd) {
    c.tid = static_cast<pid_t>(syscall(SYS_gettid));
    c.schedstat = open("/proc/thread-self/schedstat", O_RDONLY | O_CLOEXEC);
    const std::string fault = options.fault ? options.fault->kind : "";
    if (fault == "fsync" || fault == "read" || fault == "pagefault")
        c.file = std::make_unique<DiskFile>(options.dir, fault);
    if (fault == "call") {
        c.backend = testbed::connect_to(options.backend_port);
        if (c.backend < 0) {
            std::perror("server: cannot reach the backend");
            std::exit(1);
        }
    }
    testbed::Message m{};
    while (testbed::receive_message(c.fd, m)) {
        request_start(m.id);
        Truth t{m.id, clock_now_ns(CLOCK_MONOTONIC), 0, 0, false, 0, 0, 0, 0, 0, 0};
        const std::int64_t cpu_begin = clock_now_ns(CLOCK_THREAD_CPUTIME_ID);

        burn_cpu(options.work_ns);
        if (options.fault) suffer(*options.fault, shared, c, t);
        const bool sent = testbed::send_message(c.fd, m);

        t.cpu_ns = clock_now_ns(CLOCK_THREAD_CPUTIME_ID) - cpu_begin;
        t.end_ns = clock_now_ns(CLOCK_MONOTONIC);
        request_end(m.id);
        c.truth.push_back(t);
        if (!sent) break;
    }
    c.resends = resends_in_total(c.fd) + (c.backend >= 0 ? resends_in_total(c.backend) : 0);
    if (c.backend >= 0) close(c.backend);
    close(c.schedstat);
    if (open_connections.fetch_sub(1) == 1) {
        const char last = 1;
        if (write(wake_fd, &last, 1) != 1) std::perror("wake main thread");
    }
}

bool write_truth(const std::string &path, const std::vector<std::unique_ptr<Connection>> &connections) {
    std::FILE *f = std::fopen(path.c_str(), "w");
    if (!f) return false;
    std::fputs("id,tid,start_ns,end_ns,cpu_ns,hit,fault_begin_ns,fault_ns,fault_cpu_ns,fault_queue_ns,resends,major_faults\n", f);
    for (const auto &c : connections)
        for (const Truth &t : c->truth)
            std::fprintf(f, "%llu,%d,%lld,%lld,%lld,%d,%lld,%lld,%lld,%lld,%ld,%ld\n", static_cast<unsigned long long>(t.id), c->tid,
                         static_cast<long long>(t.start_ns), static_cast<long long>(t.end_ns),
                         static_cast<long long>(t.cpu_ns), t.hit ? 1 : 0, static_cast<long long>(t.fault_begin_ns),
                         static_cast<long long>(t.fault_ns), static_cast<long long>(t.fault_cpu_ns),
                         static_cast<long long>(t.fault_queue_ns),
                         t.resends, t.major_faults);
    const bool ok = !std::ferror(f);
    return std::fclose(f) == 0 && ok;
}

bool write_holds(const std::string &path, const std::vector<std::unique_ptr<Connection>> &connections) {
    std::FILE *f = std::fopen(path.c_str(), "w");
    if (!f) return false;
    std::fputs("tid,begin_ns,end_ns\n", f);
    for (const auto &c : connections)
        for (const Hold &h : c->holds)
            std::fprintf(f, "%d,%lld,%lld\n", c->tid, static_cast<long long>(h.begin_ns),
                         static_cast<long long>(h.end_ns));
    const bool ok = !std::ferror(f);
    return std::fclose(f) == 0 && ok;
}

// How long the kernel has paused this program because its CPU quota was used
// up, by the kernel's own count. Nothing if it has no quota.
struct QuotaPauses {
    long long periods = 0, usec = 0;
};
std::optional<QuotaPauses> read_quota_pauses() {
    char line[512], path[512] = "";
    std::FILE *f = std::fopen("/proc/self/cgroup", "r");
    if (!f) return {};
    while (std::fgets(line, sizeof line, f)) std::sscanf(line, "0::%511[^\n]", path);
    std::fclose(f);
    f = std::fopen(("/sys/fs/cgroup" + std::string(path) + "/cpu.stat").c_str(), "r");
    if (!f) return {};
    QuotaPauses q;
    int found = 0;
    while (std::fgets(line, sizeof line, f)) {
        found += std::sscanf(line, "nr_throttled %lld", &q.periods) == 1;
        found += std::sscanf(line, "throttled_usec %lld", &q.usec) == 1;
    }
    std::fclose(f);
    if (found != 2) return {};
    return q;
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
        } else if (name == "--holds") {
            o.holds_path = value;
        } else if (name == "--dir") {
            o.dir = value;
        } else if (name == "--backend") {
            if (!parse_number(value, 1, 65535, number)) return false;
            o.backend_port = static_cast<std::uint16_t>(number);
        } else if (name == "--inject") {
            o.fault = testbed::parse_fault(value);
            if (!o.fault) return false;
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
                     "usage: %s [--port N] [--work-us N] [--inject sleep|lock|signal|timeout=50ms@1%%] [--inject fsync|read|pagefault|call@10%%]\n"
                     "       [--truth FILE] [--holds FILE] [--dir DIR] [--backend PORT] [--until-idle]\n",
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

    const std::optional<QuotaPauses> quota_before = read_quota_pauses();
    Shared shared;
    if (options.fault && options.fault->kind == "signal") {
        shared.signaller = std::make_unique<Signaller>(options.fault->amount_ns);
    }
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
            c.thread = std::thread([&c, &options, &shared, &open_connections, wake = idle_pipe[1]] {
                serve(c, options, shared, open_connections, wake);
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
        for (const Truth &t : c->truth) hit += t.hit;
    }
    std::printf("server: %zu requests on %zu connections, %zu with an injected fault, clock skew %+.0f ppm\n",
                requests, connections.size(), hit, skew);
    rusage used{};
    getrusage(RUSAGE_SELF, &used);
    const auto ms = [](const timeval &t) { return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_usec) / 1e3; };
    std::printf("server: used %.3f ms of CPU time, %.3f ms of it in the kernel\n", ms(used.ru_utime) + ms(used.ru_stime),
                ms(used.ru_stime));
    if (const auto after = read_quota_pauses(); after && quota_before && after->periods > quota_before->periods)
        std::printf("server: cpu.stat says: CPU quota used up in %lld periods, paused for %.3f ms\n",
                    after->periods - quota_before->periods, static_cast<double>(after->usec - quota_before->usec) / 1e3);
    long resends = 0;
    for (const auto &c : connections) resends += c->resends;
    if (resends > 0) std::printf("server: the kernel counted %ld packets sent again on its connections\n", resends);
    if (shared.signaller) std::printf("server: signals come from thread %d\n", shared.signaller->tid());
    if (!options.holds_path.empty() && !write_holds(options.holds_path, connections)) return fail("holds file");
    if (!options.truth_path.empty() && !write_truth(options.truth_path, connections)) return fail("truth file");
    if (!autopsy::skew_acceptable(skew)) {
        std::fprintf(stderr, "INVALID: the clock was adjusted too much during this run.\n");
        return 3;
    }
    return 0;
}

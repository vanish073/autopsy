// Shift 0 warm-up: load switchcount.bpf.c into the kernel and print its counters.
//
// This is the user-space half. It runs as a normal process and talks to the
// kernel program only through the map.

#include <bpf/bpf.h>
#include <bpf/libbpf.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "switchcount.skel.h"   // generated: the bytecode + typed accessors

static volatile std::sig_atomic_t g_stop = 0;

int main() {
    std::signal(SIGINT, [](int) { g_stop = 1; });

    // open:  parse the embedded bytecode, nothing touches the kernel yet
    // load:  create the maps, hand the program to the verifier
    // The verifier's verdict arrives here. If it rejects the program, its
    // explanation is printed to stderr by libbpf.
    switchcount *skel = switchcount__open_and_load();
    if (!skel) {
        // EPERM: not allowed to load any BPF program. EACCES: the verifier
        // rejected this one, and libbpf has printed its log above.
        const int err = errno;
        const char *hint = err == EPERM    ? " (are you root?)"
                           : err == EACCES ? " (rejected by the verifier, see the log above)"
                                           : "";
        std::fprintf(stderr, "open/load failed: %s%s\n", std::strerror(err), hint);
        return 1;
    }

    // attach: hook the loaded program onto the tracepoint. From this line on,
    // it runs on every context switch.
    if (int err = switchcount__attach(skel); err) {
        std::fprintf(stderr, "attach failed: %s\n", std::strerror(-err));
        switchcount__destroy(skel);
        return 1;
    }

    // Reading a per-CPU map from user space returns one value per CPU.
    const int ncpu = libbpf_num_possible_cpus();
    const int map_fd = bpf_map__fd(skel->maps.switches);
    std::vector<std::uint64_t> now(ncpu), before(ncpu, 0);
    const std::uint32_t key = 0;

    std::printf("counting context switches on %d CPUs, Ctrl-C to stop\n", ncpu);
    while (!g_stop) {
        sleep(1);
        if (bpf_map_lookup_elem(map_fd, &key, now.data()) != 0) {
            std::perror("map lookup");
            break;
        }
        std::uint64_t total = 0;
        for (int c = 0; c < ncpu; c++) {
            const std::uint64_t delta = now[c] - before[c];
            std::printf("%6llu ", static_cast<unsigned long long>(delta));
            total += delta;
        }
        std::printf(" | total %llu/s\n", static_cast<unsigned long long>(total));
        before = now;
    }

    // destroy: detach and unload. The kernel program is gone after this.
    switchcount__destroy(skel);
    return 0;
}

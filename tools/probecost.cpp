// What does each of Autopsy's probes cost? The kernel can time every BPF program;
// it does so only while this program runs, and no setting is changed.
//
//   sudo build/probecost [seconds, default 3]     while Autopsy is watching something
//
// Timing itself costs a few dozen ns per call, so the sum is a little too high. The
// jump into a uprobe is not included; it is the larger part of that probe's cost.
#include <bpf/bpf.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

struct Cost {
    std::string name;
    unsigned long long runs = 0, ns = 0;
};

std::map<unsigned, Cost> read_costs() {
    std::map<unsigned, Cost> costs;
    for (__u32 id = 0; bpf_prog_get_next_id(id, &id) == 0;) {
        const int fd = bpf_prog_get_fd_by_id(id);
        if (fd < 0) continue;
        bpf_prog_info info{};
        __u32 length = sizeof info;
        if (bpf_prog_get_info_by_fd(fd, &info, &length) == 0 && std::strncmp(info.name, "on_", 3) == 0)
            costs[id] = {info.name, info.run_cnt, info.run_time_ns};
        close(fd);
    }
    return costs;
}

int main(int argc, char **argv) {
    const int seconds = argc > 1 ? std::atoi(argv[1]) : 3;
    if (seconds < 1 || seconds > 600) {
        std::fprintf(stderr, "usage: sudo %s [seconds 1..600]\n", argv[0]);
        return 2;
    }
    const int stats = bpf_enable_stats(BPF_STATS_RUN_TIME);  // ends when this is closed
    if (stats < 0) {
        std::perror("cannot switch on the kernel's timing (needs root)");
        return 1;
    }
    const auto before = read_costs();
    sleep(static_cast<unsigned>(seconds));
    const auto after = read_costs();
    close(stats);

    std::vector<Cost> costs;
    unsigned long long total = 0;
    for (const auto &[id, now] : after) {
        const auto then = before.find(id);
        if (then == before.end() || now.runs == then->second.runs) continue;
        costs.push_back({now.name, now.runs - then->second.runs, now.ns - then->second.ns});
        total += costs.back().ns;
    }
    if (costs.empty()) {
        std::puts("none of Autopsy's probes ran; is it watching something?");
        return 1;
    }
    std::sort(costs.begin(), costs.end(), [](const Cost &a, const Cost &b) { return a.ns > b.ns; });
    std::printf("%-16s %12s %10s %12s\n", "probe", "runs/s", "ns each", "ms per s");
    for (const Cost &c : costs)
        std::printf("%-16s %12llu %10llu %12.2f\n", c.name.c_str(), c.runs / static_cast<unsigned>(seconds), c.ns / c.runs,
                    static_cast<double>(c.ns) / 1e6 / seconds);
    std::printf("%-16s %12s %10s %12.2f\n", "all", "", "", static_cast<double>(total) / 1e6 / seconds);
}

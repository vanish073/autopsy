// Faults the server adds to some requests on purpose.
//
//   --inject sleep=50ms@1%      1% of the requests sleep for 50 ms
//   --inject lock=50ms@1%       every request takes one shared lock for a moment;
//                               1% of them hold it for 50 ms, so the others queue
//   --inject signal=50ms@1%     1% wait on a condition variable until a helper
//                               thread signals it, 50 ms later
//   --inject timeout=50ms@1%    1% wait on a condition variable that nobody
//                               signals, and give up after 50 ms
//   --inject fsync@10%          10% write 4 KB to a file and wait until it has
//                               reached the disk. How long that takes is up to
//                               the disk.
//   --inject read@10%           10% read 64 KB from the disk, not from memory
//   --inject pagefault@10%      10% touch 8 pages of a file that is mapped into
//                               memory but has to be loaded from the disk first
//   --inject call@10%           10% ask another server (--backend) and wait for
//                               the answer. How long that takes is up to it and
//                               to the network.
//
// Which requests are hit depends only on the request id, so the same ids are
// hit in every run and anyone can work out which ones they were.
#pragma once

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

namespace testbed {

struct Fault {
    std::string kind;
    std::int64_t amount_ns = 0;
    double percent = 0;

    bool hits(std::uint64_t id) const {
        // splitmix64: turns consecutive ids into evenly spread numbers.
        std::uint64_t x = id + 0x9e3779b97f4a7c15ull;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
        x ^= x >> 31;
        return static_cast<double>(x % 1'000'000) < percent * 10'000;
    }
};

// Reads "kind=<number>ms@<number>%", or "kind@<number>%" for the faults whose
// length is up to something else. Empty if the text is malformed.
inline std::optional<Fault> parse_fault(const std::string &text) {
    char kind[16] = {};
    double amount_ms = 0, percent = 0;
    int used = 0;
    for (const char *const open_ended : {"fsync", "read", "pagefault", "call"}) {
        const std::string format = std::string(open_ended) + "@%lf%%%n";
        if (std::sscanf(text.c_str(), format.c_str(), &percent, &used) == 1) {
            if (used != static_cast<int>(text.size()) || !(percent > 0 && percent <= 100)) return std::nullopt;
            return Fault{open_ended, 0, percent};
        }
    }
    if (std::sscanf(text.c_str(), "%15[a-z]=%lfms@%lf%%%n", kind, &amount_ms, &percent, &used) != 3 ||
        used != static_cast<int>(text.size()))
        return std::nullopt;
    if (!(amount_ms > 0 && amount_ms <= 60'000 && percent > 0 && percent <= 100)) return std::nullopt;
    const std::string name = kind;
    if (name != "sleep" && name != "lock" && name != "signal" && name != "timeout") return std::nullopt;
    return Fault{name, static_cast<std::int64_t>(amount_ms * 1e6), percent};
}

}  // namespace testbed

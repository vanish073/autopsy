// Where the time of one request went.
#pragma once

#include <algorithm>
#include <cstdint>
#include <vector>

namespace autopsy {

enum class Spent { OnCpu, Runnable, Blocked, Unknown };

struct Interval {
    Spent as;
    std::uint64_t begin_ns, end_ns;
    std::uint64_t length_ns() const { return end_ns - begin_ns; }
};

// A request a thread is working on right now. Every interval is kept, because
// only at the end is it known whether the request was slow.
struct OpenRequest {
    std::uint64_t id = 0;
    std::uint64_t begin_ns = 0;
    std::uint64_t lost_before = 0;        // events lost on the machine before it started
    std::uint64_t impossible_before = 0;  // impossible events on this thread before it started
    std::vector<Interval> intervals;

    // The first interval usually began before the request did: only the part
    // inside the request counts.
    void add(Spent as, std::uint64_t begin, std::uint64_t end) {
        begin = std::max(begin, begin_ns);
        if (end > begin) intervals.push_back({as, begin, end});
    }
};

// A finished request that was slow. Its intervals follow each other without
// gaps, so together they are exactly as long as the request.
struct RequestLedger {
    std::uint64_t id = 0;
    std::uint32_t inner_tid = 0;  // the thread, as seen inside WSL
    std::uint64_t begin_ns = 0, end_ns = 0;
    bool incomplete = false;    // events were lost while it ran
    bool inconsistent = false;  // its events contradict each other
    std::vector<Interval> intervals;

    std::uint64_t total_ns() const { return end_ns - begin_ns; }
    std::uint64_t spent_ns(Spent as) const {
        std::uint64_t sum = 0;
        for (const Interval &i : intervals)
            if (i.as == as) sum += i.length_ns();
        return sum;
    }
    bool balanced() const {
        std::uint64_t at = begin_ns;
        for (const Interval &i : intervals) {
            if (i.begin_ns != at) return false;
            at = i.end_ns;
        }
        return at == end_ns;
    }
    bool trusted() const { return !incomplete && !inconsistent && balanced(); }
};

}  // namespace autopsy

// Where the time of one request went.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace autopsy {

enum class Spent { OnCpu, Runnable, Blocked, Unknown };

// Another thread that plays a part in a request's story.
struct Other {
    std::uint32_t tid = 0;  // as seen inside WSL; 0 = not a thread of the target
    std::string name;       // empty = nobody can be named
};

// Part of a wait for a lock, during which one thread held it.
struct Held {
    Other holder;
    std::uint64_t begin_ns, end_ns;
};

// Why a thread was blocked, as far as the evidence goes.
struct BlockedOn {
    enum class Kind {
        Lock,    // a mutex
        Signal,  // another thread had to tell it to go on (condition variable, semaphore, join, ...)
        Timer,   // it asked to sleep for a while
        Disk,    // the kernel's flag says so, or it is in a call like fsync
        Network, // in a call on one socket: for data, for room to send, for a connection
        PageFault,  // it touched memory that had to be loaded from the disk first
        Call,    // inside some other system call
        NoCall,  // not in a system call at all
    };
    Kind kind = Kind::NoCall;
    int call = -1;
    std::uint64_t address = 0;  // Lock, Signal: what it waited on
    std::uint64_t begin_ns = 0, end_ns = 0;
    std::vector<Held> held;  // Lock: who held it, in order, without gaps
    bool device = false;     // Disk: the flag was set, so it waited for the device itself
    std::string peer;        // Network: the other end
    std::uint32_t resends = 0;  // Network: packets TCP sent again during this wait
    Other woken_by;          // Signal: who woke it; no name if it was not a thread on purpose

    std::uint64_t length_ns() const { return end_ns - begin_ns; }
};

// Part of a wait for a CPU, with one cause throughout.
struct Waited {
    enum class Cause {
        Quota,   // the kernel had paused the program: its CPU quota was used up
        Behind,  // another thread had the CPU
        Free,    // the CPU was idle; it takes a moment to wake it up and switch
    };
    Cause cause;
    Other who;  // Behind
    std::uint32_t cpu;
    std::uint64_t begin_ns, end_ns;

    std::uint64_t length_ns() const { return end_ns - begin_ns; }
};

struct Interval {
    Spent as;
    std::uint64_t begin_ns, end_ns;
    int why = -1;  // Blocked: index into the request's list of BlockedOn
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
    std::vector<BlockedOn> blocks;
    std::vector<Waited> waits;

    // The first interval usually began before the request did: only the part
    // inside the request counts.
    void add(Spent as, std::uint64_t begin, std::uint64_t end) {
        begin = std::max(begin, begin_ns);
        if (end > begin) intervals.push_back({as, begin, end, -1});
    }
    void add_blocked(BlockedOn why) {
        intervals.push_back({Spent::Blocked, why.begin_ns, why.end_ns, static_cast<int>(blocks.size())});
        blocks.push_back(std::move(why));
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
    std::vector<BlockedOn> blocks;
    std::vector<Waited> waits;  // why it was runnable and not running

    std::uint64_t total_ns() const { return end_ns - begin_ns; }
    std::uint64_t spent_ns(Spent as) const {
        std::uint64_t sum = 0;
        for (const Interval &i : intervals)
            if (i.as == as) sum += i.length_ns();
        return sum;
    }
    std::uint64_t blocked_ns(BlockedOn::Kind kind) const {
        std::uint64_t sum = 0;
        for (const BlockedOn &b : blocks)
            if (b.kind == kind) sum += b.length_ns();
        return sum;
    }
    std::uint32_t resends() const {
        std::uint32_t sum = 0;
        for (const BlockedOn &b : blocks) sum += b.resends;
        return sum;
    }
    std::uint64_t waited_ns(Waited::Cause cause) const {
        std::uint64_t sum = 0;
        for (const Waited &w : waits)
            if (w.cause == cause) sum += w.length_ns();
        return sum;
    }
    // Every moment of waiting for a CPU has exactly one cause.
    bool waits_explained() const {
        std::uint64_t sum = 0;
        for (const Waited &w : waits) sum += w.length_ns();
        return sum == spent_ns(Spent::Runnable);
    }
    bool balanced() const {
        std::uint64_t at = begin_ns;
        for (const Interval &i : intervals) {
            if (i.begin_ns != at) return false;
            at = i.end_ns;
        }
        return at == end_ns;
    }
    bool trusted() const { return !incomplete && !inconsistent && balanced() && waits_explained(); }
};

}  // namespace autopsy

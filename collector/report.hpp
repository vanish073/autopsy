#pragma once

// Prints what was found, and decides whether it can be trusted.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <sys/resource.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "analysis.hpp"
#include "clock_skew.hpp"
#include "event_printer.hpp"
#include "recording.hpp"

namespace autopsy {

inline double ms(std::uint64_t ns) { return static_cast<double>(ns) / 1e6; }

// Autopsy's number against the kernel's. The limit is 1% of `whole_ns`, the
// thread's CPU and runnable time together: 1% of the line itself would be next
// to nothing for a thread that the kernel says hardly waited (bugs.md, B24).
//
// The kernel sometimes books a change at an older time than it happened; the
// probes measure how much older (bugs.md, B19 and B37). `kernel_short_ns` is how
// much longer our time has to be because of that. What is left must be small.
inline bool compare(bool print, const char *what, std::uint64_t ours, std::uint64_t kernel, std::uint64_t whole_ns,
                    std::int64_t kernel_short_ns) {
    constexpr double kLimit = 0.01;
    const double diff = static_cast<double>(ours) - static_cast<double>(kernel);
    const double left = diff - static_cast<double>(kernel_short_ns);
    const double slack = kLimit * static_cast<double>(whole_ns);
    const bool ok = std::fabs(left) <= slack;
    if (print) {
        std::printf("   %-12s %10.3f %10.3f %+9.3f  ", what, ms(ours), ms(kernel), diff / 1e6);
        if (!ok) std::printf("OVER 1%%: the kernel's late bookkeeping explains %+.3f\n", static_cast<double>(kernel_short_ns) / 1e6);
        else std::puts(std::fabs(diff) <= slack ? "ok" : "ok, the kernel booked it late (B37)");
    }
    return ok;
}

inline void print_threads(const ThreadLedgers &ledgers) {
    std::printf("\nWhere each thread's time went (ms):\n");
    std::printf("%8s %-15s %10s %10s %10s %10s %8s %7s\n", "thread", "name", "lifetime", "on_cpu", "runnable",
                "blocked", "unknown", "turns");
    for (const ThreadLedger &t : ledgers.threads())
        std::printf("%8u %-15s %10.3f %10.3f %10.3f %10.3f %8.3f %7llu%s\n", t.inner_tid, t.name.c_str(),
                    ms(t.lifetime_ns()), ms(t.on_cpu_ns), ms(t.runnable_ns), ms(t.blocked_ns), ms(t.unknown_ns),
                    static_cast<unsigned long long>(t.turns), t.impossible ? "  INCONSISTENT" : "");
}

// One thread against the kernel's own totals.
inline bool check_thread(const ThreadLedger &t, bool print) {
    if (print) std::printf("thread %u %21s %10s %9s\n", t.inner_tid, "autopsy", "kernel", "diff");
    const std::uint64_t whole = t.kernel_on_cpu_ns + t.kernel_runnable_ns;
    bool ok = compare(print, "on_cpu", t.on_cpu_ns, t.kernel_on_cpu_ns, whole, t.kernel_short_on_cpu_ns);
    ok &= compare(print, "runnable", t.runnable_ns, t.kernel_runnable_ns, whole, t.kernel_short_runnable_ns);
    ok &= compare(print, "both", t.on_cpu_ns + t.runnable_ns, whole, whole,
                  t.kernel_short_on_cpu_ns + t.kernel_short_runnable_ns);
    const bool same_turns = t.turns == t.kernel_turns;
    if (print)
        std::printf("   %-12s %10llu %10llu %9s  %s\n", "turns", static_cast<unsigned long long>(t.turns),
                    static_cast<unsigned long long>(t.kernel_turns), "", same_turns ? "ok" : "DIFFERENT");
    return ok && same_turns;
}

// All threads against the kernel. Details for every thread if asked, otherwise
// only for those that disagree.
inline bool check_threads(const ThreadLedgers &ledgers, bool details) {
    std::size_t checked = 0, agreeing = 0;
    std::uint64_t set_aside = 0, on_cpu = 0;
    std::printf("\nChecked against the kernel's own totals (ms):\n");
    for (const ThreadLedger &t : ledgers.threads()) {
        // The main thread is left out: the kernel's totals for it include the
        // time before the program started.
        if (!t.from_birth || !t.gone()) continue;
        const bool ok = check_thread(t, false);
        if (details || !ok) check_thread(t, true);
        checked++;
        agreeing += ok;
        set_aside += static_cast<std::uint64_t>(std::llabs(t.kernel_short_on_cpu_ns));
        on_cpu += t.on_cpu_ns;
    }
    std::printf("%zu of %zu threads agree within 1%%\n", agreeing, checked);
    if (set_aside > 0)
        std::printf("(of %.3f ms on CPU, %.3f ms are set aside because the kernel booked a change late, see bugs.md, B37)\n",
                    ms(on_cpu), ms(set_aside));
    return agreeing == checked;
}

inline const char *spent_name(Spent as) {
    switch (as) {
    case Spent::OnCpu: return "on CPU";
    case Spent::Runnable: return "runnable";
    case Spent::Blocked: return "blocked";
    default: return "unknown";
    }
}

inline std::string thread_name(const Other &who) {
    if (who.name.empty()) return "nobody that can be named";
    if (who.tid == 0) return who.name + " (another program)";
    return "thread " + std::to_string(who.tid);
}

// One line per cause, biggest first, with equal causes added together.
struct Cause {
    std::string text;
    std::uint64_t ns = 0;
};
class Causes {
public:
    void add(const std::string &text, std::uint64_t ns) {
        const auto it = std::find_if(list_.begin(), list_.end(), [&](const Cause &c) { return c.text == text; });
        if (it == list_.end())
            list_.push_back({text, ns});
        else
            it->ns += ns;
    }
    std::vector<Cause> sorted() {
        std::stable_sort(list_.begin(), list_.end(), [](const Cause &a, const Cause &b) { return a.ns > b.ns; });
        return std::move(list_);
    }

private:
    std::vector<Cause> list_;
};

// What a stretch of waiting for a CPU was, in words. The text report and the
// Perfetto trace both use this, so that they always say the same.
inline std::string waiting_text(const Waited &w) {
    switch (w.cause) {
    case Waited::Cause::Quota: return "paused: the program's CPU quota was used up";
    case Waited::Cause::Behind: return "waiting for a CPU used by " + thread_name(w.who);
    default: return "about to run: the CPU was free";
    }
}

// The kind of cause, for the summary of all slow requests together.
inline const char *waiting_kind(const Waited &w) {
    switch (w.cause) {
    case Waited::Cause::Quota: return "paused by the CPU quota";
    case Waited::Cause::Behind: return "waiting for a CPU that another thread had";
    default: return "waiting for a free CPU to start running";
    }
}

inline std::vector<Cause> causes_of_waiting(const RequestLedger &r) {
    Causes causes;
    for (const Waited &w : r.waits) causes.add(waiting_text(w), w.length_ns());
    return causes.sorted();
}

inline std::string disk_cause(const BlockedOn &b) {
    const std::string in = "in " + call_name(b.call);
    return b.device ? "waiting for the disk, " + in : "waiting for the file system, " + in;
}

// Part of a time asleep, with one cause throughout.
struct Piece {
    std::string text;
    std::uint64_t begin_ns, end_ns;
    const char *kind = "";
};

inline const char *blocked_kind(BlockedOn::Kind kind) {
    switch (kind) {
    case BlockedOn::Kind::Lock: return "waiting for a lock";
    case BlockedOn::Kind::Signal: return "waiting for another thread's signal";
    case BlockedOn::Kind::Timer: return "sleeping because it asked to";
    case BlockedOn::Kind::Disk: return "waiting for the disk or the file system";
    case BlockedOn::Kind::Network: return "waiting for the network";
    case BlockedOn::Kind::PageFault: return "waiting for a page of memory from the disk";
    case BlockedOn::Kind::Call: return "in other system calls";
    default: return "asleep outside a system call";
    }
}

// What one time asleep was, in words: one piece, or for a lock one per holder.
// Shared by the text report and the Perfetto trace, like waiting_text().
inline std::vector<Piece> pieces_of(const RequestLedger &r, const BlockedOn &b) {
    const char *kind = blocked_kind(b.kind);
    const auto one = [&b, kind](std::string text) { return std::vector<Piece>{{std::move(text), b.begin_ns, b.end_ns, kind}}; };
    switch (b.kind) {
    case BlockedOn::Kind::Lock: {
        std::vector<Piece> pieces;
        for (const Held &h : b.held)
            pieces.push_back({h.holder.name.empty() ? "waiting for a lock, holder not known"
                                                    : "waiting for a lock held by " + thread_name(h.holder),
                              h.begin_ns, h.end_ns, kind});
        return pieces;
    }
    case BlockedOn::Kind::Signal:
        return one(b.woken_by.name.empty() ? "waiting for another thread's signal, until it timed out"
                                           : "waiting for a signal, which came from " + thread_name(b.woken_by));
    case BlockedOn::Kind::Timer: return one("sleeping because it asked to (" + call_name(b.call) + ")");
    case BlockedOn::Kind::Disk: return one(disk_cause(b));
    case BlockedOn::Kind::Network: {
        std::uint32_t resends = 0;  // on all waits for this peer, so that they share one line
        for (const BlockedOn &other : r.blocks)
            if (other.kind == b.kind && other.peer == b.peer) resends += other.resends;
        // Not "lost": the answer may have been lost instead, or just been late.
        return one("waiting for " + b.peer +
                   (resends == 0   ? ""
                    : resends == 1 ? "; TCP sent a packet again"
                                   : "; TCP sent " + std::to_string(resends) + " packets again"));
    }
    case BlockedOn::Kind::PageFault: return one("waiting for the disk, to load a page of memory");
    case BlockedOn::Kind::Call: return one("in the system call " + call_name(b.call));
    // Seen in practice: it touched memory, and another thread of the program
    // was changing the memory map at that moment. Not proven each time.
    default: return one("not in a system call; usually waiting for its turn to use the program's memory map");
    }
}

inline std::vector<Cause> causes_of_blocking(const RequestLedger &r) {
    Causes causes;
    for (const BlockedOn &b : r.blocks)
        for (const Piece &p : pieces_of(r, b)) causes.add(p.text, p.end_ns - p.begin_ns);
    return causes.sorted();
}

// The single biggest thing that happened, for the table.
inline std::string main_cause(const RequestLedger &r) {
    const std::uint64_t cpu = r.spent_ns(Spent::OnCpu);
    std::vector<Cause> causes = causes_of_blocking(r);
    causes.push_back({"running on the CPU", cpu});
    for (Cause &c : causes_of_waiting(r)) causes.push_back(std::move(c));
    causes.push_back({"not known", r.spent_ns(Spent::Unknown)});
    const Cause &top = *std::max_element(causes.begin(), causes.end(),
                                         [](const Cause &a, const Cause &b) { return a.ns < b.ns; });
    return std::to_string(r.total_ns() ? 100 * top.ns / r.total_ns() : 0) + "% " + top.text;
}

inline void print_request_detail(const RequestLedger &r) {
    std::printf("\nrequest %llu on thread %u: %.3f ms\n", static_cast<unsigned long long>(r.id), r.inner_tid,
                ms(r.total_ns()));
    static constexpr struct {
        Spent as;
        const char *meaning;
    } kLines[] = {{Spent::OnCpu, "doing work"},
                  {Spent::Runnable, "ready, but waiting for a CPU"},
                  {Spent::Blocked, "asleep, waiting for something"},
                  {Spent::Unknown, "not known"}};
    for (const auto &line : kLines) {
        const std::uint64_t spent = r.spent_ns(line.as);
        if (line.as == Spent::Unknown && spent == 0) continue;
        std::printf("   %-9s %10.3f ms  %5.1f%%   %s\n", spent_name(line.as), ms(spent),
                    r.total_ns() ? 100.0 * static_cast<double>(spent) / static_cast<double>(r.total_ns()) : 0.0,
                    line.meaning);
        if (line.as != Spent::Blocked && line.as != Spent::Runnable) continue;
        constexpr std::size_t kLines = 8;
        const std::vector<Cause> causes = line.as == Spent::Blocked ? causes_of_blocking(r) : causes_of_waiting(r);
        for (std::size_t i = 0; i < causes.size() && i < kLines; i++)
            std::printf("   %9s %10.3f ms           %s\n", "", ms(causes[i].ns), causes[i].text.c_str());
        if (causes.size() > kLines) std::printf("   %9s and %zu smaller causes\n", "", causes.size() - kLines);
    }
    std::printf("   in order:");
    constexpr std::size_t kShown = 12;
    for (std::size_t i = 0; i < r.intervals.size() && i < kShown; i++)
        std::printf("%s %s %.3f", i ? "," : "", spent_name(r.intervals[i].as), ms(r.intervals[i].length_ns()));
    if (r.intervals.size() > kShown) std::printf(", and %zu more", r.intervals.size() - kShown);
    std::printf("\n");
}

// All slow requests together: what kind of thing took their time, biggest first,
// and under each kind the biggest single cause. The kinds add up to their whole time.
inline void print_top_causes(const std::vector<RequestLedger> &slow) {
    struct Kind {
        std::uint64_t ns = 0;
        Causes causes;
    };
    std::vector<std::pair<std::string, Kind>> kinds;
    const auto add = [&kinds](const std::string &kind, const std::string &text, std::uint64_t ns) {
        auto it = std::find_if(kinds.begin(), kinds.end(), [&](const auto &k) { return k.first == kind; });
        if (it == kinds.end()) it = kinds.insert(kinds.end(), {kind, Kind{}});
        it->second.ns += ns;
        it->second.causes.add(text, ns);
    };
    std::uint64_t total = 0;
    for (const RequestLedger &r : slow) {
        total += r.total_ns();
        add("running on the CPU", "running on the CPU", r.spent_ns(Spent::OnCpu));
        for (const BlockedOn &b : r.blocks)
            for (const Piece &p : pieces_of(r, b)) add(p.kind, p.text, p.end_ns - p.begin_ns);
        for (const Waited &w : r.waits) add(waiting_kind(w), waiting_text(w), w.length_ns());
        add("not known", "not known", r.spent_ns(Spent::Unknown));
    }
    std::stable_sort(kinds.begin(), kinds.end(), [](const auto &a, const auto &b) { return a.second.ns > b.second.ns; });
    const auto percent = [total](std::uint64_t ns) {
        return total ? 100.0 * static_cast<double>(ns) / static_cast<double>(total) : 0.0;
    };
    std::printf("\nAll %zu slow requests together, %.3f ms; what took their time:\n", slow.size(), ms(total));
    for (auto &[kind, k] : kinds) {
        if (k.ns == 0) continue;
        std::printf("   %10.3f ms  %5.1f%%   %s\n", ms(k.ns), percent(k.ns), kind.c_str());
        const std::vector<Cause> causes = k.causes.sorted();
        if (causes.size() > 1 || causes.front().text != kind)
            std::printf("   %10.3f ms  %5.1f%%      biggest: %s\n", ms(causes.front().ns), percent(causes.front().ns),
                        causes.front().text.c_str());
    }
}

inline void print_requests(const ThreadLedgers &ledgers, double threshold_ms) {
    const std::vector<RequestLedger> &slow = ledgers.slow_requests();
    std::printf("\n%llu requests, %zu of them slow (%g ms or more)\n",
                static_cast<unsigned long long>(ledgers.requests()), slow.size(), threshold_ms);
    if (slow.empty()) return;
    std::printf("\nWhere each slow request's time went (ms):\n");
    std::printf("%10s %8s %10s %10s %10s %10s %8s  %s\n", "request", "thread", "total", "on_cpu", "runnable", "blocked",
                "unknown", "mostly");
    const RequestLedger *slowest = &slow.front();
    for (const RequestLedger &r : slow) {
        std::printf("%10llu %8u %10.3f %10.3f %10.3f %10.3f %8.3f  %s%s%s\n", static_cast<unsigned long long>(r.id),
                    r.inner_tid, ms(r.total_ns()), ms(r.spent_ns(Spent::OnCpu)), ms(r.spent_ns(Spent::Runnable)),
                    ms(r.spent_ns(Spent::Blocked)), ms(r.spent_ns(Spent::Unknown)), main_cause(r).c_str(),
                    r.incomplete ? "  INCOMPLETE" : "", r.inconsistent || !r.balanced() ? "  INCONSISTENT" : "");
        if (r.total_ns() > slowest->total_ns()) slowest = &r;
    }
    print_top_causes(slow);
    std::printf("\nThe slowest one in detail:");
    print_request_detail(*slowest);
}

// For tools/check_requests.py. Returns an empty string, or what went wrong.
inline std::string write_requests(const std::string &path, const ThreadLedgers &ledgers) {
    std::FILE *f = std::fopen(path.c_str(), "w");
    if (!f) return "cannot create " + path;
    std::fputs("id,tid,begin_ns,end_ns,on_cpu_ns,runnable_ns,blocked_ns,unknown_ns,trusted,lock_ns,signal_ns,timer_ns,call_ns,no_call_ns,quota_ns,behind_ns,free_ns,disk_ns,network_ns,resends,page_fault_ns\n", f);
    for (const RequestLedger &r : ledgers.slow_requests())
        std::fprintf(f, "%llu,%u,%llu,%llu,%llu,%llu,%llu,%llu,%d,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%u,%llu\n", static_cast<unsigned long long>(r.id),
                     r.inner_tid, static_cast<unsigned long long>(r.begin_ns),
                     static_cast<unsigned long long>(r.end_ns),
                     static_cast<unsigned long long>(r.spent_ns(Spent::OnCpu)),
                     static_cast<unsigned long long>(r.spent_ns(Spent::Runnable)),
                     static_cast<unsigned long long>(r.spent_ns(Spent::Blocked)),
                     static_cast<unsigned long long>(r.spent_ns(Spent::Unknown)), r.trusted() ? 1 : 0,
                     static_cast<unsigned long long>(r.blocked_ns(BlockedOn::Kind::Lock)),
                     static_cast<unsigned long long>(r.blocked_ns(BlockedOn::Kind::Signal)),
                     static_cast<unsigned long long>(r.blocked_ns(BlockedOn::Kind::Timer)),
                     static_cast<unsigned long long>(r.blocked_ns(BlockedOn::Kind::Call)),
                     static_cast<unsigned long long>(r.blocked_ns(BlockedOn::Kind::NoCall)),
                     static_cast<unsigned long long>(r.waited_ns(Waited::Cause::Quota)),
                     static_cast<unsigned long long>(r.waited_ns(Waited::Cause::Behind)),
                     static_cast<unsigned long long>(r.waited_ns(Waited::Cause::Free)),
                     static_cast<unsigned long long>(r.blocked_ns(BlockedOn::Kind::Disk)),
                     static_cast<unsigned long long>(r.blocked_ns(BlockedOn::Kind::Network)), r.resends(),
                     static_cast<unsigned long long>(r.blocked_ns(BlockedOn::Kind::PageFault)));
    const bool ok = !std::ferror(f);
    return std::fclose(f) == 0 && ok ? "" : "cannot write " + path;
}

// Who is blamed for what: one line per holder of a lock, per signal, per
// stretch of waiting for a CPU and per wait for the disk.
// For tools/check_blame.py. Returns an empty string, or what went wrong.
inline std::string write_blame(const std::string &path, const ThreadLedgers &ledgers) {
    std::FILE *f = std::fopen(path.c_str(), "w");
    if (!f) return "cannot create " + path;
    std::fputs("request,kind,begin_ns,end_ns,other_tid,other_name,cpu\n", f);
    const auto row = [f](std::uint64_t id, const char *kind, std::uint64_t begin, std::uint64_t end, const Other &o,
                         int cpu = -1) {
        std::string name = o.name;  // a thread can call itself anything
        std::replace_if(name.begin(), name.end(), [](char c) { return c == ',' || c == '"' || c < ' '; }, '_');
        std::fprintf(f, "%llu,%s,%llu,%llu,%u,%s,%d\n", static_cast<unsigned long long>(id), kind,
                     static_cast<unsigned long long>(begin), static_cast<unsigned long long>(end), o.tid, name.c_str(), cpu);
    };
    for (const RequestLedger &r : ledgers.slow_requests()) {
        for (const Waited &w : r.waits) {
            const char *kind = w.cause == Waited::Cause::Quota    ? "quota"
                               : w.cause == Waited::Cause::Behind ? "behind"
                                                                  : "free";
            row(r.id, kind, w.begin_ns, w.end_ns, w.who, static_cast<int>(w.cpu));
        }
        for (const BlockedOn &b : r.blocks) {
            for (const Held &h : b.held) row(r.id, "held", h.begin_ns, h.end_ns, h.holder);
            if (b.kind == BlockedOn::Kind::Signal) row(r.id, "signal", b.begin_ns, b.end_ns, b.woken_by);
            if (b.kind == BlockedOn::Kind::Network) row(r.id, "network", b.begin_ns, b.end_ns, {0, b.peer});
            if (b.kind == BlockedOn::Kind::PageFault) row(r.id, "page", b.begin_ns, b.end_ns, {});
            if (b.kind == BlockedOn::Kind::Disk) row(r.id, b.device ? "device" : "filesystem", b.begin_ns, b.end_ns, {});
        }
    }
    const bool ok = !std::ferror(f);
    return std::fclose(f) == 0 && ok ? "" : "cannot write " + path;
}

// Prints the result. Returns the process exit status: 0 = trustworthy,
// 3 = the recording cannot be trusted, 4 = it disagrees with the kernel.
//
// With requests, the per-thread tables are left out unless `all_threads` is
// set. The check against the kernel happens either way.
inline int report(const Recording &recording, const Analysis &analysis, double threshold_ms, bool all_threads) {
    const ThreadLedgers &ledgers = analysis.ledgers();
    if (!analysis.first_events().empty()) {
        EventPrinter printer(stdout, recording.target_tgid);
        printer.header();
        for (const autopsy_event &e : analysis.first_events()) printer.print(e);
    }

    const bool has_requests = ledgers.requests() > 0 || ledgers.broken_requests() > 0;
    if (!has_requests || all_threads) print_threads(ledgers);
    const bool agrees = check_threads(ledgers, !has_requests || all_threads);
    if (ledgers.pauses() > 0)
        std::printf("\nCPU quota: the program was paused %llu times, and CPUs it wanted stood still for it for %.3f ms.\n",
                    static_cast<unsigned long long>(ledgers.pauses()), ms(ledgers.paused_cpu_ns()));
    if (ledgers.resends() > 0)
        std::printf("\nNetwork: TCP sent %llu packets again on this program's connections, %llu of them while no thread was\n"
                    "waiting for an answer there.\n",
                    static_cast<unsigned long long>(ledgers.resends()),
                    static_cast<unsigned long long>(ledgers.resends_nobody_waited()));
    if (has_requests) print_requests(ledgers, threshold_ms);

    std::uint64_t unfinished = 0, unbalanced = 0, untrusted = 0, unexplained = 0;
    for (const ThreadLedger &t : ledgers.threads()) {
        unfinished += !t.gone();
        unbalanced += t.accounted_ns() != t.lifetime_ns();
        unexplained += t.waited_ns[0] + t.waited_ns[1] + t.waited_ns[2] != t.runnable_ns;
    }
    for (const RequestLedger &r : ledgers.slow_requests()) untrusted += !r.trusted();

    const ReorderWindow &order = analysis.reorder();
    const auto line = [](const char *what, std::uint64_t count) {
        std::printf("   %-34s %llu\n", what, static_cast<unsigned long long>(count));
    };
    std::printf("\nHealth of this recording (all but the first line should be 0):\n");
    line("events received", analysis.events());
    line("lost: kernel buffer full", recording.lost_in_kernel);
    line("lost: collector queue full", recording.lost_in_queue);
    line("lost: probe skipped by the kernel", recording.probes_skipped);
    line("arrived too late to sort", order.late());
    line("impossible for the thread's state", ledgers.impossible());
    line("about other programs", analysis.foreign());
    line("threads with unexplained waiting", unexplained);
    line("threads whose end was not seen", unfinished);
    line("requests missing a start or end", ledgers.broken_requests());
    line("slow requests not to be trusted", untrusted);
    rusage used{};
    getrusage(RUSAGE_SELF, &used);
    const auto seconds = [](const timeval &t) { return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_usec) / 1e6; };
    std::printf("(Autopsy's own CPU time: %.1f ms, without what its probes cost the program)\n",
                1e3 * (seconds(used.ru_utime) + seconds(used.ru_stime)));
    if (analysis.bystanders() > 0)
        std::printf("(%llu of the events are other programs taking turns on a CPU we waited for)\n",
                    static_cast<unsigned long long>(analysis.bystanders()));
    std::printf("(%llu arrived out of order and were sorted, at most %.1f us apart; clock skew %+.0f ppm)\n",
                static_cast<unsigned long long>(order.out_of_order() - order.late()),
                static_cast<double>(order.worst_ns()) / 1e3, recording.skew_ppm);

    if (recording.lost_anything()) {
        std::printf("INCOMPLETE: events were lost. Do not use these numbers.\n");
        return 3;
    }
    if (order.late() > 0 || ledgers.impossible() > 0 || analysis.foreign() > 0 || unfinished > 0 ||
        unbalanced > 0 || unexplained > 0 || ledgers.broken_requests() > 0 || untrusted > 0 || ledgers.threads().empty() ||
        !skew_acceptable(recording.skew_ppm)) {
        std::printf("INVALID: do not use these numbers.\n");
        return 3;
    }
    if (!agrees) {
        std::printf("DISAGREES with the kernel by more than the limit; see above.\n"
                    "If build/pausecheck reports pauses, the machine was too busy for an exact run.\n");
        return 4;
    }
    return 0;
}

}  // namespace autopsy

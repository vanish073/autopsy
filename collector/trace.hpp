#pragma once

// Writes the slow requests as a trace that the Perfetto UI (ui.perfetto.dev) and
// chrome://tracing open directly: the "trace event" JSON format, one track per
// thread. Each request is a slice with three levels:
//
//   request 1234                                       the whole request
//     on CPU | runnable | blocked | unknown             its intervals, in order
//       waiting for a lock held by thread 17, ...       why: the same words as
//                                                       the text report
//
// Times are in microseconds with three decimals, so every nanosecond survives,
// counted from the start of the first slow request. (A double, which is what
// readers use, cannot hold all digits of the clock's raw value.)

#include <cstdint>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

#include "report.hpp"

namespace autopsy {

// A JSON string, with quotes. A thread can call itself anything.
inline std::string json_text(const std::string &text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char escaped[8];
            std::snprintf(escaped, sizeof escaped, "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
            out += escaped;
        } else {
            out += c;
        }
    }
    return out + "\"";
}

// Nanoseconds as microseconds, exactly: 1234567 -> "1234.567".
inline std::string json_us(std::uint64_t ns) {
    char text[32];
    std::snprintf(text, sizeof text, "%llu.%03llu", static_cast<unsigned long long>(ns / 1000),
                  static_cast<unsigned long long>(ns % 1000));
    return text;
}

class TraceWriter {
public:
    TraceWriter(std::FILE *f, std::uint64_t origin_ns) : f_(f), origin_ns_(origin_ns) {}

    void metadata(const char *what, std::uint32_t tid, const std::string &name) {
        next();
        std::fprintf(f_, "{\"ph\":\"M\",\"pid\":1,\"tid\":%u,\"name\":\"%s\",\"args\":{\"name\":%s}}", tid, what,
                     json_text(name).c_str());
    }

    // A slice; `args` is either empty or JSON members without the braces.
    void slice(std::uint32_t tid, const std::string &name, const char *category, std::uint64_t begin_ns,
               std::uint64_t end_ns, const std::string &args = "") {
        if (end_ns <= begin_ns) return;  // nothing to see, and it would add nothing up
        next();
        std::fprintf(f_, "{\"ph\":\"X\",\"pid\":1,\"tid\":%u,\"name\":%s,\"cat\":\"%s\",\"ts\":%s,\"dur\":%s", tid,
                     json_text(name).c_str(), category, json_us(begin_ns - origin_ns_).c_str(),
                     json_us(end_ns - begin_ns).c_str());
        if (!args.empty()) std::fprintf(f_, ",\"args\":{%s}", args.c_str());
        std::fputs("}", f_);
    }

private:
    void next() {
        std::fputs(first_ ? "\n" : ",\n", f_);
        first_ = false;
    }

    std::FILE *f_;
    std::uint64_t origin_ns_;
    bool first_ = true;
};

// Returns an empty string, or what went wrong.
inline std::string write_trace(const std::string &path, const std::string &program, const ThreadLedgers &ledgers) {
    const std::vector<RequestLedger> &slow = ledgers.slow_requests();
    std::FILE *f = std::fopen(path.c_str(), "w");
    if (!f) return "cannot create " + path;

    std::uint64_t origin = 0;
    for (const RequestLedger &r : slow)
        if (origin == 0 || r.begin_ns < origin) origin = r.begin_ns;
    // Slices are written parent first. Equal start times then nest the right way
    // round: the importer keeps the order of the file for them.
    std::fputs("{\"displayTimeUnit\":\"ns\",\"traceEvents\":[", f);
    TraceWriter out(f, origin);
    out.metadata("process_name", 0, program + " (slow requests, Autopsy)");

    std::unordered_map<std::uint32_t, std::string> names;
    for (const ThreadLedger &t : ledgers.threads()) names[t.inner_tid] = t.name;
    std::unordered_map<std::uint32_t, bool> named;
    for (const RequestLedger &r : slow) {
        if (!named[r.inner_tid]) {
            const auto it = names.find(r.inner_tid);
            out.metadata("thread_name", r.inner_tid,
                         (it == names.end() ? std::string("thread") : it->second) + " " + std::to_string(r.inner_tid));
            named[r.inner_tid] = true;
        }
        std::string flags = std::string("\"trusted\":") + (r.trusted() ? "true" : "false");
        if (r.incomplete) flags += ",\"INCOMPLETE\":\"events were lost while it ran\"";
        if (r.inconsistent || !r.balanced()) flags += ",\"INCONSISTENT\":\"its events contradict each other\"";
        out.slice(r.inner_tid, "request " + std::to_string(r.id), "request", r.begin_ns, r.end_ns,
                  "\"total_ms\":" + json_us(r.total_ns() / 1000) + ",\"mostly\":" + json_text(main_cause(r)) + "," + flags);

        for (const Interval &i : r.intervals) {
            out.slice(r.inner_tid, spent_name(i.as), "state", i.begin_ns, i.end_ns);
            if (i.as == Spent::Blocked && i.why >= 0 && static_cast<std::size_t>(i.why) < r.blocks.size()) {
                for (const Piece &p : pieces_of(r, r.blocks[static_cast<std::size_t>(i.why)]))
                    out.slice(r.inner_tid, p.text, "cause", p.begin_ns, p.end_ns,
                              "\"kind\":" + json_text(p.kind));
            } else if (i.as == Spent::Runnable) {
                // The stretches of this wait, each with one cause.
                for (const Waited &w : r.waits)
                    if (w.begin_ns >= i.begin_ns && w.end_ns <= i.end_ns)
                        out.slice(r.inner_tid, waiting_text(w), "cause", w.begin_ns, w.end_ns,
                                  "\"kind\":" + json_text(waiting_kind(w)) + ",\"cpu\":" + std::to_string(w.cpu));
            }
        }
    }
    std::fputs("\n]}\n", f);
    const bool ok = !std::ferror(f);
    return std::fclose(f) == 0 && ok ? "" : "cannot write " + path;
}

}  // namespace autopsy

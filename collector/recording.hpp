// A recording: everything the kernel sent about one run, plus what is needed to
// judge it. It can be saved and replayed later, without root.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <type_traits>

#include "events.h"

namespace autopsy {

// Not a vector: that copies itself whenever it outgrows its space, which took up
// to 355 ms and made the queue before it overflow (bugs.md, B31).
using EventList = std::deque<autopsy_event>;

struct Recording {
    std::uint32_t target_tgid = 0;
    std::uint64_t lost_in_kernel = 0;  // the ring buffer was full
    std::uint64_t lost_in_queue = 0;   // the collector's own queue was full
    std::uint64_t probes_skipped = 0;  // the kernel refused to run a probe inside itself
    double skew_ppm = 0;               // clock skew over the run
    EventList events;                  // in arrival order

    bool lost_anything() const { return lost_in_kernel || lost_in_queue || probes_skipped; }
};

struct RecordingHeader {
    char magic[8];
    std::uint32_t version;
    std::uint32_t event_size;  // refuses files from a different event layout
    std::uint32_t target_tgid;
    std::uint32_t pad;
    std::uint64_t count;
    std::uint64_t lost_in_kernel, lost_in_queue, probes_skipped;
    double skew_ppm;
};
static_assert(sizeof(RecordingHeader) == 64 && std::is_trivially_copyable_v<RecordingHeader>);

inline constexpr char kRecordingMagic[8] = {'A', 'U', 'T', 'O', 'P', 'S', 'Y', '\n'};
inline constexpr std::uint32_t kRecordingVersion = 7;

// Both return an empty string on success, or what went wrong.
inline std::string save_recording(const std::string &path, const Recording &r) {
    RecordingHeader h{};
    std::memcpy(h.magic, kRecordingMagic, sizeof h.magic);
    h.version = kRecordingVersion;
    h.event_size = sizeof(autopsy_event);
    h.target_tgid = r.target_tgid;
    h.count = r.events.size();
    h.lost_in_kernel = r.lost_in_kernel;
    h.lost_in_queue = r.lost_in_queue;
    h.probes_skipped = r.probes_skipped;
    h.skew_ppm = r.skew_ppm;

    std::FILE *f = std::fopen(path.c_str(), "wb");
    if (!f) return "cannot create " + path;
    bool ok = std::fwrite(&h, sizeof h, 1, f) == 1;
    for (const autopsy_event &e : r.events) ok = ok && std::fwrite(&e, sizeof e, 1, f) == 1;
    ok = std::fclose(f) == 0 && ok;  // a full disk may only show up here
    return ok ? "" : "cannot write " + path;
}

inline std::string load_recording(const std::string &path, Recording &r) {
    std::FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return "cannot open " + path;
    std::string problem;
    RecordingHeader h{};
    if (std::fread(&h, sizeof h, 1, f) != 1 || std::memcmp(h.magic, kRecordingMagic, sizeof h.magic) != 0) {
        problem = path + " is not an Autopsy recording";
    } else if (h.version != kRecordingVersion || h.event_size != sizeof(autopsy_event)) {
        problem = path + " was made by a different version of Autopsy";
    } else {
        r = {h.target_tgid, h.lost_in_kernel, h.lost_in_queue, h.probes_skipped, h.skew_ppm, {}};
        autopsy_event e;
        while (std::fread(&e, sizeof e, 1, f) == 1) r.events.push_back(e);
        // Also catches a file cut short in the middle of a record.
        if (r.events.size() != h.count || std::fgetc(f) != EOF || std::ferror(f) ||
            std::ftell(f) != static_cast<long>(sizeof h + h.count * sizeof e))
            problem = path + " is damaged: expected " + std::to_string(h.count) + " events, found " +
                      std::to_string(r.events.size());
    }
    std::fclose(f);
    return problem;
}

}  // namespace autopsy

// The reorder window, the analysis, and the two-thread pipeline. No root needed.
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <vector>

#include "pipeline.hpp"

namespace {

int failures = 0;

#define CHECK(condition)                                               \
    do {                                                               \
        if (!(condition)) {                                            \
            std::printf("FAILED line %d: %s\n", __LINE__, #condition); \
            failures++;                                                \
        }                                                              \
    } while (0)

constexpr __u32 kProcess = 900;

autopsy_event at(__u64 time, __u32 mark = 0) {
    autopsy_event e{};
    e.time_ns = time;
    e.cpu = mark;
    return e;
}

struct Sorted {
    std::vector<__u64> times;
    std::vector<__u32> marks;
    std::uint64_t late, out_of_order, worst;
};
Sorted sort(const std::vector<autopsy_event> &events, std::uint64_t window) {
    autopsy::ReorderWindow w(window);
    Sorted s;
    const auto keep = [&s](const autopsy_event &e) {
        s.times.push_back(e.time_ns);
        s.marks.push_back(e.cpu);
    };
    for (const autopsy_event &e : events) w.add(e, keep);
    w.finish(keep);
    s.late = w.late();
    s.out_of_order = w.out_of_order();
    s.worst = w.worst_ns();
    return s;
}

void reordering() {
    Sorted s = sort({at(10), at(30), at(20), at(40)}, 15);
    CHECK((s.times == std::vector<__u64>{10, 20, 30, 40}) && s.late == 0 && s.out_of_order == 1 && s.worst == 10);

    // 100 releases 10 (more than 15 older). 5 is then too late: counted, still
    // delivered. 90 is out of order but in time.
    s = sort({at(10), at(100), at(5), at(90)}, 15);
    CHECK((s.times == std::vector<__u64>{10, 5, 90, 100}) && s.late == 1 && s.out_of_order == 2 && s.worst == 95);

    // Equal times keep the order they arrived in.
    s = sort({at(7, 1), at(7, 2), at(7, 3), at(7, 4), at(7, 5)}, 15);
    CHECK((s.marks == std::vector<__u32>{1, 2, 3, 4, 5}) && s.late == 0 && s.out_of_order == 0);

    // Random delays shorter than the window are always repaired completely.
    std::mt19937 random(1);
    std::vector<autopsy_event> events;
    for (__u64 i = 0; i < 100'000; i++) events.push_back(at(1000 + i * 3 + random() % 500));
    s = sort(events, 600);
    bool sorted = s.times.size() == events.size();
    for (std::size_t i = 1; i < s.times.size(); i++) sorted = sorted && s.times[i - 1] <= s.times[i];
    CHECK(sorted && s.late == 0 && s.out_of_order > 1000);
}

// One thread that runs 10, sleeps 10, waits 5, over and over.
std::vector<autopsy_event> busy_thread(int rounds) {
    std::vector<autopsy_event> events;
    const auto make = [&events](autopsy_event_type type, __u64 time, __u32 who, __u32 other, __u32 state) {
        autopsy_event e{};
        e.type = type;
        e.time_ns = time;
        e.task.tid = who;
        e.task.tgid = who;  // the process is 900, the idle thread is 0
        e.other.tid = e.other.tgid = other;
        e.prev_state = state;
        events.push_back(e);
    };
    __u64 t = 1000;
    make(EV_EXEC, t, kProcess, 0, 0);
    for (int i = 0; i < rounds; i++, t += 25) {
        make(EV_SWITCH, t + 10, kProcess, 0, 1);
        make(EV_WAKEUP, t + 20, kProcess, 0, 0);
        make(EV_SWITCH, t + 25, 0, kProcess, 0);
    }
    make(EV_SWITCH, t + 3, kProcess, 0, AUTOPSY_STATE_DEAD);
    return events;
}

void whole_pipeline() {
    constexpr std::uint64_t kRounds = 200'000;
    std::vector<autopsy_event> saved;
    const std::vector<autopsy_event> events = busy_thread(kRounds);
    const auto p = std::make_unique<autopsy::Pipeline<1 << 20>>(3, 0, &saved);
    p->start();
    p->set_target(kProcess);
    for (const autopsy_event &e : events) p->offer(e);
    p->stop();
    CHECK(p->lost() == 0 && saved.size() == events.size());
    CHECK(p->analysis().has_value());
    if (!p->analysis()) return;
    const autopsy::Analysis &a = *p->analysis();
    CHECK(a.events() == events.size() && a.foreign() == 0 && a.first_events().size() == 3);
    CHECK(a.ledgers().impossible() == 0 && a.reorder().late() == 0 && a.ledgers().threads().size() == 1);
    const autopsy::ThreadLedger &t = a.ledgers().threads().at(0);
    CHECK(t.on_cpu_ns == kRounds * 10 + 3 && t.blocked_ns == kRounds * 10 && t.runnable_ns == kRounds * 5);
}

void full_queue_is_counted() {
    // Nobody is reading yet, so only 8 of the 301 events fit.
    const std::vector<autopsy_event> events = busy_thread(100);
    autopsy::Pipeline<8> p(0, 0, nullptr);
    p.set_target(kProcess);
    for (const autopsy_event &e : events) p.offer(e);
    p.start();
    p.stop();
    CHECK(p.lost() == events.size() - 8);
    CHECK(p.analysis() && p.analysis()->events() == 8);
}

void nothing_arrives() {
    autopsy::Pipeline<8> p(0, 0, nullptr);
    p.start();
    p.stop();
    CHECK(p.lost() == 0 && !p.analysis());
}

void foreign_events_are_counted() {
    autopsy::Analysis a(kProcess, 0, 0);
    autopsy_event e{};
    e.type = EV_SWITCH;
    e.task.tid = e.task.tgid = 5;
    e.other.tid = e.other.tgid = 6;
    a.add(e);
    a.finish();
    CHECK(a.foreign() == 1 && a.events() == 1);

    // The same switch is welcome while our thread waits for that CPU.
    autopsy::Analysis b(kProcess, 0, 0);
    autopsy_event born{};
    born.type = EV_NEW;
    born.task.tid = born.task.tgid = kProcess;
    born.queue_cpu = e.cpu = 2;
    b.add(born);
    b.add(e);
    e.cpu = 3;  // but not on another CPU
    b.add(e);
    b.finish();
    CHECK(b.foreign() == 1 && b.bystanders() == 1);
}

}  // namespace

int main() {
    reordering();
    whole_pipeline();
    full_queue_is_counted();
    nothing_arrives();
    foreign_events_are_counted();
    if (failures == 0) std::puts("pipeline_test: ok");
    return failures == 0 ? 0 : 1;
}

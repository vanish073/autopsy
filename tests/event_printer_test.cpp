// Feeds hand-made events to the printer and compares the text. No root needed.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "event_printer.hpp"

namespace {

autopsy_task task(__u32 tid, __u32 tgid, const char *comm) {
    autopsy_task t{};
    t.tid = tid;
    t.tgid = tgid;
    std::snprintf(t.comm, sizeof t.comm, "%s", comm);
    return t;
}

autopsy_event event(autopsy_event_type type, __u64 ms, autopsy_task who, autopsy_task other = {}) {
    autopsy_event e{};
    e.type = type;
    e.time_ns = 5'000'000'000ull + ms * 1'000'000;
    e.cpu = 2;
    e.task = who;
    e.other = other;
    return e;
}

int failures = 0;

void expect(const std::string &output, const char *wanted) {
    if (output.find(wanted) != std::string::npos) return;
    std::fprintf(stderr, "missing: %s\n", wanted);
    failures++;
}

}  // namespace

int main() {
    const autopsy_task a = task(900, 900, "demo"), b = task(901, 900, "demo");
    const autopsy_task idle = task(0, 0, "swapper/2"), bash = task(77, 77, "bash");

    char *text = nullptr;
    std::size_t size = 0;
    std::FILE *out = open_memstream(&text, &size);
    autopsy::EventPrinter p(out, 900);

    autopsy_event e = event(EV_EXEC, 0, a);
    e.inner_tid = 10;
    p.print(e);
    e = event(EV_NEW, 1, b, a);
    e.inner_tid = 11;
    p.print(e);
    e = event(EV_SWITCH, 2, a, b);  // both threads are ours: two lines
    e.runnable = e.preempt = 1;
    p.print(e);
    e = event(EV_SWITCH, 3, b, idle);
    e.prev_state = 0x2001;  // interruptible plus a flag the kernel adds
    e.call.number = 35;     // nanosleep
    p.print(e);
    p.print(event(EV_WAKEUP, 4, b, idle));
    p.print(event(EV_WAKEUP, 4, b, bash));
    p.print(event(EV_WAKEUP, 4, b));
    e = event(EV_SWITCH, 5, b, bash);  // state says asleep, run queue says no
    e.prev_state = 1;
    e.runnable = 1;
    p.print(e);
    e = event(EV_SWITCH, 6, bash, b);
    e.prev_state = 1;
    p.print(e);
    e = event(EV_SWITCH, 7, b, idle);
    e.prev_state = 0x80;
    p.print(e);
    std::fclose(out);
    const std::string s(text, size);
    std::free(text);
    std::fputs(s.c_str(), stdout);

    expect(s, "    1       0.000    2  START        10  ");
    expect(s, "    2       1.000    2  NEW          11  created by our thread 10");
    expect(s, "    3       2.000    2  OFF          10  loses the CPU but still wants to run; CPU goes to our thread 11");
    expect(s, "    3       2.000    2  ON           11  gets the CPU after our thread 10");
    expect(s, "    4       3.000    2  OFF          11  goes to sleep in nanosleep; CPU goes to idle");
    expect(s, "woken by an interrupt (that CPU was idle)");
    expect(s, "woken while bash was running");
    expect(s, "waker unknown");
    expect(s, "    8       5.000    2  OFF          11  loses the CPU but still wants to run; CPU goes to bash");
    expect(s, "    9       6.000    2  ON           11  gets the CPU after bash");
    expect(s, "   10       7.000    2  OFF          11  gone for good; CPU goes to idle");
    if (failures == 0) std::puts("event_printer_test: ok");
    return failures == 0 ? 0 : 1;
}

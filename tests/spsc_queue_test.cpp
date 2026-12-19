// Single-threaded checks of the queue's rules. Stops at the first broken rule.
#include <cstdio>
#include <cstdlib>

#include "spsc_queue.hpp"

namespace {

void check(bool ok, const char *rule) {
    if (!ok) {
        std::printf("FAILED: %s\n", rule);
        std::exit(1);
    }
    std::printf("ok: %s\n", rule);
}

}  // namespace

int main() {
    autopsy::SpscQueue<int, 4> q;
    int out = -1;

    check(!q.try_pop(out) && out == -1, "popping an empty queue returns false and leaves `out` alone");
    check(q.try_push(10), "pushing into an empty queue works");
    check(q.try_pop(out) && out == 10, "the item pushed is the item popped");
    check(!q.try_pop(out), "after that the queue is empty again");

    bool pushed_all = true;
    for (int i = 1; i <= 4; i++) pushed_all = pushed_all && q.try_push(i);
    check(pushed_all, "a queue of 4 really holds 4 items");
    check(!q.try_push(99), "pushing into a full queue returns false");

    bool in_order = true;
    for (int i = 1; i <= 4; i++) in_order = in_order && q.try_pop(out) && out == i;
    check(in_order, "items come out oldest first, and the refused push overwrote nothing");
    check(!q.try_pop(out), "the refused push left nothing behind");

    // Go round the four slots many times, with the queue partly full.
    int next_in = 0, next_out = 0;
    bool survives = true;
    for (int round = 0; round < 1000; round++) {
        for (int i = 0; i < 3; i++) survives = survives && q.try_push(next_in++);
        for (int i = 0; i < 3; i++) survives = survives && q.try_pop(out) && out == next_out++;
    }
    check(survives, "still correct after going round the slots 750 times");

    std::puts("spsc_queue_test: all rules hold");
    return 0;
}

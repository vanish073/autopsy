// A target that makes the scheduler as busy as possible: pairs of threads pass
// one byte back and forth, and go to sleep after every pass. Used to find out
// whether Autopsy loses events under load.
//
//   storm [pairs, default 2] [milliseconds, default 1000]
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

int main(int argc, char **argv) {
    const int pairs = argc > 1 ? std::atoi(argv[1]) : 2;
    const int duration_ms = argc > 2 ? std::atoi(argv[2]) : 1000;
    if (pairs < 1 || pairs > 100 || duration_ms < 1) {
        std::fprintf(stderr, "usage: %s [pairs 1..100] [milliseconds]\n", argv[0]);
        return 2;
    }

    std::atomic<bool> stop{false};
    std::atomic<long> passes{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < pairs; i++) {
        int there[2], back[2];
        if (pipe(there) != 0 || pipe(back) != 0) {
            std::perror("pipe");
            std::_Exit(1);
        }
        threads.emplace_back([&stop, &passes, out = there[1], in = back[0]] {
            char c = 'x';
            long n = 0;
            while (!stop.load(std::memory_order_relaxed) && write(out, &c, 1) == 1 && read(in, &c, 1) == 1) n++;
            close(out);  // tells the partner to finish
            passes += n;
        });
        threads.emplace_back([in = there[0], out = back[1]] {
            char c;
            while (read(in, &c, 1) == 1 && write(out, &c, 1) == 1) {
            }
        });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(duration_ms));
    stop = true;
    for (std::thread &t : threads) t.join();
    std::printf("storm: %d pairs, %ld round trips in %d ms\n", pairs, passes.load(), duration_ms);
    return 0;
}

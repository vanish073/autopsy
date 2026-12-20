// A noisy neighbour: keeps chosen CPUs busy with work that helps nobody.
//
//   build/hog --cpus 2,3 --seconds 10
//
// One thread per CPU, tied to it and named after it ("hog-2"). So whoever is
// stuck behind a hog on CPU 2 must be told "hog-2" and nothing else.

#include <pthread.h>
#include <sched.h>
#include <time.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

double now_s() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<double>(t.tv_sec) + static_cast<double>(t.tv_nsec) / 1e9;
}

void burn(int cpu, double until) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) {
        std::fprintf(stderr, "hog: cannot use CPU %d\n", cpu);
        std::exit(1);
    }
    pthread_setname_np(pthread_self(), ("hog-" + std::to_string(cpu)).c_str());
    volatile unsigned sink = 0;
    while (now_s() < until)
        for (int i = 0; i < 20000; i++) sink = sink + 1;
}

}  // namespace

int main(int argc, char **argv) {
    std::vector<int> cpus;
    double seconds = 0;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--seconds") == 0) seconds = std::atof(argv[i + 1]);
        if (std::strcmp(argv[i], "--cpus") == 0)
            for (char *p = std::strtok(argv[i + 1], ","); p; p = std::strtok(nullptr, ",")) cpus.push_back(std::atoi(p));
    }
    if (cpus.empty() || !(seconds > 0 && seconds <= 600)) {
        std::fprintf(stderr, "usage: %s --cpus 2,3 --seconds 10\n", argv[0]);
        return 2;
    }
    const double until = now_s() + seconds;
    std::vector<std::thread> threads;
    for (const int cpu : cpus) threads.emplace_back(burn, cpu, until);
    for (std::thread &t : threads) t.join();
}

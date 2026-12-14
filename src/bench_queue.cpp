#include "tick.hpp"     // 必须在 ring.hpp 之前
#include "ring.hpp"
#include <thread>
#include <vector>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>

constexpr size_t CAP = 4096;
constexpr int NREAD  = 3;
constexpr int WARMUP = 20000;
constexpr int TOTAL  = 500000;
constexpr uint64_t RETRY_MAX = 1000;   // warmup/单次 push 重试上限，防错误版死循环

template <class Ring> static void bench(const char* name) {
    Ring ring;
    std::atomic<bool> stop{false};
    std::vector<std::thread> rts;
    for (int i = 0; i < NREAD; ++i) {
        rts.emplace_back([&, i] {
            AStockTick b[64];
            while (!stop.load(std::memory_order_relaxed)) ring.poll(i, b, 64);
        });
    }

    AStockTick t{};
    // warmup：带重试上限，推不进去就放弃，不死磕（relax 版会在此暴露问题）
    for (int i = 0; i < WARMUP; ++i) {
        uint64_t retry = 0;
        while (!ring.push(t) && ++retry < RETRY_MAX) {}
    }

    auto t0 = std::chrono::steady_clock::now();
    uint64_t drop = 0;
    for (int i = 0; i < TOTAL; ++i) if (!ring.push(t)) ++drop;
    auto t1 = std::chrono::steady_clock::now();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    stop.store(true);
    for (auto& th : rts) th.join();

    double sec = std::chrono::duration<double>(t1 - t0).count();
    if (sec <= 0) sec = 1e-9;
    printf("%-12s push=%d  %.2f Mops/s  avg=%.1f ns/op  drop=%llu\n",
           name, TOTAL, (TOTAL / sec) / 1e6, sec * 1e9 / TOTAL,
           (unsigned long long)drop);
}

int main(int, char**) {
    puts("== SWMR ring benchmark (1 writer, 3 readers) ==");
    bench<BroadcastRing<AStockTick, CAP, NREAD, false>>("ring(acq/rel)");
    bench<BroadcastRing<AStockTick, CAP, NREAD, true>> ("ring(nopad) ");
    bench<RelaxedRing<AStockTick, CAP, NREAD>>          ("ring(relax) ");
    bench<MutexRing<AStockTick, CAP, NREAD>>            ("ring(mutex) ");
    return 0;
}

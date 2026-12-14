#include "tick.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

int main(int argc, char** argv) {
    const char* out  = (argc > 1) ? argv[1] : "tick.log";
    int n            = (argc > 2) ? atoi(argv[2]) : 20000;
    int nsym         = (argc > 3) ? atoi(argv[3]) : 20;
    const char* only = (argc > 4) ? argv[4] : "";   // 若给定，所有 tick 用此合约（如 TEST）
    if (n <= 0) n = 1;
    if (nsym <= 0) nsym = 1;

    FILE* f = fopen(out, "wb");
    if (!f) { perror("fopen"); return 1; }

    std::mt19937 rng(12345);
    std::normal_distribution<double> noise(0.0, 0.002);

    std::vector<std::string> syms;
    for (int i = 0; i < nsym; ++i) {
        char b[8]; std::snprintf(b, sizeof(b), "60%04d", i);
        syms.emplace_back(only[0] ? only : b);
    }

    std::vector<double> px(nsym, 10.0);
    std::vector<uint64_t> vol(nsym, 0);
    uint64_t ts = 1'700'000'000'000'000ULL;

    for (int i = 0; i < n; ++i) {
        int s = i % nsym;
        double drift = ((i / 500) % 2 == 0) ? 0.0008 : -0.0008;
        px[s] += drift + noise(rng);
        if (px[s] < 1.0) px[s] = 1.0;
        vol[s] += 100 + (uint64_t)(rng() % 500);
        ts += 100'000 + (rng() % 200'000);

        AStockTick t{};
        std::strncpy(t.code, syms[s].c_str(), sizeof(t.code) - 1);
        t.ts_us = ts; t.last_price = px[s];
        t.bid1 = px[s] - 0.01; t.ask1 = px[s] + 0.01;
        t.volume = vol[s];
        if (fwrite(&t, sizeof(t), 1, f) != 1) { perror("fwrite"); fclose(f); return 1; }
    }
    fclose(f);
    printf("generated %d ticks, %d symbols -> %s (code=%s)\n", n, nsym, out, only[0] ? only : "60xxxx");
    return 0;
}

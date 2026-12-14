#include "tick.hpp"
#include "ring.hpp"
#include "tick_log.hpp"
#include "strategy.hpp"
#include "ipc.hpp"

#include <thread>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <csignal>
#include <unordered_set>

#ifdef HAVE_CTP
#include "ctp_gateway.hpp"
#endif

constexpr size_t CAP  = 65536;
constexpr int    NRD  = 3;      // 0:落盘 1:策略 2:统计
using RingOk   = BroadcastRing<AStockTick, CAP, NRD, /*NoPad=*/false>;
using RingNoPad= BroadcastRing<AStockTick, CAP, NRD, /*NoPad=*/true>;
using RingMutex= MutexRing<AStockTick, CAP, NRD>;
using RingRelax= RelaxedRing<AStockTick, CAP, NRD>;

static RingOk      g_ring;
static RingNoPad   g_ring_np;
static RingMutex   g_ring_mu;
static RingRelax   g_ring_rx;
static int         g_mode = 0;   // 0=ring 1=nopad 2=relaxed 3=mutex

static std::atomic<bool> g_run{true};
static std::atomic<uint64_t> g_pushed{0}, g_dropped{0};

static void on_sig(int) { g_run.store(false); }
static uint64_t now_us() {
    using namespace std::chrono;
    return (uint64_t)duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

static bool ring_push(const AStockTick& t) {
    bool ok = false;
    switch (g_mode) {
        case 1: ok = g_ring_np.push(t); break;
        case 2: ok = g_ring_rx.push(t);  break;
        case 3: ok = g_ring_mu.push(t);  break;
        default: ok = g_ring.push(t);    break;
    }
    if (ok) g_pushed.fetch_add(1, std::memory_order_relaxed);
    else    g_dropped.fetch_add(1, std::memory_order_relaxed);
    return ok;
}

static size_t ring_poll(int id, AStockTick* out, size_t max) {
    switch (g_mode) {
        case 1: return g_ring_np.poll(id, out, max);
        case 2: return g_ring_rx.poll(id, out, max);
        case 3: return g_ring_mu.poll(id, out, max);
        default:return g_ring.poll(id, out, max);
    }
}

static void strategy_worker(ipc::Client* cli, const std::string& sig_file) {
    StrategyRouter router;
    std::vector<AStockTick> batch(256);
    uint64_t signals = 0;
    FILE* fp = sig_file.empty() ? nullptr : fopen(sig_file.c_str(), "w");

    while (g_run.load(std::memory_order_relaxed)) {
        size_t n = ring_poll(1, batch.data(), batch.size());
        if (n == 0) { std::this_thread::sleep_for(std::chrono::microseconds(100)); continue; }
        for (size_t i = 0; i < n; ++i) {
            TradeSignalMsg msg;
            if (router.on_tick(batch[i], msg)) {
                ++signals;
                char c8[9] = {0}; std::memcpy(c8, msg.code, 8);
                printf("[SIGNAL] seq=%llu %s %s price=%.3f qty=%llu ts=%llu\n",
                       (unsigned long long)msg.seq,
                       msg.type == SIGNAL_BUY ? "BUY" : "SELL", c8,
                       msg.price, (unsigned long long)msg.qty,
                       (unsigned long long)batch[i].ts_us);
                if (fp) fprintf(fp, "%llu %d %s %.3f %llu %llu\n",
                                (unsigned long long)msg.seq, msg.type, c8,
                                msg.price, (unsigned long long)msg.qty,
                                (unsigned long long)batch[i].ts_us);
                if (cli) cli->send(msg);
            }
        }
    }
    printf("[strategy] total signals = %llu (saved to %s)\n",
           (unsigned long long)signals, sig_file.empty() ? "-" : sig_file.c_str());
    if (fp) fclose(fp);
}

static void writer_worker(const std::string& log, const std::string& idx) {
    TickLogWriter w;
    try { w.open(log, idx); } catch (const std::exception& e) { fprintf(stderr, "%s\n", e.what()); return; }
    std::vector<AStockTick> batch(512);
    while (g_run.load(std::memory_order_relaxed)) {
        size_t n = ring_poll(0, batch.data(), batch.size());
        if (n == 0) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); continue; }
        for (size_t i = 0; i < n; ++i) w.append(batch[i]);
        w.flush();                                  // 只 write，靠 page cache
    }
    w.sync();                                       // 退出前 fsync
}

static void stats_worker() {
    uint64_t last = 0;
    while (g_run.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        uint64_t p = g_pushed.load();
        printf("[stats] pushed=%llu (+%llu/s) dropped=%llu\n",
               (unsigned long long)p, (unsigned long long)(p - last),
               (unsigned long long)g_dropped.load());
        last = p;
    }
}

static int run_replay(const std::string& path, double speed,
                      const std::string& sock, const std::string& sig_file) {
    ipc::Client cli;
    bool use_ipc = !sock.empty();
    if (use_ipc && !cli.connect_to(sock, 3000)) { fprintf(stderr, "connect failed\n"); use_ipc = false; }

    std::thread ts(strategy_worker, use_ipc ? &cli : nullptr, sig_file);
    std::thread tst(stats_worker);

    TickLogReader rd;
    if (!rd.open(path)) { fprintf(stderr, "open %s failed\n", path.c_str()); return 1; }

    AStockTick t{};
    uint64_t base = 0, count = 0;
    auto wall0 = std::chrono::steady_clock::now();
    bool first = true;

    while (g_run.load() && rd.next(t)) {
        if (first) { base = t.ts_us; wall0 = std::chrono::steady_clock::now(); first = false; }
        uint64_t delta = (t.ts_us > base) ? (t.ts_us - base) : 0;
        auto target = wall0 + std::chrono::microseconds((int64_t)(delta / speed));
        auto now = std::chrono::steady_clock::now();
        if (target > now) std::this_thread::sleep_until(target);
        ring_push(t);
        ++count;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    g_run.store(false);
    printf("[replay] pushed %llu ticks\n", (unsigned long long)count);
    ts.join(); tst.join();
    return 0;
}

static int run_online(const std::string& sock, const std::string& log, const std::string& idx) {
    ipc::Client cli;
    bool use_ipc = !sock.empty();
    if (use_ipc && !cli.connect_to(sock, 3000)) { fprintf(stderr, "connect failed\n"); use_ipc = false; }

    std::thread tw(writer_worker, log, idx);
    std::thread ts(strategy_worker, use_ipc ? &cli : nullptr, std::string());
    std::thread tst(stats_worker);

#ifdef HAVE_CTP
    const char* insts[] = { (char*)"600000" };
    MdGateway md([](const AStockTick& t) { ring_push(t); });
    md.start("tcp://md.openctp.cn:30011", insts, 1);
    while (g_run.load()) std::this_thread::sleep_for(std::chrono::milliseconds(200));
    md.stop();
#else
    fprintf(stderr, "no CTP: built without HAVE_CTP. use --replay instead.\n");
    while (g_run.load()) std::this_thread::sleep_for(std::chrono::milliseconds(200));
#endif
    g_run.store(false);
    tw.join(); ts.join(); tst.join();
    return 0;
}

int main(int argc, char** argv) {
    std::signal(SIGINT, on_sig); std::signal(SIGTERM, on_sig);

    bool is_replay = false;
    std::string replay, sock = "/tmp/strategy_sock", log = "tick.log", idx = "index.idx";
    std::string sig_file;
    double speed = 1.0;
    const char* mode = "ring";

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](const char* n) { return i + 1 < argc ? argv[++i] : ""; };
        if      (a == "--replay") { replay = need(""); is_replay = true; }
        else if (a == "--speed")  { speed  = atof(need("")); }
        else if (a == "--sock")   { sock   = need(""); }
        else if (a == "--no-ipc") { sock.clear(); }
        else if (a == "--log")    { log    = need(""); }
        else if (a == "--idx")    { idx    = need(""); }
        else if (a == "--sig-out"){ sig_file = need(""); }
        else if (a == "--mode")   { mode   = need(""); }
    }

    if      (!strcmp(mode, "nopad"))   g_mode = 1;
    else if (!strcmp(mode, "relaxed")) g_mode = 2;
    else if (!strcmp(mode, "mutex"))   g_mode = 3;

    if (speed <= 0) speed = 1.0;
    return is_replay ? run_replay(replay, speed, sock, sig_file)
                     : run_online(sock, log, idx);
}
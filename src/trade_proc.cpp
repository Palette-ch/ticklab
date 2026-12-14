#include "tick.hpp"
#include "ipc.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <csignal>
#include <thread>
#include <chrono>

#ifdef HAVE_CTP
#include "ctp_gateway.hpp"
#endif

static volatile bool g_run = true;
static void on_sig(int) { g_run = false; }

int main(int argc, char** argv) {
    setbuf(stdout, NULL);   // 关缓冲，printf 立刻刷屏
    std::signal(SIGINT, on_sig);
    std::signal(SIGTERM, on_sig);
    std::string sock = "/tmp/strategy_sock";
    bool dry = false, use_ctp = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&]() { return i + 1 < argc ? argv[++i] : ""; };
        if      (a == "--sock")   { sock = need(); }
        else if (a == "--dry-run"){ dry = true; }
        else if (a == "--ctp")    { use_ctp = true; }
    }

    ipc::Server srv;
    if (!srv.listen_on(sock)) { perror("listen"); return 1; }
    printf("[trade] listening on %s\n", sock.c_str());

#ifdef HAVE_CTP
    TraderGateway trader;
    bool ctp_on = (use_ctp && !dry && trader.start("tcp://trading.openctp.cn:30001"));
    if (use_ctp && !dry && !ctp_on) {
        fprintf(stderr, "[trade] CTP login failed, fallback dry-run\n");
        dry = true;
    }
#endif

    TradeSignalMsg m{};
    // 关键修复：外层循环可反复 accept。quote_proc 回放结束断开后，
    // CTP 模式下进程保持存活，继续接收异步成交回报（OnRtnOrder/OnRtnTrade），
    // 不再一断连就 return 导致回报来不及打印。
    while (g_run) {
        if (!srv.accept_one()) {
#ifdef HAVE_CTP
            if (ctp_on) { std::this_thread::sleep_for(std::chrono::milliseconds(200)); continue; }
#endif
            break;
        }
        printf("[trade] quote_proc connected (dry=%d ctp=%d)\n", dry, use_ctp);
        while (g_run && srv.recv_msg(m)) {
            char c8[9] = {0}; std::memcpy(c8, m.code, 8);
            printf("[trade] seq=%llu %s %s price=%.3f qty=%llu\n",
                   (unsigned long long)m.seq,
                   m.type == SIGNAL_BUY ? "BUY" : "SELL", c8, m.price,
                   (unsigned long long)m.qty);
#ifdef HAVE_CTP
            if (!dry && use_ctp && !trader.place(m))
                fprintf(stderr, "[trade] place failed seq=%llu\n", (unsigned long long)m.seq);
#endif
        }
        // 客户端断开：CTP 模式保持进程，等成交回报；非 CTP 直接结束
#ifdef HAVE_CTP
        if (ctp_on) {
            printf("[trade] client disconnected, keep alive for CTP fills (Ctrl+C to quit)\n");
            srv.close_all();
            continue;
        }
#endif
        break;
    }

    // CTP 模式下退出前留时间给最后的异步回报排空
#ifdef HAVE_CTP
    if (ctp_on) std::this_thread::sleep_for(std::chrono::seconds(3));
#endif
    printf("[trade] exit\n");
    return 0;
}

#pragma once
#include "tick.hpp"
#include <deque>
#include <unordered_map>
#include <cstring>
#include <string>

// 5 秒成交量加权均线突破策略。窗口滑动只由 tick.ts_us 驱动 → 可复现。
class VwapStrategy {
public:
struct Config {
        uint64_t window_us;
        double   threshold;
        uint64_t cooldown_us;
        uint64_t qty;
        Config(uint64_t w = 5'000'000, double t = 0.001,
               uint64_t c = 1'000'000, uint64_t q = 100)
            : window_us(w), threshold(t), cooldown_us(c), qty(q) {}
    };
    explicit VwapStrategy(Config c = Config{}) : cfg_(c) {}

    bool on_tick(const AStockTick& t, TradeSignalMsg& out) {
        uint64_t delta = 0;
        if (has_prev_) delta = (t.volume >= prev_vol_) ? (t.volume - prev_vol_) : 0;
        prev_vol_ = t.volume; has_prev_ = true;

        win_.push_back(Item{t.ts_us, t.last_price, delta});
        sum_pv_ += t.last_price * (double)delta;
        sum_v_  += (double)delta;

        const uint64_t left = (t.ts_us > cfg_.window_us) ? (t.ts_us - cfg_.window_us) : 0;
        while (!win_.empty() && win_.front().ts_us < left) {
            sum_pv_ -= win_.front().price * (double)win_.front().vol;
            sum_v_  -= (double)win_.front().vol;
            win_.pop_front();
        }
        if (sum_v_ <= 0.0) return false;

        const double avg = sum_pv_ / sum_v_;
        const double px  = t.last_price;
        const int dir = holding_
            ? ((px < avg - cfg_.threshold) ? SIGNAL_SELL : 0)
            : ((px > avg + cfg_.threshold) ? SIGNAL_BUY  : 0);
        if (dir == 0) return false;
        if (dir == last_dir_ && t.ts_us - last_sig_ts_ < cfg_.cooldown_us) return false;

        holding_ = (dir == SIGNAL_BUY);
        last_dir_ = dir; last_sig_ts_ = t.ts_us;

        std::memset(&out, 0, sizeof(out));
        out.seq = ++seq_;
        out.type = dir;
        std::memcpy(out.code, t.code, sizeof(out.code));
        out.price = px;
        out.qty = cfg_.qty;
        return true;
    }

private:
    struct Item { uint64_t ts_us; double price; uint64_t vol; };
    Config cfg_;
    std::deque<Item> win_;
    double sum_pv_ = 0, sum_v_ = 0;
    uint64_t prev_vol_ = 0;
    bool has_prev_ = false, holding_ = false;
    int last_dir_ = 0;
    uint64_t last_sig_ts_ = 0, seq_ = 0;
};

// 多标的（课题要求自选 20 只）：按 code 分派到独立状态机
class StrategyRouter {
public:
    bool on_tick(const AStockTick& t, TradeSignalMsg& out) {
        std::string key(t.code, ::strnlen(t.code, sizeof(t.code)));
        auto it = strat_.find(key);
        if (it == strat_.end()) it = strat_.emplace(key, VwapStrategy{}).first;
        return it->second.on_tick(t, out);
    }
private:
    std::unordered_map<std::string, VwapStrategy> strat_;
};

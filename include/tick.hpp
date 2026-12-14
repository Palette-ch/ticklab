#pragma once
#include <cstdint>
#include <cstring>

#pragma pack(push, 1)
struct AStockTick {
    char     code[8];      // "600000"，1 字节对齐避免填充
    uint64_t ts_us;        // 微秒时间戳（回放唯一时间源）
    double   last_price;
    double   bid1;
    double   ask1;
    uint64_t volume;       // 当日累计成交量
};
#pragma pack(pop)
static_assert(sizeof(AStockTick) == 48, "AStockTick layout changed");

enum SignalType : int32_t { SIGNAL_BUY = 1, SIGNAL_SELL = 2 };

#pragma pack(push, 1)
struct TradeSignalMsg {
    uint64_t seq;
    int32_t  type;
    char     code[8];
    double   price;
    uint64_t qty;
};
#pragma pack(pop)
static_assert(sizeof(TradeSignalMsg) == 36, "TradeSignalMsg layout changed");

#pragma pack(push, 1)
struct IndexRec { uint64_t ts_us; uint64_t offset; };
#pragma pack(pop)
static_assert(sizeof(IndexRec) == 16, "IndexRec layout changed");
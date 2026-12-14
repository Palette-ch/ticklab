#pragma once
#include "tick.hpp"
#include <cstring>
#include <cstdio>
#include <string>
#include <thread>
#include <atomic>
#include "ThostFtdcMdApi.h"
#include "ThostFtdcTraderApi.h"

// ==== 7x24 环境账号（TTS 版 CTPAPI）====
static const char* CTP_BROKER = "";          // TTS 不校验 BrokerID，留空
static const char* CTP_USER   = "*****";     // 7x24 账号
static const char* CTP_PASS   = "123456";

inline uint64_t now_us_approx() {
    using namespace std::chrono;
    return (uint64_t)duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
}

class MdGateway : public CThostFtdcMdSpi {
public:
    using Cb = void(*)(const AStockTick&);
    explicit MdGateway(Cb cb) : cb_(cb) {}
    void start(const std::string& front, const char** insts, int n) {
        api_ = CThostFtdcMdApi::CreateFtdcMdApi("./md_flow/");
        api_->RegisterSpi(this);
        api_->RegisterFront((char*)front.c_str());
        api_->Init();
        insts_ = insts; ninst_ = n;
        for (int i = 0; i < 15 && !ready_.load(); ++i)
            std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    void stop() { if (api_) { api_->RegisterSpi(nullptr); api_->Release(); api_ = nullptr; } }
    void OnFrontConnected() override {
        printf("[md] OnFrontConnected\n");
        CThostFtdcReqUserLoginField req{};
        std::strncpy(req.UserID,  CTP_USER, sizeof(req.UserID) - 1);
        std::strncpy(req.Password,CTP_PASS, sizeof(req.Password) - 1);
        api_->ReqUserLogin(&req, ++rid_);
    }
    void OnRspUserLogin(CThostFtdcRspUserLoginField* p, CThostFtdcRspInfoField* info, int, bool) override {
        printf("[md] OnRspUserLogin ErrorID=%d msg=%s\n",
               info ? info->ErrorID : -1, info ? info->ErrorMsg : "(null)");
        if (info && info->ErrorID != 0) return;
        ready_.store(true);
        if (ninst_ > 0) api_->SubscribeMarketData((char**)insts_, ninst_);
    }
    void OnRtnDepthMarketData(CThostFtdcDepthMarketDataField* d) override {
        if (!d || !cb_) return;
        AStockTick t{};
        std::strncpy(t.code, d->InstrumentID, sizeof(t.code) - 1);
        t.ts_us = now_us_approx();
        t.last_price = d->LastPrice; t.bid1 = d->BidPrice1; t.ask1 = d->AskPrice1;
        t.volume = (uint64_t)d->Volume;
        cb_(t);
    }
private:
    CThostFtdcMdApi* api_ = nullptr; Cb cb_; int rid_ = 0;
    const char** insts_ = nullptr; int ninst_ = 0;
    std::atomic<bool> ready_{false};
};

class TraderGateway : public CThostFtdcTraderSpi {
public:
    bool start(const std::string& front) {
        api_ = CThostFtdcTraderApi::CreateFtdcTraderApi("./td_flow/");
        api_->RegisterSpi(this);
        api_->RegisterFront((char*)front.c_str());
        api_->SubscribePrivateTopic(THOST_TERT_QUICK);
        api_->SubscribePublicTopic(THOST_TERT_QUICK);
        api_->Init();
        for (int i = 0; i < 30 && !logged_in_.load(); ++i)
            std::this_thread::sleep_for(std::chrono::seconds(1));
        return logged_in_.load();
    }
    bool place(const TradeSignalMsg& m) {
        if (!logged_in_.load()) return false;
        CThostFtdcInputOrderField req{};
        std::strncpy(req.BrokerID,    CTP_BROKER, sizeof(req.BrokerID) - 1);
        std::strncpy(req.InvestorID,  CTP_USER,   sizeof(req.InvestorID) - 1);
        std::strncpy(req.UserID,      CTP_USER,   sizeof(req.UserID) - 1);
        std::strncpy(req.InstrumentID, m.code,    sizeof(req.InstrumentID) - 1);
        std::snprintf(req.OrderRef, sizeof(req.OrderRef), "%d", ++oref_);
        req.OrderPriceType      = THOST_FTDC_OPT_LimitPrice;
        req.Direction           = (m.type == SIGNAL_BUY) ? THOST_FTDC_D_Buy : THOST_FTDC_D_Sell;
        req.CombOffsetFlag[0]   = (m.type == SIGNAL_BUY) ? THOST_FTDC_OF_Open : THOST_FTDC_OF_Close;
        req.CombHedgeFlag[0]    = THOST_FTDC_HF_Speculation;
        req.LimitPrice = (double)(int)(m.price + 0.5);          // 整数价位
        req.VolumeTotalOriginal = (int)m.qty;
        req.TimeCondition       = THOST_FTDC_TC_GFD;
        req.VolumeCondition     = THOST_FTDC_VC_AV;
        req.MinVolume           = 1;
        req.ContingentCondition = THOST_FTDC_CC_Immediately;
        req.ForceCloseReason    = THOST_FTDC_FCC_NotForceClose;
        int r = api_->ReqOrderInsert(&req, ++rid_);
        printf("[ctp] ReqOrderInsert %s ret=%d\n", m.code, r);
        return r == 0;
    }
    void OnFrontConnected() override {
        printf("[td] OnFrontConnected\n");
        CThostFtdcReqUserLoginField req{};
        std::strncpy(req.BrokerID, CTP_BROKER, sizeof(req.BrokerID) - 1);
        std::strncpy(req.UserID,   CTP_USER,   sizeof(req.UserID) - 1);
        std::strncpy(req.Password, CTP_PASS,   sizeof(req.Password) - 1);
        api_->ReqUserLogin(&req, ++rid_);
    }
    void OnRspUserLogin(CThostFtdcRspUserLoginField* p, CThostFtdcRspInfoField* info, int, bool) override {
        printf("[td] OnRspUserLogin ErrorID=%d msg=%s\n",
               info ? info->ErrorID : -1, info ? info->ErrorMsg : "(null)");
        if (info && info->ErrorID != 0) return;
        if (p) { trading_day_ = p->TradingDay; front_id_ = std::to_string(p->FrontID);
                 session_id_ = std::to_string(p->SessionID); }
        CThostFtdcSettlementInfoConfirmField cf{};
        std::strncpy(cf.BrokerID,    CTP_BROKER, sizeof(cf.BrokerID) - 1);
        std::strncpy(cf.InvestorID,  CTP_USER,   sizeof(cf.InvestorID) - 1);
        std::strncpy(cf.ConfirmDate, trading_day_.c_str(), sizeof(cf.ConfirmDate) - 1);
        api_->ReqSettlementInfoConfirm(&cf, ++rid_);
    }
    void OnRspSettlementInfoConfirm(CThostFtdcSettlementInfoConfirmField*, CThostFtdcRspInfoField* info, int, bool) override {
        printf("[td] OnRspSettlementInfoConfirm ErrorID=%d\n", info ? info->ErrorID : -1);
        logged_in_.store(true);
    }
    void OnRtnOrder(CThostFtdcOrderField* o) override {
        printf("[ctp] OnRtnOrder %s status=%c msg=%s\n", o->InstrumentID, o->OrderStatus, o->StatusMsg);
    }
    void OnRtnTrade(CThostFtdcTradeField* t) override {
        printf("[ctp] OnRtnTrade %s vol=%d px=%.3f\n", t->InstrumentID, t->Volume, t->Price);
    }
    void OnRspOrderInsert(CThostFtdcInputOrderField* o, CThostFtdcRspInfoField* info, int, bool) override {
        printf("[ctp] OnRspOrderInsert %s ErrorID=%d msg=%s\n",
               o ? o->InstrumentID : "?", info ? info->ErrorID : -1,
               info ? info->ErrorMsg : "(null)");
    }
    void OnErrRtnOrderInsert(CThostFtdcInputOrderField* o, CThostFtdcRspInfoField* info) override {
        printf("[ctp] OnErrRtnOrderInsert %s ErrorID=%d msg=%s\n",
               o ? o->InstrumentID : "?", info ? info->ErrorID : -1, info ? info->ErrorMsg : "(null)");
    }
private:
    CThostFtdcTraderApi* api_ = nullptr;
    std::atomic<bool> logged_in_{false};
    int rid_ = 0, oref_ = 0;
    std::string trading_day_, front_id_, session_id_;
};

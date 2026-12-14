#pragma once
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <vector>
#include <mutex>
#include <chrono>

// 广播式 SWMR：每个读者独立游标，各自看到全部数据。
// NoPad = 让 head/tail 挤在同一缓存行，用于伪共享对照实验。
template <class T, size_t CAP, int NREAD, bool NoPad = false>
class BroadcastRing {
    static_assert(CAP >= 2 && (CAP & (CAP - 1)) == 0, "CAP must be power of 2");
    static_assert(NREAD >= 1, "need >= 1 reader");

public:
    bool push(const T& v) {
        const uint64_t t = tail_.load(std::memory_order_relaxed);
        uint64_t minc = UINT64_MAX;
        for (int i = 0; i < NREAD; ++i) {
            const uint64_t c = cursor_[i].v.load(std::memory_order_acquire);
            if (c < minc) minc = c;
        }
        if (t - minc >= CAP) return false;          // 满则丢弃
        buf_[t & MASK] = v;
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }

    size_t poll(int id, T* out, size_t max) {
        uint64_t c = cursor_[id].v.load(std::memory_order_relaxed);
        const uint64_t t = tail_.load(std::memory_order_acquire);  // 与 push 的 release 配对
        size_t n = 0;
        while (c < t && n < max) out[n++] = buf_[c & MASK], ++c;
        if (n) cursor_[id].v.store(c, std::memory_order_release);
        return n;
    }

    uint64_t pending(int id) const {
        return tail_.load(std::memory_order_acquire) -
               cursor_[id].v.load(std::memory_order_acquire);
    }

private:
    static constexpr size_t MASK = CAP - 1;
    struct Cursor { std::atomic<uint64_t> v{0}; };

    // NoPad=true 时去掉 alignas，让 tail 与 cursor 落入同一缓存行 → 伪共享
    typename std::conditional<NoPad,
        std::atomic<uint64_t>,
        alignas(64) std::atomic<uint64_t>>::type tail_{0};

    Cursor cursor_[NREAD];
    alignas(64) T buf_[CAP];
};

// ============ 对照：pthread_mutex 版本（同样的广播语义） ============
template <class T, size_t CAP, int NREAD>
class MutexRing {
    static constexpr size_t MASK = CAP - 1;
public:
    bool push(const T& v) {
        std::lock_guard<std::mutex> lk(m_);
        uint64_t minc = UINT64_MAX;
        for (int i = 0; i < NREAD; ++i) if (cursor_[i] < minc) minc = cursor_[i];
        if (tail_ - minc >= CAP) return false;
        buf_[tail_ & MASK] = v;
        ++tail_;
        return true;
    }
    size_t poll(int id, T* out, size_t max) {
        std::lock_guard<std::mutex> lk(m_);
        size_t n = 0;
        while (cursor_[id] < tail_ && n < max) out[n++] = buf_[cursor_[id]++ & MASK];
        return n;
    }
private:
    uint64_t tail_ = 0;
    uint64_t cursor_[NREAD] = {0};
    alignas(64) T buf_[CAP];
    std::mutex m_;
};

// ============ 错误版本：只用 relaxed，故意不加同步（观察脏读） ============
// 注意：relaxed 无可见性保证，读者可能长时间读不到 tail 更新，
// 故 push/poll 均加自旋上限兜底，避免把整个 bench 进程挂死。
template <class T, size_t CAP, int NREAD>
class RelaxedRing {
    static constexpr size_t MASK = CAP - 1;
public:
    bool push(const T& v) {
        uint64_t t = tail_.load(std::memory_order_relaxed);
        uint64_t minc = UINT64_MAX;
        for (int i = 0; i < NREAD; ++i) {
            uint64_t c = cursor_[i].load(std::memory_order_relaxed);
            if (c < minc) minc = c;
        }
        if (t - minc >= CAP) return false;   // 满则立即丢弃，不自旋
        buf_[t & MASK] = v;
        tail_.store(t + 1, std::memory_order_relaxed);
        return true;
    }
    size_t poll(int id, T* out, size_t max) {
        uint64_t c = cursor_[id].load(std::memory_order_relaxed);
        uint64_t t = tail_.load(std::memory_order_relaxed);
        if (c >= t) return 0;                // 空则立即返回，不自旋
        size_t n = 0;
        while (c < t && n < max) out[n++] = buf_[c & MASK], ++c;
        if (n) cursor_[id].store(c, std::memory_order_relaxed);
        return n;
    }
private:
    alignas(64) std::atomic<uint64_t> tail_{0};
    alignas(64) std::atomic<uint64_t> cursor_[NREAD];
    alignas(64) T buf_[CAP];
};

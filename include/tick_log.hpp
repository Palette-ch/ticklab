#pragma once
#include "tick.hpp"
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <stdexcept>

namespace detail {
inline bool write_all(int fd, const char* p, size_t n) {
    while (n > 0) {
        ssize_t w = ::write(fd, p, n);
        if (w < 0) { if (errno == EINTR) continue; return false; }
        p += w; n -= (size_t)w;
    }
    return true;
}
}

// 用户态缓冲 + 批量 write：体会系统调用开销；fsync 才真正落盘。
class TickLogWriter {
public:
    explicit TickLogWriter(size_t flush_bytes = 1 << 16) : flush_bytes_(flush_bytes) {}
    ~TickLogWriter() { close(); }

    void open(const std::string& log, const std::string& idx) {
        fd_  = ::open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (fd_ < 0) throw std::runtime_error(log + ": " + std::strerror(errno));
        ifd_ = ::open(idx.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (ifd_ < 0) throw std::runtime_error(idx + ": " + std::strerror(errno));
        struct stat st{};
        off_ = (fstat(fd_, &st) == 0) ? (uint64_t)st.st_size : 0;
        buf_.reserve(flush_bytes_ * 2);
        ibuf_.reserve(flush_bytes_);
    }

    void append(const AStockTick& t) {
        IndexRec r{t.ts_us, off_};
        ibuf_.insert(ibuf_.end(), (const char*)&r, (const char*)&r + sizeof(r));
        buf_.insert(buf_.end(), (const char*)&t, (const char*)&t + sizeof(t));
        off_ += sizeof(AStockTick);
        if (buf_.size() >= flush_bytes_) flush();
    }

    void flush() {                       // 普通 write：进 page cache，内核延迟回写
        if (!buf_.empty())  { detail::write_all(fd_,  buf_.data(), buf_.size());  buf_.clear(); }
        if (!ibuf_.empty()) { detail::write_all(ifd_, ibuf_.data(), ibuf_.size()); ibuf_.clear(); }
    }

    void sync() { flush(); ::fsync(fd_); ::fsync(ifd_); }   // 强制刷盘，QPS 下降

    void close() {
        if (fd_  >= 0) { flush(); ::close(fd_);  fd_  = -1; }
        if (ifd_ >= 0) {          ::close(ifd_); ifd_ = -1; }
    }

private:
    int fd_ = -1, ifd_ = -1;
    size_t flush_bytes_;
    uint64_t off_ = 0;
    std::vector<char> buf_, ibuf_;
};

class TickLogReader {
public:
    ~TickLogReader() { if (fd_ >= 0) ::close(fd_); }
    bool open(const std::string& p) { fd_ = ::open(p.c_str(), O_RDONLY); return fd_ >= 0; }
    bool next(AStockTick& t) {
        char* p = (char*)&t; size_t need = sizeof(AStockTick);
        while (need > 0) {
            ssize_t r = ::read(fd_, p, need);
            if (r == 0) return false;
            if (r < 0) { if (errno == EINTR) continue; return false; }
            p += r; need -= (size_t)r;
        }
        return true;
    }
private:
    int fd_ = -1;
};
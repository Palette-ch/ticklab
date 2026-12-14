#pragma once
#include "tick.hpp"
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cstring>
#include <cerrno>
#include <string>

// 帧格式：[uint32_t len][len 字节 payload]，解决 SOCK_STREAM 粘包
namespace ipc {

inline bool send_all(int fd, const char* p, size_t n) {
    while (n > 0) {
        ssize_t w = ::send(fd, p, n, MSG_NOSIGNAL);
        if (w < 0) { if (errno == EINTR) continue; return false; }
        p += w; n -= (size_t)w;
    }
    return true;
}

inline bool write_msg(int fd, const TradeSignalMsg& m) {
    uint32_t len = (uint32_t)sizeof(TradeSignalMsg);
    char head[4]; std::memcpy(head, &len, 4);
    return send_all(fd, head, 4) && send_all(fd, (const char*)&m, len);
}

class Server {
public:
    ~Server() { close_all(); }
    bool listen_on(const std::string& path) {
        ::unlink(path.c_str());
        listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (listen_fd_ < 0) return false;
        sockaddr_un a{}; a.sun_family = AF_UNIX;
        std::strncpy(a.sun_path, path.c_str(), sizeof(a.sun_path) - 1);
        if (::bind(listen_fd_, (sockaddr*)&a, sizeof(a)) < 0) return false;
        if (::listen(listen_fd_, 4) < 0) return false;
        path_ = path; return true;
    }
    bool accept_one() { conn_fd_ = ::accept(listen_fd_, nullptr, nullptr); return conn_fd_ >= 0; }
    bool recv_msg(TradeSignalMsg& out) {
        while (buf_.size() < 4) if (!fill()) return false;
        uint32_t len; std::memcpy(&len, buf_.data(), 4);
        if (len != sizeof(TradeSignalMsg)) return false;
        while (buf_.size() < 4 + len) if (!fill()) return false;
        std::memcpy(&out, buf_.data() + 4, len);
        buf_.erase(0, 4 + len);           // 剩余字节保留，处理粘包
        return true;
    }
    void close_all() {
        if (conn_fd_  >= 0) { ::close(conn_fd_);  conn_fd_  = -1; }
        if (listen_fd_ >= 0) { ::close(listen_fd_); listen_fd_ = -1; }
        if (!path_.empty())   { ::unlink(path_.c_str()); path_.clear(); }
    }
private:
    bool fill() {
        char tmp[4096];
        ssize_t r = ::read(conn_fd_, tmp, sizeof(tmp));
        if (r < 0) { if (errno == EINTR) return fill(); return false; }
        if (r == 0) return false;
        buf_.append(tmp, (size_t)r); return true;
    }
    int listen_fd_ = -1, conn_fd_ = -1;
    std::string path_, buf_;
};

class Client {
public:
    ~Client() { if (fd_ >= 0) ::close(fd_); }
    bool connect_to(const std::string& path, int retry_ms = 5000) {
        for (int w = 0; w <= retry_ms; w += 100) {
            fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
            if (fd_ < 0) return false;
            sockaddr_un a{}; a.sun_family = AF_UNIX;
            std::strncpy(a.sun_path, path.c_str(), sizeof(a.sun_path) - 1);
            if (::connect(fd_, (sockaddr*)&a, sizeof(a)) == 0) return true;
            ::close(fd_); fd_ = -1; ::usleep(100000);
        }
        return false;
    }
    bool send(const TradeSignalMsg& m) { return fd_ >= 0 && write_msg(fd_, m); }
private:
    int fd_ = -1;
};

} // namespace ipc
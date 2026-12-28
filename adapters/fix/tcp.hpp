// The smallest TCP transport the session needs. Loopback only: FIX carries passwords and orders in clear text, and
// this program does not implement TLS. To reach another machine, run a TLS terminator (stunnel) on this one.
#pragma once

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "adapters/fix/session.hpp"

namespace qa::fix {

struct NetError : std::runtime_error { using std::runtime_error::runtime_error; };

// Literal 127.0.0.0/8 only. Names are refused: what "localhost" resolves to is someone else's decision.
[[nodiscard]] inline sockaddr_in loopback_address(const std::string& host, int port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    if (port < 1 || port > 65535) throw NetError("port out of range");
    a.sin_port = htons(static_cast<std::uint16_t>(port));
    if (::inet_pton(AF_INET, host.c_str(), &a.sin_addr) != 1) throw NetError("the address must be an IPv4 literal such as 127.0.0.1");
    if ((ntohl(a.sin_addr.s_addr) >> 24) != 127)
        throw NetError("refusing " + host + ": only loopback is allowed because there is no TLS here; use a TLS terminator on 127.0.0.1 (docs/FIX.md)");
    return a;
}

class TcpConnection final : public SessionIo {
public:
    static constexpr std::size_t kMaxQueued = 1 << 20;  // a peer that does not read is disconnected

    TcpConnection() = default;
    ~TcpConnection() override { shut(); }
    TcpConnection(const TcpConnection&) = delete;
    TcpConnection& operator=(const TcpConnection&) = delete;

    void adopt(int fd) {
        shut();
        fd_ = fd;
        dead_ = false;
        queued_.clear();
        ::fcntl(fd_, F_SETFL, ::fcntl(fd_, F_GETFL) | O_NONBLOCK);
        const int one = 1;
        ::setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    }
    // False when nobody answers within the time.
    [[nodiscard]] bool connect(const std::string& host, int port, int timeout_ms) {
        const sockaddr_in a = loopback_address(host, port);
        const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0) return false;
        int err = ::connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof a) == 0 ? 0 : errno;
        if (err == EINPROGRESS) {
            pollfd p{fd, POLLOUT, 0};
            socklen_t n = sizeof err;
            if (::poll(&p, 1, timeout_ms) != 1 || ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &n) != 0) err = ETIMEDOUT;
        }
        if (err != 0) { ::close(fd); return false; }
        adopt(fd);
        return true;
    }

    bool write(std::string_view b) noexcept override {
        if (fd_ < 0 || dead_) return false;
        if (queued_.empty()) {
            const ssize_t n = ::send(fd_, b.data(), b.size(), MSG_NOSIGNAL);
            if (n < 0 && errno != EAGAIN && errno != EINTR) return !(dead_ = true);
            if (n > 0) b.remove_prefix(static_cast<std::size_t>(n));
        }
        if (b.empty()) return true;
        if (queued_.size() + b.size() > kMaxQueued) return !(dead_ = true);
        try { queued_.insert(queued_.end(), b.begin(), b.end()); } catch (...) { return !(dead_ = true); }
        return true;
    }
    void close() noexcept override { dead_ = true; }  // carried out by pump(), outside any callback

    // Waits up to timeout_ms for the connection, then moves bytes. False once it is closed.
    bool pump(Session& s, std::int64_t now, int timeout_ms) noexcept {
        if (fd_ < 0) return false;
        if (!dead_) {
            pollfd p{fd_, static_cast<short>(POLLIN | (queued_.empty() ? 0 : POLLOUT)), 0};
            if (::poll(&p, 1, timeout_ms) > 0) {
                if (p.revents & POLLOUT) flush();
                if (p.revents & (POLLIN | POLLHUP | POLLERR)) {
                    char b[16384];
                    const ssize_t n = ::recv(fd_, b, sizeof b, 0);
                    if (n > 0) s.on_bytes(b, static_cast<std::size_t>(n), now);
                    else if (n == 0 || (errno != EAGAIN && errno != EINTR)) dead_ = true;
                }
            }
        }
        if (!dead_) return true;
        shut();
        s.on_disconnect(now);
        return false;
    }
    [[nodiscard]] bool open() const noexcept { return fd_ >= 0; }
    [[nodiscard]] int fd() const noexcept { return fd_; }

private:
    void flush() noexcept {
        const ssize_t n = ::send(fd_, queued_.data(), queued_.size(), MSG_NOSIGNAL);
        if (n > 0) queued_.erase(queued_.begin(), queued_.begin() + n);
        else if (n < 0 && errno != EAGAIN && errno != EINTR) dead_ = true;
    }
    void shut() noexcept {
        if (fd_ < 0) return;
        if (!queued_.empty()) flush();
        ::shutdown(fd_, SHUT_WR);  // lets a last Logout arrive
        ::close(fd_);
        fd_ = -1;
        queued_.clear();
    }
    int fd_{-1};
    bool dead_{true};
    std::vector<char> queued_;
};

class TcpListener {
public:
    TcpListener(const std::string& host, int port) {
        const sockaddr_in a = loopback_address(host, port);
        fd_ = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        const int one = 1;
        ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (fd_ < 0 || ::bind(fd_, reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0 || ::listen(fd_, 4) != 0) {
            const std::string why = std::strerror(errno);
            if (fd_ >= 0) ::close(fd_);
            throw NetError("cannot listen on " + host + ":" + std::to_string(port) + ": " + why);
        }
    }
    ~TcpListener() { ::close(fd_); }
    TcpListener(const TcpListener&) = delete;
    TcpListener& operator=(const TcpListener&) = delete;
    // A new connection, or -1.
    [[nodiscard]] int accept(int timeout_ms) noexcept {
        pollfd p{fd_, POLLIN, 0};
        if (::poll(&p, 1, timeout_ms) <= 0) return -1;
        return ::accept4(fd_, nullptr, nullptr, SOCK_CLOEXEC);
    }

private:
    int fd_{-1};
};

}  // namespace qa::fix

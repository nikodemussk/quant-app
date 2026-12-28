// Platform: small RAII wrappers over POSIX sockets, with a network policy that is closed by default.
//
// Addresses are numeric IPv4 only: no name lookups, so nothing leaks to DNS and a name can't be re-pointed.
// Loopback is always allowed; any other address must be listed exactly in the policy's allowlist.
#pragma once

#if defined(_WIN32)
#error "platform/net_socket.hpp is POSIX only (build the connectivity apps on Linux or WSL)"
#endif

#include <arpa/inet.h>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace qa::net {

class Fd {
public:
    Fd() = default;
    explicit Fd(int fd) noexcept : fd_(fd) {}
    Fd(Fd&& o) noexcept : fd_(std::exchange(o.fd_, -1)) {}
    Fd& operator=(Fd&& o) noexcept { if (this != &o) { reset(); fd_ = std::exchange(o.fd_, -1); } return *this; }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { reset(); }
    void reset() noexcept { if (fd_ >= 0) ::close(fd_); fd_ = -1; }
    [[nodiscard]] int get() const noexcept { return fd_; }
    explicit operator bool() const noexcept { return fd_ >= 0; }

private:
    int fd_{-1};
};

struct Endpoint {
    std::uint32_t ip{0};  // host byte order
    std::uint16_t port{0};
    [[nodiscard]] bool loopback() const noexcept { return (ip >> 24) == 127; }
    [[nodiscard]] sockaddr_in addr() const noexcept {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(ip);
        a.sin_port = htons(port);
        return a;
    }
};

// Strict "a.b.c.d"; throws on anything else.
inline std::uint32_t parse_ip(const std::string& s) {
    in_addr a{};
    if (::inet_pton(AF_INET, s.c_str(), &a) != 1) throw std::runtime_error("not a numeric IPv4 address: " + s);
    return ntohl(a.s_addr);
}
inline Endpoint parse_endpoint(const std::string& s) {  // "a.b.c.d:port"
    const auto c = s.rfind(':');
    if (c == std::string::npos) throw std::runtime_error("expected IP:PORT, got " + s);
    const std::string port = s.substr(c + 1);
    if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos || std::stoul(port) > 65535)
        throw std::runtime_error("bad port in " + s);
    return Endpoint{parse_ip(s.substr(0, c)), static_cast<std::uint16_t>(std::stoul(port))};
}

// Which hosts a process may talk to. Loopback always; everything else only by exact address.
struct Policy {
    std::vector<std::uint32_t> allowed;
    static Policy from_list(const std::string& csv) {
        Policy p;
        for (std::size_t i = 0; i < csv.size();) {
            const std::size_t e = std::min(csv.find(',', i), csv.size());
            if (e > i) p.allowed.push_back(parse_ip(csv.substr(i, e - i)));
            i = e + 1;
        }
        return p;
    }
    void require(const Endpoint& e) const {
        if (e.loopback()) return;
        for (auto ip : allowed) if (ip == e.ip) return;  // 0.0.0.0 has to be listed too
        throw std::runtime_error("refused: address is not loopback and not in --allow-hosts");
    }
};

[[noreturn]] inline void fail(const char* what) { throw std::runtime_error(std::string(what) + ": " + std::strerror(errno)); }

inline void set_nonblocking(int fd) {
    const int f = ::fcntl(fd, F_GETFL, 0);
    if (f < 0 || ::fcntl(fd, F_SETFL, f | O_NONBLOCK) < 0) fail("fcntl");
}

// Bound, non-blocking UDP socket (port 0 = any).
inline Fd udp_bind(const Endpoint& at, const Policy& policy, int rcvbuf = 4 << 20) {
    policy.require(at);
    Fd fd(::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
    if (!fd) fail("socket");
    (void)::setsockopt(fd.get(), SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof rcvbuf);  // best effort: the kernel caps it
    const sockaddr_in a = at.addr();
    if (::bind(fd.get(), reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0) fail("bind");
    set_nonblocking(fd.get());
    return fd;
}
// UDP socket connected to one peer: the kernel then drops datagrams from anyone else.
inline Fd udp_connect(const Endpoint& to, const Policy& policy) {
    policy.require(to);
    Fd fd = udp_bind(Endpoint{to.loopback() ? 0x7F000001U : 0U, 0}, Policy{{0U}});
    const sockaddr_in a = to.addr();
    if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0) fail("connect");
    return fd;
}
inline Fd tcp_listen(const Endpoint& at, const Policy& policy) {
    policy.require(at);
    Fd fd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (!fd) fail("socket");
    const int one = 1;
    (void)::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    const sockaddr_in a = at.addr();
    if (::bind(fd.get(), reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0) fail("bind");
    if (::listen(fd.get(), 8) != 0) fail("listen");
    set_nonblocking(fd.get());
    return fd;
}
// Starts a non-blocking connect; the socket becomes writable when it completes (check connect_result).
inline Fd tcp_connect(const Endpoint& to, const Policy& policy) {
    policy.require(to);
    Fd fd(::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
    if (!fd) fail("socket");
    set_nonblocking(fd.get());
    const int one = 1;
    (void)::setsockopt(fd.get(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    const sockaddr_in a = to.addr();
    if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&a), sizeof a) != 0 && errno != EINPROGRESS) return Fd{};
    return fd;
}
inline int connect_result(int fd) noexcept {
    int err = 0;
    socklen_t n = sizeof err;
    return ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &n) == 0 ? err : errno;
}
inline std::uint16_t local_port(int fd) {
    sockaddr_in a{};
    socklen_t n = sizeof a;
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &n) != 0) fail("getsockname");
    return ntohs(a.sin_port);
}

}  // namespace qa::net

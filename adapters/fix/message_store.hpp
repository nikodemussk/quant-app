// The session's memory: both sequence numbers and every application message, in one append-only log.
//
// Each record reaches the operating system before the message it describes is sent (outgoing) or acted on
// (incoming), so a killed process resumes exactly where it stopped, and the order gateway can rebuild its orders
// and position by reading the log again. Surviving a power cut as well needs fsync per record (Options::sync).
// Administrative messages are recorded as a number only: a password never reaches this file.
//
// The file also gets a short tag from its creation time. Order ids start again in a new file, so the gateway puts the
// tag into every ClOrdID and none is ever used twice.
//
// File: 64-byte header, then [len u32][crc32 u32][seq u64][kind u8][pad 7][payload]. The CRC covers all that follows
// it. A bad last record is the write a crash interrupted and is cut off; damage before that throws.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "adapters/fix/codec.hpp"

namespace qa::fix {

struct StoreError : std::runtime_error { using std::runtime_error::runtime_error; };

class MessageStore {
public:
    enum Kind : std::uint8_t { OutApp = 1, OutAdmin = 2, InApp = 3, InAdmin = 4, SetIn = 5, Reset = 6 };

    MessageStore() { index_.reserve(1 << 16); }  // in memory: tests
    // `identity` names the session (both CompIDs); a file of another session is refused.
    MessageStore(const std::string& path, const std::string& identity, bool sync = false) : MessageStore() {
        sync_ = sync;
        fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd_ < 0) throw StoreError("cannot open " + path + ": " + std::strerror(errno));
        try {
            struct stat st {};
            if (::fstat(fd_, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid()) throw StoreError(path + " is not a regular file of this user");
            if (::flock(fd_, LOCK_EX | LOCK_NB) != 0) throw StoreError(path + " is in use by another process");
            if (::fchmod(fd_, 0600) != 0) throw StoreError("cannot restrict " + path);
            load(static_cast<std::uint64_t>(st.st_size), path, identity);
        } catch (...) {
            ::close(fd_);
            throw;
        }
    }
    ~MessageStore() { if (fd_ >= 0) ::close(fd_); }
    MessageStore(const MessageStore&) = delete;
    MessageStore& operator=(const MessageStore&) = delete;

    [[nodiscard]] std::uint64_t next_out() const noexcept { return index_.size() + 1; }
    [[nodiscard]] std::uint64_t next_in() const noexcept { return next_in_; }
    [[nodiscard]] std::string_view tag() const noexcept { return {tag_.data(), 6}; }
    [[nodiscard]] std::uint64_t cut_bytes() const noexcept { return cut_; }  // torn tail removed at start

    [[nodiscard]] bool out(bool app, std::string_view msg) noexcept {
        const std::uint64_t at = end_;
        if (!append(app ? OutApp : OutAdmin, next_out(), app ? msg : std::string_view{})) return false;
        index_.push_back(app ? at : kNone);
        return true;
    }
    [[nodiscard]] bool in(bool app, std::string_view msg) noexcept {
        if (!append(app ? InApp : InAdmin, next_in_, app ? msg : std::string_view{})) return false;
        ++next_in_;
        return true;
    }
    [[nodiscard]] bool set_next_in(std::uint64_t n) noexcept {
        if (!append(SetIn, n, {})) return false;
        next_in_ = n;
        return true;
    }
    [[nodiscard]] bool reset() noexcept {
        if (!append(Reset, 0, {})) return false;
        index_.clear();
        next_in_ = 1;
        return true;
    }
    // The application message we sent as `seq`; empty for an administrative one.
    [[nodiscard]] std::string_view sent(std::uint64_t seq, std::array<char, kMaxMessage>& buf) const noexcept {
        if (seq == 0 || seq > index_.size() || index_[seq - 1] == kNone) return {};
        std::array<char, kHead> h{};
        const std::uint64_t at = index_[seq - 1];
        if (!read(at, h.data(), kHead)) return {};
        std::uint32_t len = 0;
        std::memcpy(&len, h.data(), 4);
        if (len > kMaxMessage || !read(at + kHead, buf.data(), len)) return {};
        return {buf.data(), len};
    }
    // Every application message since the file began, oldest first.
    void replay(const std::function<void(bool outgoing, std::string_view)>& f) const {
        std::array<char, kHead> h{};
        std::array<char, kMaxMessage> b{};
        for (std::uint64_t at = kFileHead; at < end_;) {
            std::uint32_t len = 0;
            if (!read(at, h.data(), kHead)) throw StoreError("cannot read the message store");
            std::memcpy(&len, h.data(), 4);
            const auto k = static_cast<Kind>(h[16]);
            if (k == OutApp || k == InApp) {
                if (len > kMaxMessage || !read(at + kHead, b.data(), len)) throw StoreError("cannot read the message store");
                f(k == OutApp, {b.data(), len});
            }
            at += kHead + len;
        }
    }

private:
    static constexpr std::uint64_t kNone = ~0ULL;
    static constexpr std::size_t kHead = 24, kFileHead = 64;

    [[nodiscard]] static std::uint32_t crc(const char* p, std::size_t n, std::uint32_t c = 0) noexcept {
        static const auto table = [] {
            std::array<std::uint32_t, 256> t{};
            for (std::uint32_t i = 0; i < 256; ++i) {
                std::uint32_t v = i;
                for (int k = 0; k < 8; ++k) v = (v & 1) ? 0xEDB88320U ^ (v >> 1) : v >> 1;
                t[i] = v;
            }
            return t;
        }();
        c = ~c;
        for (std::size_t i = 0; i < n; ++i) c = table[(c ^ static_cast<unsigned char>(p[i])) & 0xFF] ^ (c >> 8);
        return ~c;
    }

    [[nodiscard]] bool append(Kind k, std::uint64_t seq, std::string_view body) noexcept {
        if (broken_ || body.size() > kMaxMessage) return false;
        std::array<char, kHead + kMaxMessage> r;
        const auto len = static_cast<std::uint32_t>(body.size());
        std::memcpy(r.data(), &len, 4);
        std::memcpy(r.data() + 8, &seq, 8);
        std::memset(r.data() + 16, 0, 8);
        r[16] = static_cast<char>(k);
        if (len != 0) std::memcpy(r.data() + kHead, body.data(), len);
        const std::size_t n = kHead + len;
        const std::uint32_t c = crc(r.data() + 8, n - 8, len);
        std::memcpy(r.data() + 4, &c, 4);
        if (fd_ >= 0) {
            std::size_t done = 0;
            while (done < n) {
                const ssize_t w = ::pwrite(fd_, r.data() + done, n - done, static_cast<off_t>(end_ + done));
                if (w < 0 && errno == EINTR) continue;
                if (w <= 0) { broken_ = true; return false; }  // disk full or gone: stop, never send unrecorded
                done += static_cast<std::size_t>(w);
            }
            if (sync_ && ::fdatasync(fd_) != 0) { broken_ = true; return false; }
        } else {
            try { mem_.insert(mem_.end(), r.data(), r.data() + n); } catch (...) { broken_ = true; return false; }
        }
        end_ += n;
        return true;
    }
    [[nodiscard]] bool read(std::uint64_t at, char* to, std::size_t n) const noexcept {
        if (at + n > end_) return false;
        if (fd_ < 0) { std::memcpy(to, mem_.data() + (at - kFileHead), n); return true; }
        while (n > 0) {
            const ssize_t r = ::pread(fd_, to, n, static_cast<off_t>(at));
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) return false;
            to += r; at += static_cast<std::uint64_t>(r); n -= static_cast<std::size_t>(r);
        }
        return true;
    }

    // Is there a sound record at `at`? Fills kind, seq and length.
    [[nodiscard]] bool sound(std::uint64_t at, std::uint64_t size, Kind& k, std::uint64_t& seq, std::uint32_t& len) const {
        std::array<char, kHead + kMaxMessage> r;
        end_ = size;
        if (at + kHead > size || !read(at, r.data(), kHead)) return false;
        std::uint32_t c = 0;
        std::memcpy(&len, r.data(), 4);
        std::memcpy(&c, r.data() + 4, 4);
        std::memcpy(&seq, r.data() + 8, 8);
        k = static_cast<Kind>(r[16]);
        if (len > kMaxMessage || k < OutApp || k > Reset || at + kHead + len > size || !read(at + kHead, r.data() + kHead, len)) return false;
        return c == crc(r.data() + 8, kHead + len - 8, len);
    }

    void load(std::uint64_t size, const std::string& path, const std::string& identity) {
        std::array<char, kFileHead> want{};
        std::memcpy(want.data(), "QAFIXS01", 8);
        const std::uint32_t id = crc(identity.data(), identity.size());
        std::memcpy(want.data() + 8, &id, 4);
        if (size < kFileHead) {  // new, or died while creating it
            std::uint64_t s = static_cast<std::uint64_t>(std::time(nullptr));
            for (std::size_t i = 6; i-- > 0; s /= 36) tag_[i] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[s % 36];
            std::memcpy(want.data() + 12, tag_.data(), 6);
            if (::ftruncate(fd_, 0) != 0 || ::pwrite(fd_, want.data(), kFileHead, 0) != static_cast<ssize_t>(kFileHead))
                throw StoreError("cannot write " + path);
            return;
        }
        std::array<char, kFileHead> got{};
        end_ = size;
        const bool have = read(0, got.data(), kFileHead);
        std::memcpy(tag_.data(), got.data() + 12, 6);
        std::memcpy(want.data() + 12, got.data() + 12, 6);
        for (char c : tag_) if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z'))) throw StoreError(path + " is not a message store");
        if (!have || std::memcmp(got.data(), want.data(), kFileHead) != 0)
            throw StoreError(path + " is not the message store of this session");
        std::uint64_t at = kFileHead, seq = 0;
        std::uint32_t len = 0;
        Kind k{};
        while (at < size) {
            if (!sound(at, size, k, seq, len)) {
                for (std::uint64_t x = at + 1; x + kHead <= size; ++x) {
                    Kind k2{}; std::uint64_t s2 = 0; std::uint32_t l2 = 0;
                    if (sound(x, size, k2, s2, l2)) throw StoreError(path + " is damaged at byte " + std::to_string(at));
                }
                break;
            }
            const bool fits = k == OutApp || k == OutAdmin ? seq == next_out() : k == InApp || k == InAdmin ? seq == next_in_ : true;
            if (!fits) throw StoreError(path + ": sequence numbers do not add up at byte " + std::to_string(at));
            switch (k) {
                case OutApp: index_.push_back(at); break;
                case OutAdmin: index_.push_back(kNone); break;
                case InApp: case InAdmin: ++next_in_; break;
                case SetIn: next_in_ = seq; break;
                case Reset: index_.clear(); next_in_ = 1; break;
            }
            at += kHead + len;
        }
        cut_ = size - at;
        end_ = at;
        if (cut_ != 0 && ::ftruncate(fd_, static_cast<off_t>(at)) != 0) throw StoreError("cannot repair " + path);
    }

    int fd_{-1};
    bool sync_{false}, broken_{false};
    mutable std::uint64_t end_{kFileHead};
    std::uint64_t next_in_{1}, cut_{0};
    std::vector<std::uint64_t> index_;  // outgoing sequence number - 1 -> record offset
    std::vector<char> mem_;
    std::array<char, 6> tag_{'0', '0', '0', '0', '0', '0'};
};

}  // namespace qa::fix

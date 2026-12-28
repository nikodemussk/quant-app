// Platform: a single-producer single-consumer byte ring in a memory-mapped file, shared between processes
// (the C++ engine and the Java warm path). Same idea as Agrona's OneToOneRingBuffer / Aeron IPC: the
// producer writes a record, then publishes it with one release store of the tail; the consumer reads up to
// the tail with an acquire load and frees space with a release store of the head. No locks, no syscalls
// on the data path. x86-64 is assumed (little-endian, 8-byte aligned atomics are single instructions,
// which is also what Java's VarHandle setRelease/getAcquire compile to).
//
// File layout (all offsets in bytes, little-endian):
//     0  magic   "QARING01"
//     8  capacity of the data area (power of two)
//    64  generation: the engine adds one each time it creates or re-attaches to the ring, so the other side
//        notices a restarted engine without the file being replaced under its mapping
//   128  head    consumer position (bytes consumed, ever-increasing)
//   256  tail    producer position (bytes published, ever-increasing)
//   384  producer heartbeat: wall-clock ns of the last publish, or of the last liveness stamp (beat)
//   512  data    records: [length u32 incl. this 8-byte header, 8-aligned][type u32][payload]
// A record never wraps: if it does not fit before the end, a Padding record fills the rest.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX  // windows.h would turn std::min and std::max into macros
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace qa {

class MappedFile {
public:
    MappedFile(const std::string& path, std::size_t size, bool create) : size_(size) {
#if defined(_WIN32)
        file_ = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            create ? CREATE_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file_ == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot open " + path);
        map_ = CreateFileMappingA(file_, nullptr, PAGE_READWRITE, static_cast<DWORD>(static_cast<std::uint64_t>(size) >> 32),
                                  static_cast<DWORD>(size & 0xFFFFFFFFu), nullptr);
        if (map_ == nullptr) throw std::runtime_error("cannot map " + path);
        base_ = static_cast<std::uint8_t*>(MapViewOfFile(map_, FILE_MAP_ALL_ACCESS, 0, 0, size));
        if (base_ == nullptr) throw std::runtime_error("cannot view " + path);
#else
        fd_ = ::open(path.c_str(), O_RDWR | (create ? O_CREAT | O_TRUNC : 0), 0644);
        if (fd_ < 0) throw std::runtime_error("cannot open " + path);
        if (create && ::ftruncate(fd_, static_cast<off_t>(size)) != 0) throw std::runtime_error("cannot size " + path);
        void* p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (p == MAP_FAILED) throw std::runtime_error("cannot map " + path);
        base_ = static_cast<std::uint8_t*>(p);
#endif
        if (create) std::memset(base_, 0, size);
    }
    ~MappedFile() {
#if defined(_WIN32)
        if (base_ != nullptr) UnmapViewOfFile(base_);
        if (map_ != nullptr) CloseHandle(map_);
        if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
#else
        if (base_ != nullptr) ::munmap(base_, size_);
        if (fd_ >= 0) ::close(fd_);
#endif
    }
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    [[nodiscard]] std::uint8_t* data() const noexcept { return base_; }

private:
    std::size_t size_;
    std::uint8_t* base_{nullptr};
#if defined(_WIN32)
    HANDLE file_{INVALID_HANDLE_VALUE};
    HANDLE map_{nullptr};
#else
    int fd_{-1};
#endif
};

class ShmRing {
public:
    static constexpr std::size_t kHeader = 512, kRecordHeader = 8;
    static constexpr std::uint64_t kMagic = 0x31304752494E4151ULL;  // "QARING01" little-endian

    // The side that creates the file sizes and zeroes it; the other side opens it.
    ShmRing(const std::string& path, std::size_t capacity, bool create)
        : file_(path, kHeader + capacity, create), cap_(capacity), mask_(capacity - 1) {
        if ((capacity & (capacity - 1)) != 0) throw std::runtime_error("ring capacity must be a power of two");
        auto* b = file_.data();
        if (create) {
            std::memcpy(b + 8, &cap_, 8);
            std::uint64_t m = kMagic;
            std::memcpy(b, &m, 8);  // last, so a reader never sees a half-made header
        } else {
            std::uint64_t m = 0, c = 0;
            std::memcpy(&m, b, 8);
            std::memcpy(&c, b + 8, 8);
            if (m != kMagic || c != cap_) throw std::runtime_error(path + " is not a ring of the expected size");
        }
    }

    // The engine's way in: continue on the ring a previous engine left behind if it is sound (the other process
    // may still have it mapped, so it must not be truncated), otherwise make a new one.
    static bool reusable(const std::string& path, std::size_t capacity) {
        std::error_code ec;
        if (std::filesystem::file_size(path, ec) != kHeader + capacity || ec) return false;
        std::ifstream in(path, std::ios::binary);
        std::uint64_t h[kHeader / 8]{};
        if (!in.read(reinterpret_cast<char*>(h), sizeof h)) return false;
        const std::uint64_t head = h[128 / 8], tail = h[256 / 8];
        return h[0] == kMagic && h[1] == capacity && head <= tail && tail - head <= capacity && (tail & 7) == 0 && (head & 7) == 0;
    }
    [[nodiscard]] std::uint64_t generation() const noexcept { return at(64).load(std::memory_order_acquire); }
    void bump_generation() noexcept { at(64).fetch_add(1, std::memory_order_acq_rel); }

    // Producer: returns false when the consumer is too far behind (the record is dropped, never blocks).
    bool try_write(std::uint32_t type, const void* payload, std::size_t len, std::int64_t wall_ns = 0) noexcept {
        const std::size_t need = align8(kRecordHeader + len);
        std::uint64_t tail = tail_ref().load(std::memory_order_relaxed);
        const std::uint64_t head = head_ref().load(std::memory_order_acquire);
        std::size_t off = static_cast<std::size_t>(tail & mask_);
        const std::size_t to_end = cap_ - off;
        const std::size_t total = need <= to_end ? need : to_end + need;
        if (tail + total - head > cap_) { ++dropped_; return false; }
        auto* d = file_.data() + kHeader;
        if (need > to_end) {  // pad to the end, start again at 0
            put_header(d + off, static_cast<std::uint32_t>(to_end), 0);
            tail += to_end;
            off = 0;
        }
        put_header(d + off, static_cast<std::uint32_t>(need), type);
        std::memcpy(d + off + kRecordHeader, payload, len);
        if (wall_ns != 0) heartbeat_ref().store(static_cast<std::uint64_t>(wall_ns), std::memory_order_relaxed);
        tail_ref().store(tail + need, std::memory_order_release);
        return true;
    }

    // Consumer: calls f(type, const std::uint8_t* payload, std::size_t payload_len) for each record.
    template <class F>
    std::size_t read(F&& f, std::size_t max_records = 1'000'000) {
        std::uint64_t head = head_ref().load(std::memory_order_relaxed);
        const std::uint64_t tail = tail_ref().load(std::memory_order_acquire);
        std::size_t n = 0;
        auto* d = file_.data() + kHeader;
        while (head < tail && n < max_records) {
            const std::size_t off = static_cast<std::size_t>(head & mask_);
            std::uint32_t len = 0, type = 0;
            std::memcpy(&len, d + off, 4);
            std::memcpy(&type, d + off + 4, 4);
            if (len < kRecordHeader) break;  // corrupt; stop rather than spin
            if (type != 0) { f(type, d + off + kRecordHeader, static_cast<std::size_t>(len - kRecordHeader)); ++n; }
            head += len;
        }
        head_ref().store(head, std::memory_order_release);
        return n;
    }

    [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }
    [[nodiscard]] std::int64_t producer_heartbeat() const noexcept { return static_cast<std::int64_t>(heartbeat_ref().load(std::memory_order_relaxed)); }

    // Liveness without a record.
    void beat(std::int64_t v) noexcept { heartbeat_ref().store(static_cast<std::uint64_t>(v), std::memory_order_relaxed); }

private:
    static constexpr std::size_t align8(std::size_t n) noexcept { return (n + 7) & ~std::size_t{7}; }
    static void put_header(std::uint8_t* p, std::uint32_t len, std::uint32_t type) noexcept {
        std::memcpy(p, &len, 4);
        std::memcpy(p + 4, &type, 4);
    }
    std::atomic<std::uint64_t>& at(std::size_t off) const noexcept { return *reinterpret_cast<std::atomic<std::uint64_t>*>(file_.data() + off); }
    std::atomic<std::uint64_t>& head_ref() const noexcept { return at(128); }
    std::atomic<std::uint64_t>& tail_ref() const noexcept { return at(256); }
    std::atomic<std::uint64_t>& heartbeat_ref() const noexcept { return at(384); }

    MappedFile file_;
    std::size_t cap_, mask_;
    std::uint64_t dropped_{0};
};

}  // namespace qa

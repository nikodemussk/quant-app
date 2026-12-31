// The C++ side of RingModelTest.java's cross-language run: `ring_peer write|read FILE RECORDS`.
// The writer creates the ring, the reader opens the one Java made. Length and content of a record follow from its number.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>

#include "platform/shm_ring.hpp"

using namespace qa;
using Clock = std::chrono::steady_clock;

namespace {

constexpr std::size_t kCapacity = 1024;
std::size_t bytes_of(std::uint32_t n) { return (n * 37 + n / 7 * 11) % 201; }
std::uint8_t byte_of(std::uint32_t n, std::size_t j) { return static_cast<std::uint8_t>(n * 7 + j); }

int fail(const char* what, std::uint32_t n) { std::fprintf(stderr, "ring_peer: %s at record %u\n", what, n); return 1; }

int write(const std::string& path, std::uint32_t records) {
    ShmRing ring(path, kCapacity, true);
    const auto end = Clock::now() + std::chrono::seconds(20);
    for (std::uint32_t n = 1; n <= records; ++n) {
        std::uint8_t b[208];
        for (std::size_t j = 0; j < bytes_of(n); ++j) b[j] = byte_of(n, j);
        while (!ring.try_write(n, b, bytes_of(n))) {
            if (Clock::now() > end) return fail("the ring stays full", n);
            std::this_thread::yield();
        }
    }
    return 0;
}

// Every now and then the reader dies in mid-batch, is away for a moment, and gets that batch again.
int read(const std::string& path, std::uint32_t records) {
    struct Death {};
    auto ring = std::make_unique<ShmRing>(path, kCapacity, false);
    const auto end = Clock::now() + std::chrono::seconds(20);
    std::uint32_t next = 1, died = 0;
    bool good = true;
    while (next <= records && good) {
        const std::uint32_t first = next;
        try {
            const auto got = ring->read([&](std::uint32_t type, const std::uint8_t* p, std::size_t len) {
                good = good && type == next && len == (bytes_of(type) + 7) / 8 * 8;
                for (std::size_t j = 0; good && j < bytes_of(type); ++j) good = p[j] == byte_of(type, j);
                if (type % 5000 == 0 && died != type) { died = type; throw Death{}; }
                if (good) ++next;
            }, 64);
            if (got == 0) std::this_thread::yield();
        } catch (const Death&) {
            next = first;
            ring = std::make_unique<ShmRing>(path, kCapacity, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        if (Clock::now() > end) return fail("nothing arrives", next);
    }
    return good ? 0 : fail("wrong number, length or content", next);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc == 4 ? argv[1] : "";
    if (mode == "write") return write(argv[2], static_cast<std::uint32_t>(std::atoi(argv[3])));
    if (mode == "read") return read(argv[2], static_cast<std::uint32_t>(std::atoi(argv[3])));
    std::fprintf(stderr, "usage: ring_peer write|read FILE RECORDS\n");
    return 2;
}

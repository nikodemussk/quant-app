// Inbound adapter: Nasdaq TotalView-ITCH 5.0 wire helpers (the event source is in itch_events.hpp).
// Fields are read in place from the packet buffer (flyweight style): nothing is copied
// into objects. Layouts follow the TotalView-ITCH 5.0 specification; all integers are big-endian.
#pragma once

#include <cstdint>
#include <cstring>
#include <string_view>


namespace qa::itch {

[[nodiscard]] inline std::uint16_t be16(const std::uint8_t* p) noexcept { return static_cast<std::uint16_t>((p[0] << 8) | p[1]); }
[[nodiscard]] inline std::uint32_t be32(const std::uint8_t* p) noexcept {
    return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) | p[3];
}
[[nodiscard]] inline std::uint64_t be48(const std::uint8_t* p) noexcept {
    return (std::uint64_t{be16(p)} << 32) | be32(p + 2);
}
[[nodiscard]] inline std::uint64_t be64(const std::uint8_t* p) noexcept {
    return (std::uint64_t{be32(p)} << 32) | be32(p + 4);
}

// Message lengths from the spec (excluding the 2-byte BinaryFILE length prefix).
inline constexpr std::size_t kLenSystemEvent = 12, kLenStockDirectory = 39, kLenAddOrder = 36,
                             kLenAddOrderMpid = 40, kLenExecuted = 31, kLenExecutedWithPrice = 36,
                             kLenCancel = 23, kLenDelete = 19, kLenReplace = 35, kLenTrade = 44, kLenCross = 40;

// Common header: type(1) locate(2) tracking(2) timestamp(6, ns since midnight).
struct Header {
    char type;
    std::uint16_t locate;
    std::uint64_t ts_ns;
};

[[nodiscard]] inline Header header(const std::uint8_t* m) noexcept {
    return Header{static_cast<char>(m[0]), be16(m + 1), be48(m + 5)};
}

}  // namespace qa::itch

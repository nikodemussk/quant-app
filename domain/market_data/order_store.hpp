// Market Data context: order-by-order (L3) state for feeds that carry order IDs (ITCH).
// Open-addressing hash map with linear probing and backward-shift deletion,
// sized once at startup so it never rehashes during the session.
#pragma once

#include <bit>
#include <cstdint>
#include <vector>

#include "domain/shared_kernel/types.hpp"

namespace qa {

// 24 bytes, so a table sized for 65k live orders (131k slots) is 3 MB and stays in the last-level cache.
// ITCH prices and sizes are 32-bit on the wire, so nothing is lost.
struct VenueOrder {
    std::uint64_t ref{0};  // 0 marks an empty slot; venues never use reference 0
    std::uint32_t px{0};
    std::uint32_t shares{0};
    Side side{Side::Buy};
    std::uint16_t locate{0};

    [[nodiscard]] Price price() const noexcept { return Price{px}; }
    [[nodiscard]] Qty qty() const noexcept { return Qty{shares}; }
};
static_assert(sizeof(VenueOrder) == 24);

class OrderStore {
public:
    // Size from the instrument's historical peak with at least 2x headroom (AAPL peaked at 33k on 2019-07-30).
    explicit OrderStore(std::size_t expected_live_orders = 1 << 16)
        : slots_(std::bit_ceil(expected_live_orders * 2)), mask_(slots_.size() - 1) {}

    // Returns false when full (the caller treats that as a fatal capacity breach).
    bool insert(const VenueOrder& o) noexcept {
        if (size_ * 2 >= slots_.size()) return false;
        std::size_t i = hash(o.ref) & mask_;
        while (slots_[i].ref != 0) {
            if (slots_[i].ref == o.ref) { slots_[i] = o; return true; }
            i = (i + 1) & mask_;
        }
        slots_[i] = o;
        ++size_;
        return true;
    }

    [[nodiscard]] VenueOrder* find(std::uint64_t ref) noexcept {
        std::size_t i = hash(ref) & mask_;
        while (slots_[i].ref != 0) {
            if (slots_[i].ref == ref) return &slots_[i];
            i = (i + 1) & mask_;
        }
        return nullptr;
    }

    void erase(std::uint64_t ref) noexcept {
        if (const VenueOrder* o = find(ref)) erase(o);
    }

    // `o` came from find(), with no insert or erase since: the slot is known, so nothing is looked up again.
    void erase(const VenueOrder* o) noexcept {
        std::size_t i = static_cast<std::size_t>(o - slots_.data());
        // Backward-shift deletion keeps probe chains intact without tombstones.
        std::size_t j = i;
        for (;;) {
            j = (j + 1) & mask_;
            if (slots_[j].ref == 0) break;
            const std::size_t home = hash(slots_[j].ref) & mask_;
            const bool movable = (i <= j) ? (home <= i || home > j) : (home <= i && home > j);
            if (movable) { slots_[i] = slots_[j]; i = j; }
        }
        slots_[i] = VenueOrder{};
        --size_;
    }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] bool full() const noexcept { return size_ * 2 >= slots_.size(); }

private:
    static constexpr std::size_t hash(std::uint64_t x) noexcept {
        x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33;  // murmur3 finaliser
        return static_cast<std::size_t>(x);
    }

    std::vector<VenueOrder> slots_;
    std::size_t mask_;
    std::size_t size_{0};
};

}  // namespace qa

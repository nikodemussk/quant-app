// Outbound adapters for the EventJournal port.
#pragma once

#include <cstdio>
#include <vector>

#include "application/ports.hpp"
#include "platform/spsc_ring.hpp"

namespace qa {

// Replay and tests: keep every event in memory (reserved up front).
class MemoryJournal {
public:
    explicit MemoryJournal(std::size_t reserve = 1 << 20) { events_.reserve(reserve); }
    void record(const JournalEvent& e) noexcept { events_.push_back(e); }
    [[nodiscard]] const std::vector<JournalEvent>& events() const noexcept { return events_; }

private:
    std::vector<JournalEvent> events_;
};

// Benchmarks: measure the trading path without the journal.
struct NullJournal {
    void record(const JournalEvent&) noexcept {}
};

// Live: the hot thread pushes into a ring; a side core drains it to a binary file.
template <std::size_t Capacity = (1 << 16)>
class RingJournal {
public:
    void record(const JournalEvent& e) noexcept {
        if (!ring_.try_push(e)) ++dropped_;  // never block the hot path; drops are counted and alarmed on
    }
    // Called on the side core.
    std::size_t drain_to(std::FILE* f) noexcept {
        JournalEvent e;
        std::size_t n = 0;
        while (ring_.try_pop(e)) { std::fwrite(&e, sizeof e, 1, f); ++n; }
        return n;
    }
    [[nodiscard]] std::size_t dropped() const noexcept { return dropped_; }

private:
    SpscRing<JournalEvent, Capacity> ring_;
    std::size_t dropped_{0};
};

}  // namespace qa

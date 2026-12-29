// One instrument inside the engine: its recording, its trading session, and how far the journal and the warm path are.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "adapters/inbound/itch/recording.hpp"
#include "apps/simulation/replay.hpp"

namespace qa::engine {

struct TradedSymbol {
    std::string name;
    std::uint16_t id{0};
    itch::Recording tape;
    std::unique_ptr<ReplaySession> rs;
    std::unique_ptr<itch::EventSource<ReplaySession>> src;
    std::vector<FillRecord> fills;            // the whole session, including fills recovered from the journal
    std::size_t log_taken{0};                 // of the replay session's own fill log
    std::size_t fills_sent{0}, fills_high{0}; // published since the last resync / ever
    std::size_t journal_sent{0}, persisted{0};
    std::int64_t journal_position{0};
    std::int64_t maker_shares{0}, taker_shares{0}, position{0};
    std::uint32_t last_flags{0xFFFFFFFF};
    std::int64_t last_snapshot_wall{0};

    TradedSymbol(std::string symbol, std::uint16_t number, const std::filesystem::path& file, const BacktestConfig& cfg)
        : name(std::move(symbol)), id(number), tape(file), rs(std::make_unique<ReplaySession>(cfg)),
          src(std::make_unique<itch::EventSource<ReplaySession>>(*rs, 1 << 17)) {}

    void step() { tape.feed_next(*src); }

    void take_fills(const std::vector<FillRecord>& log) {
        for (; log_taken < log.size(); ++log_taken) fills.push_back(log[log_taken]);
    }

    // Everything already sent will be sent again (a warm path that knows nothing has attached).
    void forget_published_fills() {
        fills_sent = 0;
        position = maker_shares = taker_shares = 0;
    }
};

}  // namespace qa::engine

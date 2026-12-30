// What the engine tells the warm path, over the telemetry ring. Never waits: a full ring refuses, and fills and
// notable events are then kept for the next attempt.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "apps/mm_engine/clocks.hpp"
#include "apps/mm_engine/params_codec.hpp"
#include "apps/mm_engine/traded_symbol.hpp"
#include "platform/shm_ring.hpp"
#include "schemas/ipc_messages.hpp"

namespace qa::engine {

class Telemetry {
public:
    explicit Telemetry(ShmRing& ring) : ring_(ring) {}

    template <class M>
    bool send(ipc::MsgType type, const M& m) { return ring_.try_write(static_cast<std::uint32_t>(type), &m, sizeof m, wall_ns()); }

    void announce(const TradedSymbol& s, std::int64_t now) {
        ipc::SymbolInfo si{};
        si.sym_id = s.id;
        std::memset(si.symbol, ' ', 8);
        std::memcpy(si.symbol, s.name.data(), std::min<std::size_t>(8, s.name.size()));
        si.tick = s.rs->market_maker().config().tick.v;
        si.lot = s.rs->market_maker().config().risk.lot.v;
        (void)send(ipc::MsgType::SymbolInfo, si);
        params(s, now, 0);
    }

    void params(const TradedSymbol& s, std::int64_t now, std::uint64_t seq) {
        ipc::Params p{};
        p.ts = now;
        p.cmd_seq = seq;
        p.sym_id = s.id;
        p.p = to_block(s.rs->market_maker().config());
        (void)send(ipc::MsgType::Params, p);
    }

    // `reason` = why the command was refused; null = done.
    void ack(std::uint64_t seq, std::int64_t now, const char* reason) {
        ipc::CommandAck m{};
        m.cmd_seq = seq;
        m.ts = now;
        m.ok = reason == nullptr ? 1 : 0;
        if (reason != nullptr) std::strncpy(m.reason, reason, sizeof m.reason - 1);
        (void)send(ipc::MsgType::CommandAck, m);
    }

    // At most ten a second per symbol unless something changed or `force`.
    void snapshot(TradedSymbol& s, std::int64_t now, std::int64_t wall, bool force) {
        // Fills and events first, so a snapshot never shows a position its fills haven't explained.
        if (!new_fills(s) || !notable_events(s)) return;
        const std::uint32_t flags = status_flags(*s.rs);
        if (!force && flags == s.last_flags && wall - s.last_snapshot_wall < 100'000'000) return;
        s.last_flags = flags;
        s.last_snapshot_wall = wall;
        (void)send(ipc::MsgType::Snapshot, describe(s, now, wall, flags));
    }

private:
    bool new_fills(TradedSymbol& s) {
        for (; s.fills_sent < s.fills.size(); ++s.fills_sent) {
            const FillRecord& f = s.fills[s.fills_sent];
            const std::int64_t after = s.position + sign(f.side) * f.qty.v;
            ipc::Fill m{f.ts.ns, s.id, static_cast<std::uint8_t>(f.side == Side::Buy ? 0 : 1), static_cast<std::uint8_t>(f.taker ? 1 : 0),
                        s.fills_sent < s.fills_high ? 1u : 0u, 0, f.price.v, f.qty.v, after};
            if (!send(ipc::MsgType::Fill, m)) return false;
            s.position = after;
            (f.taker ? s.taker_shares : s.maker_shares) += f.qty.v;
            s.fills_high = std::max(s.fills_high, s.fills_sent + 1);
        }
        return true;
    }

    bool notable_events(TradedSymbol& s) {
        const auto& ev = s.rs->journal().events();
        for (; s.journal_sent < ev.size(); ++s.journal_sent) {
            const JournalEvent& e = ev[s.journal_sent];
            switch (e.kind) {
                case JournalKind::RiskBreach: case JournalKind::KillSwitch: case JournalKind::FeedGap:
                case JournalKind::FeedRecovered: case JournalKind::ParamsChanged: case JournalKind::Rejected: case JournalKind::Overlay: {
                    ipc::Event m{e.ts.ns, s.id, static_cast<std::uint8_t>(e.kind), e.detail, 0, e.id.v, e.price.v, e.qty.v};
                    if (!send(ipc::MsgType::Event, m)) return false;
                    break;
                }
                default: break;
            }
        }
        return true;
    }

    static std::uint32_t status_flags(ReplaySession& rs) {
        const auto& mm = rs.market_maker();
        std::uint32_t flags = 0;
        if (rs.operator_enabled()) flags |= ipc::kFlagOperatorOn;
        if (rs.in_session()) flags |= ipc::kFlagInSession;
        if (mm.enabled() && !mm.killed() && mm.feed_ok() && mm.caution() < 2) flags |= ipc::kFlagQuoting;
        if (mm.caution() == 1) flags |= ipc::kFlagCaution;
        if (mm.caution() >= 2) flags |= ipc::kFlagEventPause;
        if (mm.flattening()) flags |= ipc::kFlagFlattening;
        if (mm.killed()) flags |= ipc::kFlagKilled;
        if (mm.feed_ok()) flags |= ipc::kFlagFeedOk;
        if (rs.session_over()) flags |= ipc::kFlagSessionOver;
        return flags;
    }

    static ipc::Snapshot describe(const TradedSymbol& s, std::int64_t now, std::int64_t wall, std::uint32_t flags) {
        const auto& mm = s.rs->market_maker();
        const BookTop t = mm.book().top();
        ipc::Snapshot m{};
        m.ts = now;
        m.wall_ns = wall;
        m.sym_id = s.id;
        m.flags = flags;
        m.working = static_cast<std::uint16_t>((mm.bid().working() ? 1 : 0) + (mm.ask().working() ? 1 : 0));
        if (!t.bid.is_none()) { m.bid_px = t.bid.v; m.bid_qty = t.bid_qty.v; }
        if (!t.ask.is_none()) { m.ask_px = t.ask.v; m.ask_qty = t.ask_qty.v; }
        if (mm.bid().working()) { m.our_bid_px = mm.bid().price.v; m.our_bid_qty = mm.bid().leaves.v; }
        if (mm.ask().working()) { m.our_ask_px = mm.ask().price.v; m.our_ask_qty = mm.ask().leaves.v; }
        m.position = mm.position().shares().v;
        m.fair_px = mm.fair().valid ? mm.fair().price : (t.two_sided() ? mid(t) : 0.0);
        m.net_pnl_usd = m.fair_px > 0 ? mm.position().net_pnl_usd(m.fair_px) : 0.0;
        m.fees_usd = mm.position().fees_usd();
        m.orders_sent = mm.orders_sent();
        m.cancels_sent = mm.cancels_sent();
        m.replaces_sent = mm.replaces_sent();
        m.risk_rejects = mm.risk_rejects();
        m.fills = static_cast<std::int64_t>(s.fills_sent);
        m.maker_shares = s.maker_shares;
        m.taker_shares = s.taker_shares;
        return m;
    }

    ShmRing& ring_;
};

}  // namespace qa::engine

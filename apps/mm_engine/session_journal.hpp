// The engine's durable memory of its session: what it writes, and what an engine that died here left behind.
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "adapters/outbound/journal/engine_journal.hpp"
#include "apps/mm_engine/clocks.hpp"
#include "apps/mm_engine/params_codec.hpp"
#include "apps/mm_engine/traded_symbol.hpp"

namespace qa::engine {

class SessionJournal {
public:
    struct Options {
        std::string path;   // "off" = no journal
        bool fsync{false}, new_session{false};
        std::string label;  // the day
        std::string identity;  // what must match for an unfinished journal to be this session's
    };

    // Locks the journal and reads it. Throws ejournal::CorruptJournal when it is damaged, JournalUnavailable when another
    // engine holds it.
    explicit SessionJournal(const Options& o) {
        if (o.path == "off") return;
        writer_ = std::make_unique<ejournal::Writer>(o.path, o.fsync);
        const std::uint64_t identity = ejournal::identity_hash(o.identity);
        if (!o.new_session) left_ = ejournal::recover(o.path);
        const bool unfinished = left_.exists && !left_.clean_end;
        recovering_ = unfinished && left_.identity == identity;
        if (unfinished && !recovering_)
            std::printf("NOTE: the unfinished journal here belongs to another day, symbol list or latency (%s); starting a new session\n", left_.label.c_str());
        if (left_.torn_bytes > 0) std::printf("NOTE: the journal ended in an incomplete record; %zu bytes cut off\n", left_.torn_bytes);
        if (recovering_) {
            writer_->resume(left_);
        } else {
            keep_copy(o.path);
            left_ = {};
            writer_->start_new(identity, o.label);
        }
        writer_->add(ejournal::RecType::SessionStart, 0, wall_ns());
    }

    [[nodiscard]] bool recovering() const noexcept { return recovering_; }
    [[nodiscard]] const ejournal::Recovered& left_behind() const noexcept { return left_; }
    [[nodiscard]] ejournal::SymbolState left_behind(std::uint16_t symbol) const {
        const auto it = left_.symbols.find(symbol);
        return it == left_.symbols.end() ? ejournal::SymbolState{} : it->second;
    }

    // Everything that happened to our own orders since the last call.
    void orders(TradedSymbol& s, const FeeSchedule& f) {
        const auto& ev = s.rs->journal().events();
        if (!writer_) { s.persisted = ev.size(); return; }
        for (; s.persisted < ev.size(); ++s.persisted) {
            const JournalEvent& e = ev[s.persisted];
            ejournal::OrderRec r{e.ts.ns, e.price.v, e.qty.v, 0, 0, e.id.v, static_cast<std::uint8_t>(e.kind), static_cast<std::uint8_t>(e.side), e.detail, {}};
            if (e.kind == JournalKind::Fill) {
                r.fee_e4 = (e.detail != 0 ? f.taker_fee_e4 : f.maker_fee_e4) + f.regulatory_e4(e.side, e.price);
                s.journal_position += sign(e.side) * e.qty.v;
            }
            r.position_after = s.journal_position;
            writer_->add(ejournal::RecType::Order, s.id, r);
        }
        writer_->flush();
    }

    // The old engine's order, gone with its venue. See Engine::recover.
    void cancelled_with_the_venue(const TradedSymbol& s, std::int64_t now, std::int64_t position, std::uint64_t id, std::int64_t price,
                                  std::int64_t leaves, bool buy) {
        add(ejournal::RecType::Order, s.id, ejournal::OrderRec{now, price, leaves, 0, position, id,
            static_cast<std::uint8_t>(JournalKind::Cancelled), static_cast<std::uint8_t>(buy ? 0 : 1), 9, {}});
    }

    void operator_switch(const TradedSymbol& s, std::int64_t now) {
        add(ejournal::RecType::Operator, s.id, ejournal::OperatorRec{now, s.rs->operator_enabled() ? 1u : 0u});
    }
    void params(const TradedSymbol& s, std::int64_t now) {
        add(ejournal::RecType::Params, s.id, ejournal::ParamsRec{now, to_block(s.rs->market_maker().config())});
    }
    void overlay(const TradedSymbol& s, std::int64_t now, const ipc::CmdSetOverlay& c) {
        add(ejournal::RecType::Overlay, s.id, ejournal::OverlayRec{now, c.bias_ticks, c.caution});
    }
    void progress(std::int64_t now, std::uint64_t messages) {
        add(ejournal::RecType::Progress, 0, ejournal::ProgressRec{now, messages});
        flush();
    }
    void end(std::int64_t now) {
        add(ejournal::RecType::End, 0, now);
        flush();
    }
    void flush() { if (writer_) writer_->flush(); }

private:
    template <class R>
    void add(ejournal::RecType type, std::uint16_t symbol, const R& r) { if (writer_) writer_->add(type, symbol, r); }

    // An old session's journal is never deleted.
    static void keep_copy(const std::string& path) {
        namespace fs = std::filesystem;
        std::error_code ec;
        if (fs::file_size(path, ec) == 0 || ec) return;
        int n = 1;
        while (fs::exists(path + "." + std::to_string(n))) ++n;
        fs::copy_file(path, path + "." + std::to_string(n));
    }

    std::unique_ptr<ejournal::Writer> writer_;
    ejournal::Recovered left_;
    bool recovering_{false};
};

}  // namespace qa::engine

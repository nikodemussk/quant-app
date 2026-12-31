// Inbound adapter: ITCH 5.0 -> domain market events, for one instrument.
//
// For every book-changing message the sink receives, in this order:
//   on_event(const MarketEvent&)        the event, while the book still shows the state before it
//   on_level_delta(Side, Price, Qty)    the size change at each level it touched
//   on_message_end(Timestamp)           the message is complete
// A sink may also have on_cross(const AuctionCross&) for auction prints; it stands alone, outside that sequence.
// Sending deltas means the adapter keeps no book of its own: the market maker's book is the only one.
// That ordering lets a simulated venue judge queue position against the pre-event book.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "adapters/inbound/itch/itch50.hpp"
#include "domain/market_data/market_event.hpp"
#include "domain/market_data/order_store.hpp"

#if defined(QA_HAVE_ZLIB)
#include <zlib.h>
#endif

namespace qa::itch {

template <class Sink>
class EventSource {
public:
    EventSource(Sink& sink, std::size_t expected_orders = 1 << 16) : sink_(sink), orders_(expected_orders) {}

    // Returns false on a malformed message.
    bool on_message(const std::uint8_t* m, std::size_t len) noexcept {
        if (len < 11) [[unlikely]] return false;
        const Header h = header(m);
        const Timestamp ts{static_cast<std::int64_t>(h.ts_ns)};
        switch (h.type) {
            case 'A':
            case 'F': {
                if (len < (h.type == 'A' ? kLenAddOrder : kLenAddOrderMpid)) return false;
                const VenueOrder o{be64(m + 11), be32(m + 32), be32(m + 20), m[19] == 'B' ? Side::Buy : Side::Sell, h.locate};
                // Reject before emitting anything, so the sink never sees half a message: reference 0 is
                // reserved, a reference already live would be a second order under one id, and a full store
                // is a capacity breach.
                if (o.ref == 0 || orders_.find(o.ref) != nullptr || orders_.full()) [[unlikely]] return false;
                sink_.on_event(MarketEvent{ts, MarketEventType::Submit, o.side, o.price(), o.qty(), o.ref});
                orders_.insert(o);
                sink_.on_level_delta(o.side, o.price(), o.qty());
                sink_.on_message_end(ts);
                return true;
            }
            case 'E':
            case 'C':
                if (len < (h.type == 'E' ? kLenExecuted : kLenExecutedWithPrice)) return false;
                return reduce(orders_.find(be64(m + 11)), be32(m + 19), ts, MarketEventType::Execute,
                              h.type == 'C' ? Price{be32(m + 32)} : Price::none());
            case 'X':
                if (len < kLenCancel) return false;
                return reduce(orders_.find(be64(m + 11)), be32(m + 19), ts, MarketEventType::PartialCancel);
            case 'D': {
                if (len < kLenDelete) return false;
                VenueOrder* o = orders_.find(be64(m + 11));
                return reduce(o, o != nullptr ? o->shares : 0, ts, MarketEventType::Delete);
            }
            case 'U': {
                if (len < kLenReplace) return false;
                VenueOrder* o = orders_.find(be64(m + 11));
                if (o == nullptr) return true;
                const VenueOrder old = *o;
                const VenueOrder repl{be64(m + 19), be32(m + 31), be32(m + 27), old.side, h.locate};
                if (repl.ref == 0 || (repl.ref != old.ref && orders_.find(repl.ref) != nullptr)) [[unlikely]] return false;
                // A replace loses priority: it is a delete followed by a new order.
                sink_.on_event(MarketEvent{ts, MarketEventType::Delete, old.side, old.price(), old.qty(), old.ref});
                orders_.erase(o);
                sink_.on_level_delta(old.side, old.price(), Qty{-old.qty().v});
                sink_.on_event(MarketEvent{ts, MarketEventType::Submit, repl.side, repl.price(), repl.qty(), repl.ref});
                orders_.insert(repl);  // the erase above made room
                sink_.on_level_delta(repl.side, repl.price(), repl.qty());
                sink_.on_message_end(ts);
                return true;
            }
            case 'P': {  // execution against a non-displayed order: no book change, but the aggressor passed through
                if (len < kLenTrade) return false;
                sink_.on_event(MarketEvent{ts, MarketEventType::ExecuteHidden, m[19] == 'B' ? Side::Buy : Side::Sell,
                                           Price{be32(m + 32)}, Qty{be32(m + 20)}, 0});
                sink_.on_message_end(ts);
                return true;
            }
            case 'Q': {  // cross trade: no book change; only sinks that model auctions ask for it
                if (len < kLenCross) return false;
                if constexpr (requires(Sink& s, const AuctionCross& c) { s.on_cross(c); }) {
                    const std::uint64_t shares = be64(m + 11);
                    const Price px{be32(m + 27)};
                    // Zero shares: the cross did not happen. The cap keeps price x shares inside 64 bits.
                    if (shares > 0 && shares <= 1'000'000'000ULL && px.v > 0)
                        sink_.on_cross(AuctionCross{ts, static_cast<char>(m[39]), px, Qty{static_cast<std::int64_t>(shares)}});
                }
                return true;
            }
            case 'H': {  // trading action: halt or pause
                if (len < 25) return false;
                const char state = static_cast<char>(m[19]);
                if (state == 'H' || state == 'P') {
                    sink_.on_event(MarketEvent{ts, MarketEventType::Halt, Side::Buy, Price{}, Qty{}, 0});
                    sink_.on_message_end(ts);
                }
                return true;
            }
            default: return true;
        }
    }

    [[nodiscard]] std::size_t live_orders() const noexcept { return orders_.size(); }

private:
    // `o` is null for an order this source never saw: nothing to do, and not an error.
    bool reduce(VenueOrder* o, std::uint32_t by, Timestamp ts, MarketEventType type, Price traded = Price::none()) noexcept {
        if (o == nullptr) return true;
        const std::uint32_t cut = by < o->shares ? by : o->shares;
        const Side side = o->side;
        const Price px = o->price();
        sink_.on_event(MarketEvent{ts, type, side, px, Qty{cut}, o->ref, traded});
        o->shares -= cut;
        if (o->shares == 0) orders_.erase(o);
        sink_.on_level_delta(side, px, Qty{-static_cast<std::int64_t>(cut)});
        sink_.on_message_end(ts);
        return true;
    }

    Sink& sink_;
    OrderStore orders_;
};

// Reads a BinaryFILE ([len:2][message] repeated), raw or gzip-compressed, in large chunks,
// and hands each message to `handler(const std::uint8_t*, std::size_t)`. Returns messages read.
template <class Handler>
std::uint64_t read_binary_file(const std::string& path, Handler&& handler) {
    constexpr std::size_t kChunk = 8 << 20;
    std::vector<std::uint8_t> buf(kChunk + 65'536);
    std::size_t have = 0;
    std::uint64_t count = 0;
    const bool gz = path.size() > 3 && path.compare(path.size() - 3, 3, ".gz") == 0;
#if defined(QA_HAVE_ZLIB)
    gzFile zf = gz ? gzopen(path.c_str(), "rb") : nullptr;
    if (gz && zf == nullptr) throw std::runtime_error("cannot open " + path);
    if (zf != nullptr) gzbuffer(zf, 1 << 20);
#else
    if (gz) throw std::runtime_error("this build has no zlib: decompress " + path + " first (e.g. with 7-Zip)");
#endif
    // "-" reads from stdin, so decompression can run in a separate process (gzip -dc file | backtest --itch -).
    std::FILE* f = gz ? nullptr : (path == "-" ? stdin : std::fopen(path.c_str(), "rb"));
    if (!gz && f == nullptr) throw std::runtime_error("cannot open " + path);
    for (;;) {
        std::size_t got = 0;
#if defined(QA_HAVE_ZLIB)
        if (zf != nullptr) {
            const int r = gzread(zf, buf.data() + have, static_cast<unsigned>(kChunk));
            if (r < 0) throw std::runtime_error("gzip read error in " + path);
            got = static_cast<std::size_t>(r);
        } else
#endif
        {
            got = std::fread(buf.data() + have, 1, kChunk, f);
        }
        have += got;
        std::size_t off = 0;
        while (off + 2 <= have) {
            const std::size_t len = be16(buf.data() + off);
            if (off + 2 + len > have) break;
            handler(buf.data() + off + 2, len);
            off += 2 + len;
            ++count;
        }
        std::memmove(buf.data(), buf.data() + off, have - off);
        have -= off;
        if (got == 0) break;
    }
#if defined(QA_HAVE_ZLIB)
    if (zf != nullptr) gzclose(zf);
#endif
    if (f != nullptr && f != stdin) std::fclose(f);
    return count;
}

}  // namespace qa::itch

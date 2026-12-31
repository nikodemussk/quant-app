// The touch and the traded volume of one recorded stream (ITCH 5.0) at given moments. For docs/OUTSIDE_PRICES.md.
//
//   book_at FILE.bin < TIMES > CSV     TIMES: one exchange time in nanoseconds a line, ascending
//
// A line of output holds what was known at that time: every message stamped at or before it, none after.
//   bid,bid_qty,ask,ask_qty,signed_volume        prices USD x 10^4, 0 = that side is empty; volume bought less sold since the start
#include <cinttypes>
#include <cstdio>
#include <exception>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "adapters/inbound/itch/itch_events.hpp"
#include "domain/market_data/order_book.hpp"

namespace {
using namespace qa;

struct Watcher {
    const std::vector<std::int64_t>& times;
    OrderBook book;
    std::size_t next{0};
    std::int64_t signed_volume{0};

    // Before the first message later than a wanted time touches the book.
    void answer_before(std::int64_t ts) {
        for (; next < times.size() && times[next] < ts; ++next) {
            const BookTop t = book.top();
            std::printf("%" PRId64 ",%" PRId64 ",%" PRId64 ",%" PRId64 ",%" PRId64 "\n", t.bid.is_none() ? 0 : t.bid.v, t.bid.is_none() ? 0 : t.bid_qty.v,
                        t.ask.is_none() ? 0 : t.ask.v, t.ask.is_none() ? 0 : t.ask_qty.v, signed_volume);
        }
    }
    void on_event(const MarketEvent& e) {
        if (e.type == MarketEventType::Execute) signed_volume += e.side == Side::Buy ? -e.qty.v : e.qty.v;  // a resting bid that trades was sold to
    }
    void on_level_delta(Side s, Price p, Qty d) { book.add(s, p, d); }
    void on_message_end(Timestamp) {}
};
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) { std::fprintf(stderr, "usage: book_at FILE.bin < TIMES\n"); return 2; }
    try {
        std::vector<std::int64_t> times;
        for (std::int64_t t = 0; std::scanf("%" SCNd64, &t) == 1;) {
            if (!times.empty() && t < times.back()) throw std::runtime_error("the times are not ascending");
            times.push_back(t);
        }
        Watcher w{times, OrderBook{}};
        itch::EventSource<Watcher> source(w, 1 << 18);
        std::size_t rejected = 0;
        itch::read_binary_file(argv[1], [&](const std::uint8_t* m, std::size_t n) {
            if (n >= 11) {
                std::int64_t ts = 0;
                for (int i = 5; i < 11; ++i) ts = ts << 8 | m[i];
                w.answer_before(ts);
            }
            rejected += !source.on_message(m, n);
        });
        if (rejected > 0) throw std::runtime_error(std::to_string(rejected) + " messages refused");
        w.answer_before(std::numeric_limits<std::int64_t>::max());
    } catch (const std::exception& e) {
        std::fprintf(stderr, "book_at: %s\n", e.what());
        return 1;
    }
    return 0;
}

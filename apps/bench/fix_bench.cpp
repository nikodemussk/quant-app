// Latency of FIX order entry, per message, without the network: rdtscp around each call, timer cost subtracted.
//   fix_bench [messages] [store file; default none: in memory]
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <vector>

#include "adapters/fix/order_gateway.hpp"
#include "platform/clock.hpp"

using namespace qa;
using namespace qa::fix;

namespace {
struct Sink final : SessionIo {
    std::size_t n{0};
    bool write(std::string_view b) noexcept override { n += b.size(); return true; }
    void close() noexcept override {}
};
void show(const char* name, std::vector<std::uint64_t>& v, double ns_per_tick, std::uint64_t cost) {
    std::sort(v.begin(), v.end());
    auto at = [&](double q) { const auto x = v[static_cast<std::size_t>(q * static_cast<double>(v.size() - 1))]; return static_cast<double>(x > cost ? x - cost : 0) * ns_per_tick; };
    std::printf("%-44s p50 %7.0f  p90 %7.0f  p99 %7.0f  p99.9 %8.0f ns\n", name, at(0.5), at(0.9), at(0.99), at(0.999));
}
std::string framed(std::string body) {
    std::replace(body.begin(), body.end(), '|', kSoh);
    std::string m = "8=FIXT.1.1\x01" "9=" + std::to_string(body.size()) + kSoh + body;
    char t[16];
    std::snprintf(t, sizeof t, "10=%03u\x01", checksum(m.data(), m.size()));
    return m + t;
}
}  // namespace

int main(int argc, char** argv) {
    const std::size_t n = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 200'000;
    const TscClock clock;
    std::vector<std::uint64_t> cost, enc, frm, prs, snd, rcv;
    for (int i = 0; i < 100'000; ++i) { const auto a = rdtscp(); cost.push_back(rdtscp() - a); }
    std::sort(cost.begin(), cost.end());
    const std::uint64_t c = cost[cost.size() / 2];
    const std::int64_t t0 = 1'767'225'600LL * kNsPerSec;

    std::uint64_t check = 0;
    auto e = std::make_unique<Encoder>();
    auto m = std::make_unique<Message>();
    const std::string er = framed("35=8|49=VENUE|56=CLIENT|34=1234|52=20260101-00:00:00.000|37=V123456|11=QAABCDEF123456-1|17=998877|150=F|39=1|55=TEST|54=1|38=200|40=2|"
                                  "44=100.0100|32=100|31=100.0100|851=1|151=100|14=100|6=100.01000000|60=20260101-00:00:00.000|");
    for (std::size_t i = 0; i < n; ++i) {
        const std::int64_t now = t0 + static_cast<std::int64_t>(i) * 1'000'000;
        auto a = rdtscp();
        e->begin("D");
        e->str(49, "CLIENT"); e->str(56, "VENUE"); e->num(34, i); e->time(52, now); e->str(11, "QAABCDEF123456-1"); e->str(55, "TEST"); e->ch(54, '1');
        e->time(60, now); e->num(38, 200); e->ch(40, '2'); e->price(44, Price{1'000'100}); e->ch(59, '0');
        check += e->finish().size();
        enc.push_back(rdtscp() - a);
        a = rdtscp();
        check += frame(er.data(), er.size()).bytes;
        frm.push_back(rdtscp() - a);
        a = rdtscp();
        check += static_cast<bool>(parse(er.data(), er.size(), *m));
        prs.push_back(rdtscp() - a);
    }

    auto store = argc > 2 ? std::make_unique<MessageStore>(argv[2], "CLIENT>VENUE") : std::make_unique<MessageStore>();
    GatewayConfig gc;
    gc.prefix = "QA"; gc.symbol = "TEST";
    auto gw = std::make_unique<FixOrderGateway>(gc, *store);
    SessionConfig sc;
    sc.sender = "CLIENT"; sc.target = "VENUE";
    auto s = std::make_unique<Session>(sc, *store, *gw);
    gw->attach(*s);
    Sink sink;
    auto venue = [&](const char* type, const std::string& rest) {
        return framed("35=" + std::string(type) + "|49=VENUE|56=CLIENT|34=" + std::to_string(store->next_in()) + "|52=20260101-00:00:00.000|" + rest);
    };
    s->on_connect(sink, t0);
    std::string x = venue("A", "98=0|108=30|1137=9|");
    s->on_bytes(x.data(), x.size(), t0);
    gw->poll(t0);
    x = venue("8", "37=NONE|11=NONE|17=1|150=I|39=8|54=1|151=0|14=0|6=0|584=1|911=0|912=Y|");
    s->on_bytes(x.data(), x.size(), t0);
    gw->poll(t0);
    if (!gw->ready()) { std::printf("the session did not start\n"); return 1; }
    const std::string id0 = "11=QA" + std::string(store->tag());
    ExecutionReport r;
    for (std::size_t i = 1; i <= n; ++i) {
        const NewOrder o{OrderId{i}, {}, i % 2 ? Side::Buy : Side::Sell, Price{1'000'100}, Qty{100}, false};
        auto a = rdtscp();
        const bool ok = gw->send(o, Timestamp{t0});
        snd.push_back(rdtscp() - a);
        x = venue("8", "37=V" + std::to_string(i) + "|" + id0 + std::to_string(i) + "-1|17=" + std::to_string(i) + "|150=F|39=2|55=TEST|54=" + (i % 2 ? "1" : "2") +
                           "|38=100|40=2|44=100.0100|32=100|31=100.0100|851=1|151=0|14=100|6=100.01000000|60=20260101-00:00:00.000|");
        a = rdtscp();
        s->on_bytes(x.data(), x.size(), t0);
        while (gw->pop(r)) check += static_cast<std::uint64_t>(r.qty.v);
        rcv.push_back(rdtscp() - a);
        if (!ok || gw->open_orders() != 0) { std::printf("order %zu went wrong: %s\n", i, gw->trouble() ? gw->trouble() : s->last_reason().c_str()); return 1; }
    }
    const double k = clock.ns_per_tick();
    show("encode NewOrderSingle", enc, k, c);
    show("frame + checksum ExecutionReport", frm, k, c);
    show("parse ExecutionReport", prs, k, c);
    show(argc > 2 ? "order: gateway to socket, file store" : "order: gateway to socket, memory store", snd, k, c);
    show(argc > 2 ? "fill: bytes to domain report, file store" : "fill: bytes to domain report, memory store", rcv, k, c);
    std::printf("(%zu messages each, check %llu)\n", n, static_cast<unsigned long long>(check + sink.n));
    return 0;
}

// Randomised fault trials: the real market maker trades with the mock venue over a link that loses, repeats, swaps,
// corrupts and cuts messages while the client is killed and restarted. At the end both sides must hold the same open
// orders, position and cash, and no order may ever have been entered twice.
//   fix_trials [trials] [first seed] [directory for store files] [show: print the messages of one trial]
#include <cstdlib>

#include "tests/fix_harness.hpp"

using namespace qa;
using namespace qa::fix;

int main(int argc, char** argv) {
    const std::uint64_t trials = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 200, first = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 1;
    const std::string dir = argc > 3 ? argv[3] : ".";
    FaultCounts sum;
    std::uint64_t failed = 0, orders = 0, trades = 0, repeated = 0, recovered = 0, resend = 0, troubled = 0, open_compared = 0;
    for (std::uint64_t seed = first; seed < first + trials; ++seed) {
        World w(seed, dir + "/fix_trial_" + std::to_string(first) + ".store");
        std::vector<std::string> tape;
        if (argc > 4) w.tape = &tape;
        std::mt19937_64 r(seed * 7919);
        auto p = [&](double most) { return r() % 3 == 0 ? 0.0 : most * std::uniform_real_distribution<>(0, 1)(r); };
        w.faults = {p(0.01), p(0.02), p(0.01), p(0.02), p(0.01), p(0.003)};
        w.venue.rules.reject_new = p(0.05); w.venue.rules.reject_cancel = p(0.1); w.venue.rules.reject_replace = p(0.1);
        w.venue.rules.unsolicited_cancel = p(0.02); w.venue.rules.cancel_on_disconnect = r() % 2 == 0; w.venue.rules.mass_status = r() % 4 != 0;
        for (int i = 0; i < 4000; ++i) w.step(true, true);
        w.faults = {};
        for (int i = 0; i < 12'000; ++i) w.step(false, false);  // a minute to settle
        std::string why = w.disagreement();
        open_compared += w.venue.open_count();
        if (why.empty() && !(w.gw->ready() && w.mm)) why = "order entry did not come back: " + w.session->last_reason();
        if (w.mm) w.mm->trip_kill_switch(w.clock.t);
        for (int i = 0; i < 2000; ++i) w.step(true, false);
        if (why.empty()) why = w.disagreement();
        if (why.empty() && w.venue.open_count() != 0) why = "orders left after the kill switch";
        if (why.empty() && w.venue.duplicate_ids + w.venue.poss_dup_orders != 0) why = "an order or request was sent twice";
        if (why.empty() && w.venue.new_orders > w.gw->last_order_id()) why = "the venue saw more orders than were sent";
        if (w.gw->trouble()) { ++troubled; if (why.empty()) why = std::string("trouble: ") + w.gw->trouble(); }
        if (!why.empty()) {
            ++failed;
            std::printf("seed %llu: %s\n", static_cast<unsigned long long>(seed), why.c_str());
            for (const auto& l : tape) std::puts(l.c_str());
        }
        sum.cut += w.counts.cut; sum.drop += w.counts.drop; sum.duplicate += w.counts.duplicate; sum.swap += w.counts.swap;
        sum.corrupt += w.counts.corrupt; sum.crash += w.counts.crash; sum.torn += w.counts.torn; sum.logons += w.counts.logons;
        orders += w.venue.new_orders; trades += w.venue.trades; repeated += w.gw->repeated_reports(); recovered += w.gw->recovered_fills();
        resend += w.session->resend_requests() + w.venue_session->resend_requests();
    }
    const auto u = [](std::uint64_t v) { return static_cast<unsigned long long>(v); };
    std::printf("%llu trials, %llu failed. Orders %llu, trades %llu, open orders compared %llu\n", u(trials), u(failed), u(orders), u(trades), u(open_compared));
    std::printf("faults: cut %llu, drop %llu, duplicate %llu, swap %llu, corrupt %llu, crash %llu (torn store %llu); logons %llu\n", u(sum.cut), u(sum.drop),
                u(sum.duplicate), u(sum.swap), u(sum.corrupt), u(sum.crash), u(sum.torn), u(sum.logons));
    std::printf("resend requests %llu, repeated reports ignored %llu, fills recovered without a report %llu, trouble %llu\n", u(resend), u(repeated), u(recovered), u(troubled));
    return failed == 0 ? 0 : 1;
}

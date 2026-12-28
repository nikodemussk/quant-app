// Portfolio coordination across the instruments one engine quotes. Two things real desks do that a single-name
// quoter cannot:
//   lead-lag   the most liquid instrument (an index ETF here, a future in production) moves first. Each other
//              name's fair value is shifted by beta x the leader's recent move, less the name's own recent move.
//   portfolio  inventory is managed for the book, not per name: each name leans against the beta-weighted
//   skew       exposure held in all the others, so the desk's net market exposure is worked down everywhere.
//   hedge      when the beta-weighted net exposure leaves a band, the index instrument itself is traded to bring it
//              back (domain/risk/hedge.hpp). Inventory in the names is left alone.
// It sits in the application layer: it reads each session's book and position and sets two inputs on its
// market maker (set_external_alpha, set_inventory_offset). Called after every market-data message.
//
// Session must provide: market_maker() -> MarketMaker&, and on_external(Timestamp), which lets the market
// maker re-decide now even though its own book did not change.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "domain/market_data/order_book.hpp"
#include "domain/pricing/cross_asset.hpp"
#include "domain/pricing/fair_value.hpp"
#include "domain/risk/hedge.hpp"

namespace qa {

struct PortfolioConfig {
    int leader{-1};                 // index of the leading instrument; -1 switches lead-lag off
    double tau_seconds{1.0};        // what "recent" means for the moves being compared
    double weight{1.0};             // fraction of the expected catch-up put into fair value
    double max_alpha_ticks{1.5};
    double kappa{0.0};              // portfolio skew strength; 0 switches it off
    int hedge_with{-1};             // index of the hedge instrument; -1 = no hedging
    HedgePolicy hedge;
    std::int64_t hedge_interval_ns{kNsPerSec};
};

template <class Session>
class PortfolioCoordinator {
public:
    PortfolioCoordinator(const PortfolioConfig& cfg, std::vector<Session*> sessions)
        : cfg_(cfg), s_(std::move(sessions)), nodes_(s_.size(), Node{RecentMove{cfg.tau_seconds}, {}, 0.0, 0, 0.0, BetaEstimator{30 * kNsPerSec, 1.0 / 120.0, 20}, 0}),
          leader_(cfg.tau_seconds) {}

    void after_message(std::size_t i, Timestamp ts) noexcept {
        const bool hedging = cfg_.hedge_with >= 0 && cfg_.hedge.enabled();
        if (cfg_.leader < 0 && cfg_.kappa <= 0.0 && !hedging) return;
        auto& mm = s_[i]->market_maker();
        const BookTop t = mm.book().top();
        if (!t.two_sided() || t.crossed()) return;
        Node& n = nodes_[i];
        const double m = mid(t);
        const bool moved = m != n.mid;
        if (moved) { n.mid = m; n.move.update(ts, m); }
        if (cfg_.leader >= 0) {
            if (static_cast<int>(i) == cfg_.leader) {
                const FairValue fv = microprice(t);
                const double lp = fv.valid ? fv.price : m;
                if (lp != leader_.price()) {
                    leader_.update(ts, lp);
                    for (std::size_t j = 0; j < s_.size(); ++j) if (static_cast<int>(j) != cfg_.leader) refresh(j, ts);
                }
            } else if (moved) {
                refresh(i, ts);
            }
        }
        if (cfg_.kappa > 0.0) {
            const std::int64_t pos = mm.position().shares().v;
            if (pos != n.pos) { n.pos = pos; reskew(); }
        }
        if (hedging) hedge(i, ts);
    }

    [[nodiscard]] double beta(std::size_t i) const noexcept {
        return static_cast<int>(i) == cfg_.leader ? 1.0 : cfg_.leader < 0 ? 1.0 : nodes_[i].beta.beta();
    }
    // Beta used for the hedge, against the hedge instrument over 30 s returns, pulled toward 1 while samples are few.
    [[nodiscard]] double hedge_beta(std::size_t i) const noexcept {
        if (static_cast<int>(i) == cfg_.hedge_with) return 1.0;
        const Node& n = nodes_[i];
        if (!n.slow_beta.ready()) return 1.0;
        const double w = static_cast<double>(n.samples) / static_cast<double>(n.samples + 60);
        return w * n.slow_beta.beta() + (1.0 - w);
    }
    [[nodiscard]] double net_beta_usd() const noexcept { return net_beta_usd_; }
    [[nodiscard]] double exposure_usd() const noexcept { return exposure_ / 10'000.0; }

private:
    struct Node {
        RecentMove move;
        BetaEstimator beta;
        double mid;
        std::int64_t pos;
        double exposure;  // beta x position x mid, price units
        BetaEstimator slow_beta;
        std::int64_t samples;
    };

    void refresh(std::size_t j, Timestamp ts) noexcept {
        Node& n = nodes_[j];
        if (n.mid <= 0.0) return;
        n.beta.sample(ts, n.mid, leader_.price());
        if (!n.beta.ready()) return;
        auto& mm = s_[j]->market_maker();
        const double tick = static_cast<double>(mm.config().tick.v);
        const double catch_up = n.beta.beta() * leader_.value(ts) - n.move.value(ts);
        const double alpha = std::clamp(cfg_.weight * catch_up * n.mid / tick, -cfg_.max_alpha_ticks, cfg_.max_alpha_ticks);
        if (mm.set_external_alpha(alpha)) s_[j]->on_external(ts);
    }

    void hedge(std::size_t i, Timestamp ts) noexcept {
        const auto h = static_cast<std::size_t>(cfg_.hedge_with);
        if (ts.ns >= next_beta_) {  // all names at the same instant, so their returns cover the same interval
            next_beta_ = ts.ns + 30 * kNsPerSec;
            for (std::size_t j = 0; j < s_.size(); ++j) {
                if (j == h || nodes_[j].mid <= 0.0 || nodes_[h].mid <= 0.0) continue;
                nodes_[j].slow_beta.sample(ts, nodes_[j].mid, nodes_[h].mid);
                ++nodes_[j].samples;
            }
        }
        // Once an interval, and with the hedge instrument's own messages while an order is being worked.
        if (ts.ns < next_hedge_ && !(working_ && i == h)) return;
        if (nodes_[h].mid <= 0.0) return;
        next_hedge_ = ts.ns + cfg_.hedge_interval_ns;
        double net = 0.0;
        for (std::size_t j = 0; j < s_.size(); ++j) {
            const auto& mm = s_[j]->market_maker();
            // Shares already committed to the closing auction are on their way out.
            net += hedge_beta(j) * static_cast<double>(mm.position().shares().v + mm.closing_shares()) * nodes_[j].mid;
        }
        net_beta_usd_ = net / 10'000.0;
        const double usd = hedge_trade_usd(cfg_.hedge, net_beta_usd_);
        working_ = usd != 0.0;
        if (s_[h]->market_maker().hedge(std::llround(usd * 10'000.0 / nodes_[h].mid), ts)) working_ = false;
    }

    void reskew() noexcept {
        exposure_ = 0.0;
        for (std::size_t j = 0; j < s_.size(); ++j) {
            Node& n = nodes_[j];
            n.exposure = beta(j) * static_cast<double>(n.pos) * n.mid;
            exposure_ += n.exposure;
        }
        for (std::size_t j = 0; j < s_.size(); ++j) {
            const Node& n = nodes_[j];
            if (n.mid <= 0.0) continue;
            const double shares = cfg_.kappa * beta(j) * (exposure_ - n.exposure) / n.mid;
            const auto lot = s_[j]->market_maker().config().risk.lot.v;
            s_[j]->market_maker().set_inventory_offset(static_cast<std::int64_t>(shares) / lot * lot);
        }
    }

    PortfolioConfig cfg_;
    std::vector<Session*> s_;
    std::vector<Node> nodes_;
    RecentMove leader_;
    double exposure_{0.0};
    double net_beta_usd_{0.0};
    std::int64_t next_beta_{0}, next_hedge_{0};
    bool working_{false};
};

}  // namespace qa

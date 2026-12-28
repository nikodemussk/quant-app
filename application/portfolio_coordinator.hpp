// Portfolio coordination across the instruments one engine quotes. Two things real desks do that a single-name
// quoter cannot:
//   lead-lag   the most liquid instrument (an index ETF here, a future in production) moves first. Each other
//              name's fair value is shifted by beta x the leader's recent move, less the name's own recent move.
//   portfolio  inventory is managed for the book, not per name: each name leans against the beta-weighted
//   skew       exposure held in all the others, so the desk's net market exposure is worked down everywhere.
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

namespace qa {

struct PortfolioConfig {
    int leader{-1};                 // index of the leading instrument; -1 switches lead-lag off
    double tau_seconds{1.0};        // what "recent" means for the moves being compared
    double weight{1.0};             // fraction of the expected catch-up put into fair value
    double max_alpha_ticks{1.5};
    double kappa{0.0};              // portfolio skew strength; 0 switches it off
};

template <class Session>
class PortfolioCoordinator {
public:
    PortfolioCoordinator(const PortfolioConfig& cfg, std::vector<Session*> sessions)
        : cfg_(cfg), s_(std::move(sessions)), nodes_(s_.size(), Node{RecentMove{cfg.tau_seconds}, {}, 0.0, 0, 0.0}),
          leader_(cfg.tau_seconds) {}

    void after_message(std::size_t i, Timestamp ts) noexcept {
        if (cfg_.leader < 0 && cfg_.kappa <= 0.0) return;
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
    }

    [[nodiscard]] double beta(std::size_t i) const noexcept {
        return static_cast<int>(i) == cfg_.leader ? 1.0 : cfg_.leader < 0 ? 1.0 : nodes_[i].beta.beta();
    }
    [[nodiscard]] double exposure_usd() const noexcept { return exposure_ / 10'000.0; }

private:
    struct Node {
        RecentMove move;
        BetaEstimator beta;
        double mid;
        std::int64_t pos;
        double exposure;  // beta x position x mid, price units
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
};

}  // namespace qa

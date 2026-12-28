// Market Data context: the venue's aggregated view of one instrument's book.
// Price levels near the touch live in flat arrays indexed by tick offset from a base price,
// so a level lookup is one subtraction and one shift. Prices outside the window (stub quotes,
// pre-market outliers) go to a small overflow map instead of moving the window, so no level is
// ever dropped. The window re-centres only when the touch itself nears an edge, and then migrates
// every level between the arrays and the overflow.
#pragma once

#include <algorithm>
#include <cstdint>
#include <functional>
#include <utility>
#include <limits>
#include <map>
#include <vector>

#include "domain/shared_kernel/types.hpp"

namespace qa {

struct BookTop {
    Price bid{Price::none()};
    Qty bid_qty{};
    Price ask{Price::none()};
    Qty ask_qty{};

    [[nodiscard]] constexpr bool two_sided() const noexcept { return !bid.is_none() && !ask.is_none(); }
    [[nodiscard]] constexpr bool crossed() const noexcept { return two_sided() && bid >= ask; }
};

class OrderBook {
public:
    // 4,096 ticks ($40.96 at one cent) keeps both level arrays in 64 KB; anything further sits in the overflow.
    explicit OrderBook(Price tick = Price{100}, std::int32_t window_ticks = 1 << 12)
        : tick_(tick), window_(window_ticks), margin_(window_ticks / 8), bid_(static_cast<std::size_t>(window_ticks), 0),
          ask_(static_cast<std::size_t>(window_ticks), 0) {}

    // Set the aggregate displayed quantity at a price level (0 removes the level).
    void set_level(Side side, Price px, Qty qty) noexcept {
        if (!initialised_) centre_on(px);
        const std::int64_t q = std::max<std::int64_t>(qty.v, 0);
        const std::int32_t idx = index_of(px);
        if (idx < 0 || idx >= window_) [[unlikely]] {
            set_far(side, px, q);
        } else {
            set_near(side, idx, q);
        }
        maybe_recentre(side);
    }

    // Apply a size change at a level (what an order-by-order feed delivers). One index computation.
    void add(Side side, Price px, Qty delta) noexcept {
        if (!initialised_) centre_on(px);
        const std::int32_t idx = index_of(px);
        if (idx < 0 || idx >= window_) [[unlikely]] {
            set_far(side, px, std::max<std::int64_t>(level(side, px).v + delta.v, 0));
        } else {
            const auto& lvl = side == Side::Buy ? bid_ : ask_;
            set_near(side, idx, std::max<std::int64_t>(lvl[static_cast<std::size_t>(idx)] + delta.v, 0));
        }
        maybe_recentre(side);
    }

    [[nodiscard]] Qty level(Side side, Price px) const noexcept {
        if (!initialised_) return Qty{0};
        const std::int32_t idx = index_of(px);
        if (idx < 0 || idx >= window_) {
            const auto& far = side == Side::Buy ? far_bid_ : far_ask_;
            const auto it = far.find(px.v);
            return Qty{it == far.end() ? 0 : it->second};
        }
        return Qty{(side == Side::Buy ? bid_ : ask_)[static_cast<std::size_t>(idx)]};
    }

    [[nodiscard]] BookTop top() const noexcept {
        BookTop t;
        if (best_bid_ >= 0) { t.bid = price_of(best_bid_); t.bid_qty = Qty{bid_[static_cast<std::size_t>(best_bid_)]}; }
        if (far_bid_max_ != kNoFar && (t.bid.is_none() || far_bid_max_ > t.bid.v)) [[unlikely]] {
            t.bid = Price{far_bid_max_};
            t.bid_qty = Qty{far_bid_.rbegin()->second};
        }
        if (best_ask_ >= 0) { t.ask = price_of(best_ask_); t.ask_qty = Qty{ask_[static_cast<std::size_t>(best_ask_)]}; }
        if (far_ask_min_ != kNoFar && (t.ask.is_none() || far_ask_min_ < t.ask.v)) [[unlikely]] {
            t.ask = Price{far_ask_min_};
            t.ask_qty = Qty{far_ask_.begin()->second};
        }
        return t;
    }

    // The next populated level strictly behind `px` on this side (lower for bids, higher for asks).
    // Checks both the window and the overflow, since an off-grid level in the overflow can sit between window levels.
    [[nodiscard]] std::pair<Price, Qty> next_level(Side side, Price px) const noexcept {
        if (!initialised_) return {Price::none(), Qty{}};
        const bool on_grid = px.v % tick_.v == 0;
        const std::int32_t f = floor_index(px);
        std::pair<Price, Qty> near{Price::none(), Qty{}};
        if (side == Side::Buy) {
            const std::int32_t start = std::min(on_grid ? f : f + 1, window_);  // scan below this index
            if (start > 0) {
                const std::int32_t i = scan_down(bid_, start);
                if (i >= 0) near = {price_of(i), Qty{bid_[static_cast<std::size_t>(i)]}};
            }
            auto it = far_bid_.lower_bound(px.v);
            if (it == far_bid_.begin()) return near;
            --it;
            if (near.first.is_none() || it->first > near.first.v) return {Price{it->first}, Qty{it->second}};
            return near;
        }
        const std::int32_t start = std::max(f, -1);  // scan above this index
        if (start < window_ - 1) {
            const std::int32_t i = scan_up(ask_, start);
            if (i >= 0) near = {price_of(i), Qty{ask_[static_cast<std::size_t>(i)]}};
        }
        const auto it = far_ask_.upper_bound(px.v);
        if (it == far_ask_.end()) return near;
        if (near.first.is_none() || it->first < near.first.v) return {Price{it->first}, Qty{it->second}};
        return near;
    }

    [[nodiscard]] Price tick() const noexcept { return tick_; }
    [[nodiscard]] std::size_t overflow_levels() const noexcept { return far_bid_.size() + far_ask_.size(); }
    [[nodiscard]] std::uint64_t recentres() const noexcept { return recentres_; }

    void clear() noexcept {
        std::fill(bid_.begin(), bid_.end(), 0);
        std::fill(ask_.begin(), ask_.end(), 0);
        far_bid_.clear();
        far_ask_.clear();
        far_bid_max_ = far_ask_min_ = kNoFar;
        best_bid_ = best_ask_ = -1;
    }

private:
    // The array slot for a price on the tick grid; prices off the grid (sub-penny prints, half-penny ticks,
    // corrupt input) get the out-of-window answer and live in the overflow map, so two prices never share a slot.
    [[nodiscard]] std::int32_t index_of(Price px) const noexcept {
        // One division: the base is on the grid, so px is on the grid exactly when its offset is.
        const std::int64_t d = px.v - base_.v;
        const std::int64_t q = d / tick_.v;
        if (d != q * tick_.v) [[unlikely]] return window_;
        return q < 0 ? -1 : q >= window_ ? window_ : static_cast<std::int32_t>(q);
    }
    // Slot of the highest grid price at or below px, clamped to [-1, window].
    [[nodiscard]] std::int32_t floor_index(Price px) const noexcept {
        const std::int64_t d = px.v - base_.v;
        const std::int64_t i = d >= 0 ? d / tick_.v : -((-d + tick_.v - 1) / tick_.v);
        return i < 0 ? -1 : i >= window_ ? window_ : static_cast<std::int32_t>(i);
    }
    [[nodiscard]] Price price_of(std::int32_t idx) const noexcept { return Price{base_.v + idx * tick_.v}; }

    void centre_on(Price px) noexcept {
        const std::int64_t on_grid = px.v - ((px.v % tick_.v) + tick_.v) % tick_.v;  // base stays on the tick grid
        base_ = Price{on_grid - (window_ / 2) * tick_.v};
        initialised_ = true;
    }

    void set_near(Side side, std::int32_t idx, std::int64_t q) noexcept {
        auto& lvl = side == Side::Buy ? bid_ : ask_;
        lvl[static_cast<std::size_t>(idx)] = q;
        if (side == Side::Buy) {
            if (q > 0 && idx > best_bid_) best_bid_ = idx;
            else if (q == 0 && idx == best_bid_) best_bid_ = scan_down(bid_, idx);
        } else {
            if (q > 0 && (best_ask_ < 0 || idx < best_ask_)) best_ask_ = idx;
            else if (q == 0 && idx == best_ask_) best_ask_ = scan_up(ask_, idx);
        }
    }

    void set_far(Side side, Price px, std::int64_t q) {
        auto& far = side == Side::Buy ? far_bid_ : far_ask_;
        if (q == 0) far.erase(px.v);
        else far[px.v] = q;
        // Cache the extremes so top() never walks the tree.
        far_bid_max_ = far_bid_.empty() ? kNoFar : far_bid_.rbegin()->first;
        far_ask_min_ = far_ask_.empty() ? kNoFar : far_ask_.begin()->first;
    }

    // Re-centre only when the anchor touch is outside the inner part of the window. The anchor is
    // the best bid when there is one (the best ask otherwise), so a stub quote on the far side can
    // never make the window flip back and forth between the two sides. The common case is two
    // integer compares on the array index; the overflow is only consulted when it holds the touch.
    void maybe_recentre(Side) {
        const bool far_bid_wins = far_bid_max_ != kNoFar && (best_bid_ < 0 || far_bid_max_ > price_of(best_bid_).v);
        if (best_bid_ >= 0 && !far_bid_wins) [[likely]] {
            if (best_bid_ >= margin_ && best_bid_ < window_ - margin_) [[likely]] return;
            recentre(price_of(best_bid_));
            return;
        }
        const BookTop t = top();
        const Price touch = !t.bid.is_none() ? t.bid : t.ask;
        if (touch.is_none()) return;
        const std::int32_t idx = floor_index(touch);
        if (idx >= margin_ && idx < window_ - margin_) return;
        recentre(touch);
    }

    void recentre(Price around) {
        std::vector<std::pair<std::int64_t, std::int64_t>> bids(far_bid_.begin(), far_bid_.end());
        std::vector<std::pair<std::int64_t, std::int64_t>> asks(far_ask_.begin(), far_ask_.end());
        for (std::int32_t i = 0; i < window_; ++i) {
            if (bid_[static_cast<std::size_t>(i)] > 0) bids.emplace_back(price_of(i).v, bid_[static_cast<std::size_t>(i)]);
            if (ask_[static_cast<std::size_t>(i)] > 0) asks.emplace_back(price_of(i).v, ask_[static_cast<std::size_t>(i)]);
        }
        clear();
        centre_on(around);
        ++recentres_;
        for (auto& [p, q] : bids) {
            const auto i = index_of(Price{p});
            if (i >= 0 && i < window_) set_near(Side::Buy, i, q); else set_far(Side::Buy, Price{p}, q);
        }
        for (auto& [p, q] : asks) {
            const auto i = index_of(Price{p});
            if (i >= 0 && i < window_) set_near(Side::Sell, i, q); else set_far(Side::Sell, Price{p}, q);
        }
    }

    static std::int32_t scan_down(const std::vector<std::int64_t>& v, std::int32_t from) noexcept {
        for (std::int32_t i = from - 1; i >= 0; --i) if (v[static_cast<std::size_t>(i)] > 0) return i;
        return -1;
    }
    std::int32_t scan_up(const std::vector<std::int64_t>& v, std::int32_t from) const noexcept {
        for (std::int32_t i = from + 1; i < window_; ++i) if (v[static_cast<std::size_t>(i)] > 0) return i;
        return -1;
    }

    Price tick_;
    std::int32_t window_;
    std::int32_t margin_;
    Price base_{0};
    bool initialised_{false};
    std::vector<std::int64_t> bid_;
    std::vector<std::int64_t> ask_;
    std::map<std::int64_t, std::int64_t> far_bid_;
    std::map<std::int64_t, std::int64_t> far_ask_;
    static constexpr std::int64_t kNoFar = std::numeric_limits<std::int64_t>::min();
    std::int64_t far_bid_max_{kNoFar};
    std::int64_t far_ask_min_{kNoFar};
    std::int32_t best_bid_{-1};
    std::int32_t best_ask_{-1};
    std::uint64_t recentres_{0};
};

}  // namespace qa

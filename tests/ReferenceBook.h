#pragma once

// A deliberately simple order book used as a test oracle. It is written for
// obviousness, not speed (std::map of std::list), and shares no code with the
// real implementation. Its semantics follow the documented contract in
// OrderBook.h.

#include <algorithm>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <vector>

#include "orderbook/OrderBook.h"

namespace ob::test {

class ReferenceBook {
 public:
  explicit ReferenceBook(const BookConfig& c) : config_(c) {}

  ExecutionResult add(const OrderRequest& r, std::vector<Trade>& trades) {
    if (r.quantity <= 0 || r.quantity > kMaxQuantity) {
      return reject(Reason::InvalidQuantity);
    }
    if (r.price < config_.minPrice || r.price > config_.maxPrice) {
      return reject(Reason::PriceOutOfRange);
    }
    if (find(r.id)) return reject(Reason::DuplicateOrderId);
    return execute(r, trades);
  }

  bool cancel(OrderId id) {
    for (auto* side : {&bids_, &asks_}) {
      for (auto lvl = side->begin(); lvl != side->end(); ++lvl) {
        auto& q = lvl->second;
        auto it = std::find_if(q.begin(), q.end(),
                               [&](const OrderInfo& o) { return o.id == id; });
        if (it != q.end()) {
          q.erase(it);
          if (q.empty()) side->erase(lvl);
          return true;
        }
      }
    }
    return false;
  }

  ExecutionResult modify(OrderId id, Price price, Quantity qty,
                         std::vector<Trade>& trades) {
    const auto existing = find(id);
    if (!existing) return reject(Reason::UnknownOrderId);
    if (qty <= 0 || qty > kMaxQuantity) return reject(Reason::InvalidQuantity);
    if (price < config_.minPrice || price > config_.maxPrice) {
      return reject(Reason::PriceOutOfRange);
    }
    if (price == existing->price && qty <= existing->remaining) {
      for (auto& o : book(existing->side)[price]) {
        if (o.id == id) o.remaining = qty;
      }
      return {OrderStatus::Resting, Reason::None, 0};
    }
    cancel(id);
    return execute(
        {id, existing->user, existing->side, price, qty, TimeInForce::GTC},
        trades);
  }

  std::optional<OrderInfo> find(OrderId id) const {
    for (const auto* side : {&bids_, &asks_}) {
      for (const auto& [px, q] : *side) {
        for (const auto& o : q) {
          if (o.id == id) return o;
        }
      }
    }
    return std::nullopt;
  }

  std::optional<Price> bestBid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.rbegin()->first;
  }
  std::optional<Price> bestAsk() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
  }

  std::vector<LevelInfo> depth(Side side) const {
    std::vector<LevelInfo> out;
    auto emit = [&](const auto& lvl) {
      Quantity total = 0;
      for (const auto& o : lvl.second) total += o.remaining;
      out.push_back(
          {lvl.first, total, static_cast<std::uint32_t>(lvl.second.size())});
    };
    if (side == Side::Buy) {
      std::for_each(bids_.rbegin(), bids_.rend(), emit);
    } else {
      std::for_each(asks_.begin(), asks_.end(), emit);
    }
    return out;
  }

  std::size_t orderCount() const {
    std::size_t n = 0;
    for (const auto* side : {&bids_, &asks_}) {
      for (const auto& [px, q] : *side) n += q.size();
    }
    return n;
  }

 private:
  using Levels = std::map<Price, std::list<OrderInfo>>;

  static ExecutionResult reject(Reason r) {
    return {OrderStatus::Rejected, r, 0};
  }

  Levels& book(Side s) { return s == Side::Buy ? bids_ : asks_; }

  // Maker levels in the order a taker on side `s` would visit them.
  std::vector<Price> makerPrices(Side s, Price limit) const {
    std::vector<Price> out;
    if (s == Side::Buy) {
      for (const auto& [px, q] : asks_) {
        if (px > limit) break;
        out.push_back(px);
      }
    } else {
      for (auto it = bids_.rbegin(); it != bids_.rend(); ++it) {
        if (it->first < limit) break;
        out.push_back(it->first);
      }
    }
    return out;
  }

  ExecutionResult execute(const OrderRequest& r, std::vector<Trade>& trades) {
    Levels& makers = book(opposite(r.side));
    const std::vector<Price> prices = makerPrices(r.side, r.price);

    if (r.tif == TimeInForce::FOK) {
      Quantity available = 0;
      bool blocked = false;
      for (Price px : prices) {
        for (const auto& o : makers[px]) {
          if (o.user == r.user) {
            blocked = true;
            break;
          }
          available += o.remaining;
        }
        if (blocked) break;
      }
      if (available < r.quantity) {
        return {OrderStatus::Cancelled, Reason::NotFillable, 0};
      }
    }

    Quantity remaining = r.quantity;
    bool selfTrade = false;
    for (Price px : prices) {
      auto& q = makers[px];
      while (!q.empty() && remaining > 0) {
        OrderInfo& maker = q.front();
        if (maker.user == r.user) {
          selfTrade = true;
          break;
        }
        const Quantity qty = std::min(remaining, maker.remaining);
        trades.push_back({maker.id, r.id, px, qty, r.side});
        maker.remaining -= qty;
        remaining -= qty;
        if (maker.remaining == 0) q.pop_front();
      }
      if (q.empty()) makers.erase(px);
      if (selfTrade || remaining == 0) break;
    }

    const Quantity filled = r.quantity - remaining;
    if (remaining == 0) return {OrderStatus::Filled, Reason::None, filled};
    if (selfTrade) return {OrderStatus::Cancelled, Reason::SelfTrade, filled};
    if (r.tif != TimeInForce::GTC) {
      return {OrderStatus::Cancelled, Reason::None, filled};
    }
    book(r.side)[r.price].push_back({r.id, r.user, r.side, r.price, remaining});
    return {OrderStatus::Resting, Reason::None, filled};
  }

  BookConfig config_;
  Levels bids_;
  Levels asks_;
};

}  // namespace ob::test

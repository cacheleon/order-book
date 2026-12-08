#pragma once

#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <unordered_map>
#include <vector>

#include "orderbook/OrderPool.h"
#include "orderbook/PriceLadder.h"
#include "orderbook/Types.h"

namespace ob {

struct BookConfig {
  Price minPrice = 0;  // lowest valid price, in ticks (inclusive)
  Price maxPrice = 0;  // highest valid price, in ticks (inclusive)
  std::size_t expectedOrders = 1 << 16;  // pre-sizes the pool and id index
};

struct OrderInfo {
  OrderId id;
  UserId user;
  Side side;
  Price price;
  Quantity remaining;

  friend bool operator==(const OrderInfo&, const OrderInfo&) = default;
};

struct LevelInfo {
  Price price;
  Quantity quantity;
  std::uint32_t orders;

  friend bool operator==(const LevelInfo&, const LevelInfo&) = default;
};

// A single-instrument limit order book with price-time (FIFO) priority.
//
// Semantics:
//  * Trades execute at the resting (maker) order's price.
//  * Self-trade prevention, "cancel newest": when an incoming order reaches a
//    resting order from the same user, matching stops and the incoming
//    order's remainder is cancelled. The book therefore never crosses.
//  * modify() that keeps the price and does not increase the quantity amends
//    in place and keeps time priority. Any other modify is cancel/replace:
//    the order loses priority and re-enters exactly like a new GTC order
//    (it may trade, or be cancelled by self-trade prevention).
//
// Not thread-safe: a matching engine typically owns one book per instrument on
// a single thread.
class OrderBook {
 public:
  // Throws std::invalid_argument if the price band is empty or too large.
  explicit OrderBook(const BookConfig& config);

  // Trades produced by the call are appended to `trades`.
  ExecutionResult add(const OrderRequest& request, std::vector<Trade>& trades);

  // Returns false if no resting order has this id.
  bool cancel(OrderId id);

  // Changes a resting order's price and/or remaining quantity. A rejected
  // modify (unknown id, bad price or quantity) leaves the order untouched.
  ExecutionResult modify(OrderId id, Price newPrice, Quantity newQuantity,
                         std::vector<Trade>& trades);

  std::optional<Price> bestBid() const;
  std::optional<Price> bestAsk() const;

  // Total resting quantity at a price (0 if none or out of range).
  Quantity volumeAt(Side side, Price price) const;

  // Up to `maxLevels` levels from the best price outward.
  std::vector<LevelInfo> depth(Side side, std::size_t maxLevels) const;

  std::optional<OrderInfo> find(OrderId id) const;
  bool contains(OrderId id) const { return index_.contains(id); }
  std::size_t orderCount() const noexcept { return index_.size(); }

  Price minPrice() const noexcept { return config_.minPrice; }
  Price maxPrice() const noexcept { return config_.maxPrice; }

  // Full structural consistency check, O(levels + orders). For tests and
  // debugging. Returns an empty string if consistent, else a description.
  std::string checkInvariants() const;

  // Prints up to 10 levels per side.
  friend std::ostream& operator<<(std::ostream& os, const OrderBook& book);

 private:
  template <Side S>
  ExecutionResult execute(const OrderRequest& request,
                          std::vector<Trade>& trades);
  template <Side S>
  Quantity fillableQuantity(const OrderRequest& request) const;

  void rest(const OrderRequest& request, Quantity remaining);
  // Unlinks and frees a node; the caller removes it from index_.
  void remove(Side side, std::int32_t level, std::uint32_t nodeIdx);
  ExecutionResult validate(Price price, Quantity quantity) const;

  std::int32_t toLevel(Price p) const {
    return static_cast<std::int32_t>(p - config_.minPrice);
  }
  Price toPrice(std::int32_t level) const { return config_.minPrice + level; }

  detail::PriceLadder& ladder(Side s) { return s == Side::Buy ? bids_ : asks_; }
  const detail::PriceLadder& ladder(Side s) const {
    return s == Side::Buy ? bids_ : asks_;
  }
  std::int32_t& best(Side s) { return s == Side::Buy ? bestBid_ : bestAsk_; }

  BookConfig config_;
  detail::OrderPool pool_;
  detail::PriceLadder bids_;
  detail::PriceLadder asks_;
  std::int32_t bestBid_ = -1;  // level index, -1 if the side is empty
  std::int32_t bestAsk_ = -1;
  std::unordered_map<OrderId, std::uint32_t> index_;  // id -> pool index
};

}  // namespace ob

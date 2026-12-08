#pragma once

// Deterministic synthetic order flow for benchmarks.
//
// The stream is generated ahead of time by running it against a shadow book,
// so every cancel and modify targets an order that is actually live when the
// operation is replayed, and generation cost never lands in a timed region.
// Replaying the same stream on a fresh book reproduces the same states,
// because the book is deterministic.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <random>
#include <vector>

#include "orderbook/OrderBook.h"

namespace ob::bench {

enum class OpType : std::uint8_t { Add, Cancel, Modify };

struct Op {
  OpType type;
  OrderRequest order;  // Add: the order. Cancel/Modify: id, price, quantity.
};

struct WorkloadConfig {
  std::size_t restingOrders = 100'000;  // book depth to build before timing
  std::size_t operations = 1'000'000;   // timed operations
  double addRatio = 0.50;
  double cancelRatio = 0.35;      // the rest are modifies
  double marketableRatio = 0.10;  // share of adds that cross the spread
  std::uint64_t seed = 42;
};

struct Workload {
  BookConfig book;
  std::vector<Op> warmup;  // builds the resting book; replay untimed
  std::vector<Op> ops;     // the measured stream
};

inline Workload makeWorkload(const WorkloadConfig& cfg) {
  constexpr Price kMid = 1 << 15;
  Workload w;
  w.book = BookConfig{.minPrice = 0,
                      .maxPrice = 2 * kMid,
                      .expectedOrders = cfg.restingOrders * 2};

  OrderBook shadow(w.book);
  std::vector<Trade> trades;
  std::mt19937_64 rng(cfg.seed);
  std::uniform_real_distribution<double> unit(0.0, 1.0);
  // Distance from the touch: most liquidity sits near the top of the book,
  // with a long tail (geometric, mean ~ 20 ticks).
  std::geometric_distribution<Price> distance(0.05);
  std::uniform_int_distribution<Quantity> size(1, 100);
  std::uniform_int_distribution<UserId> user(1, 1000);

  std::vector<OrderId> live;  // lazily pruned: may hold filled/cancelled ids
  OrderId nextId = 1;

  auto touch = [&](Side side) -> Price {
    const auto bid = shadow.bestBid();
    const auto ask = shadow.bestAsk();
    if (side == Side::Buy) return bid ? *bid : (ask ? *ask - 1 : kMid - 1);
    return ask ? *ask : (bid ? *bid + 1 : kMid + 1);
  };

  auto clampPrice = [&](Price p) {
    return std::clamp(p, w.book.minPrice, w.book.maxPrice);
  };

  auto makeAdd = [&](bool allowMarketable) {
    const Side side = unit(rng) < 0.5 ? Side::Buy : Side::Sell;
    Price price;
    if (allowMarketable && unit(rng) < cfg.marketableRatio) {
      // Crosses the spread by a few ticks: takes liquidity, may sweep.
      const Price far = touch(opposite(side));
      price =
          side == Side::Buy ? far + distance(rng) % 5 : far - distance(rng) % 5;
    } else {
      // Passive: joins or sits behind the same-side touch.
      const Price near = touch(side);
      price = side == Side::Buy ? near - distance(rng) : near + distance(rng);
    }
    return OrderRequest{.id = nextId++,
                        .user = user(rng),
                        .side = side,
                        .price = clampPrice(price),
                        .quantity = size(rng),
                        .tif = TimeInForce::GTC};
  };

  auto apply = [&](const Op& op) {
    trades.clear();
    switch (op.type) {
      case OpType::Add:
        shadow.add(op.order, trades);
        live.push_back(op.order.id);
        break;
      case OpType::Cancel: shadow.cancel(op.order.id); break;
      case OpType::Modify:
        shadow.modify(op.order.id, op.order.price, op.order.quantity, trades);
        break;
    }
  };

  // Picks a random live order, pruning dead ids as it finds them.
  auto pickLive = [&]() -> std::optional<OrderInfo> {
    while (!live.empty()) {
      const std::size_t i = rng() % live.size();
      if (auto info = shadow.find(live[i])) return info;
      live[i] = live.back();
      live.pop_back();
    }
    return std::nullopt;
  };

  while (shadow.orderCount() < cfg.restingOrders) {
    w.warmup.push_back({OpType::Add, makeAdd(/*allowMarketable=*/false)});
    apply(w.warmup.back());
  }

  w.ops.reserve(cfg.operations);
  while (w.ops.size() < cfg.operations) {
    const double r = unit(rng);
    Op op{};
    if (r < cfg.addRatio || shadow.orderCount() < cfg.restingOrders / 2) {
      op = {OpType::Add, makeAdd(/*allowMarketable=*/true)};
    } else if (auto target = pickLive()) {
      op.type =
          r < cfg.addRatio + cfg.cancelRatio ? OpType::Cancel : OpType::Modify;
      op.order.id = target->id;
      if (op.type == OpType::Modify) {
        // Half amend size in place, half re-price near the old price.
        if (unit(rng) < 0.5) {
          op.order.price = target->price;
          op.order.quantity = std::max<Quantity>(1, target->remaining / 2);
        } else {
          const Price shift = distance(rng) % 10 - 5;
          op.order.price = clampPrice(target->price + shift);
          op.order.quantity = size(rng);
        }
      }
    } else {
      continue;
    }
    w.ops.push_back(op);
    apply(op);
  }
  return w;
}

// Applies one operation; returns the number of trades it produced.
inline std::size_t apply(OrderBook& book, const Op& op,
                         std::vector<Trade>& trades) {
  trades.clear();
  switch (op.type) {
    case OpType::Add: book.add(op.order, trades); break;
    case OpType::Cancel: book.cancel(op.order.id); break;
    case OpType::Modify:
      book.modify(op.order.id, op.order.price, op.order.quantity, trades);
      break;
  }
  return trades.size();
}

}  // namespace ob::bench

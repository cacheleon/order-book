// Randomized differential test: drive the real book and the reference book
// with the same operation stream and require identical results, trades, and
// book state after every operation, plus a full invariant check.

#include <gtest/gtest.h>

#include <random>
#include <sstream>
#include <vector>

#include "ReferenceBook.h"
#include "orderbook/OrderBook.h"

namespace ob {
namespace {

struct Scenario {
  const char* name;
  Price minPrice;
  Price maxPrice;
  int users;  // few users => frequent self-trade prevention
  int ops;
  int seeds;
};

std::ostream& operator<<(std::ostream& os, const Scenario& s) {
  return os << s.name;
}

class Differential : public ::testing::TestWithParam<Scenario> {};

TEST_P(Differential, MatchesReferenceBook) {
  const Scenario& sc = GetParam();
  for (int seed = 1; seed <= sc.seeds; ++seed) {
    const BookConfig cfg{.minPrice = sc.minPrice, .maxPrice = sc.maxPrice};
    OrderBook book(cfg);
    test::ReferenceBook ref(cfg);
    std::mt19937_64 rng(static_cast<std::uint64_t>(seed));

    // Prices slightly outside the band exercise rejection.
    std::uniform_int_distribution<Price> price(sc.minPrice - 2,
                                               sc.maxPrice + 2);
    std::uniform_int_distribution<Quantity> qty(-1, 20);
    std::uniform_int_distribution<UserId> user(1,
                                               static_cast<UserId>(sc.users));
    std::uniform_int_distribution<int> op(0, 99);
    std::uniform_int_distribution<int> tif(0, 2);
    // Occasionally huge, to exercise the quantity cap and large level totals.
    auto drawQty = [&]() -> Quantity {
      switch (rng() % 100) {
        case 0: return kMaxQuantity;
        case 1: return kMaxQuantity + 1;
        case 2: return INT64_MAX;
        default: return qty(rng);
      }
    };
    std::vector<OrderId> ids;  // may contain ids that are no longer live
    OrderId nextId = 1;

    for (int step = 0; step < sc.ops; ++step) {
      std::vector<Trade> got, want;
      std::ostringstream what;
      const int o = op(rng);

      auto pickId = [&]() -> OrderId {
        if (ids.empty() || rng() % 10 == 0) return nextId + 1000;  // unknown
        return ids[rng() % ids.size()];
      };

      if (o < 55) {
        OrderRequest r{.id = nextId++,
                       .user = user(rng),
                       .side = rng() % 2 ? Side::Buy : Side::Sell,
                       .price = price(rng),
                       .quantity = drawQty(),
                       .tif = static_cast<TimeInForce>(tif(rng))};
        if (!ids.empty() && rng() % 50 == 0) {
          r.id = ids[rng() % ids.size()];  // possibly a duplicate
        }
        what << "add id=" << r.id << " user=" << r.user << ' ' << r.side << ' '
             << r.quantity << '@' << r.price << ' ' << toString(r.tif);
        const auto a = book.add(r, got);
        const auto b = ref.add(r, want);
        ASSERT_EQ(a, b) << what.str() << " seed " << seed << " step " << step;
        ids.push_back(r.id);
      } else if (o < 80) {
        const OrderId id = pickId();
        what << "cancel id=" << id;
        ASSERT_EQ(book.cancel(id), ref.cancel(id))
            << what.str() << " seed " << seed << " step " << step;
      } else {
        const OrderId id = pickId();
        const Price p =
            rng() % 2 && ref.find(id) ? ref.find(id)->price : price(rng);
        const Quantity q = drawQty();
        what << "modify id=" << id << ' ' << q << '@' << p;
        const auto a = book.modify(id, p, q, got);
        const auto b = ref.modify(id, p, q, want);
        ASSERT_EQ(a, b) << what.str() << " seed " << seed << " step " << step;
      }

      ASSERT_EQ(got, want) << what.str() << " seed " << seed << " step "
                           << step;
      ASSERT_EQ(book.bestBid(), ref.bestBid()) << what.str();
      ASSERT_EQ(book.bestAsk(), ref.bestAsk()) << what.str();
      ASSERT_EQ(book.orderCount(), ref.orderCount()) << what.str();

      // Full comparison is O(book); do it periodically and at the end.
      if (step % 50 == 0 || step == sc.ops - 1) {
        ASSERT_EQ(book.checkInvariants(), "")
            << what.str() << " seed " << seed << " step " << step;
        ASSERT_EQ(book.depth(Side::Buy, SIZE_MAX), ref.depth(Side::Buy));
        ASSERT_EQ(book.depth(Side::Sell, SIZE_MAX), ref.depth(Side::Sell));
        for (const OrderId id : ids) {
          ASSERT_EQ(book.find(id), ref.find(id)) << "order " << id;
        }
      }
    }
  }
}

INSTANTIATE_TEST_SUITE_P(
    Scenarios, Differential,
    ::testing::Values(
        // Narrow band: dense levels, lots of crossing and sweeping.
        Scenario{"narrow", 100, 120, 6, 3000, 20},
        // Band spanning several bitmap words.
        Scenario{"wide", 0, 500, 20, 3000, 20},
        // Two users: self-trade prevention on almost every cross.
        Scenario{"two_users", 0, 70, 2, 3000, 20},
        // Single-tick band.
        Scenario{"single_level", 7, 7, 4, 1000, 10},
        // Negative prices across a word boundary.
        Scenario{"negative", -100, 30, 8, 2000, 10}),
    [](const auto& p) { return std::string(p.param.name); });

}  // namespace
}  // namespace ob

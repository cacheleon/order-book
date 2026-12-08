#include <gtest/gtest.h>

#include <stdexcept>
#include <vector>

#include "orderbook/OrderBook.h"

namespace ob {
namespace {

constexpr Price kMin = 10000;
constexpr Price kMax = 11000;

class OrderBookTest : public ::testing::Test {
 protected:
  OrderBook book{BookConfig{.minPrice = kMin, .maxPrice = kMax}};
  std::vector<Trade> trades;

  ExecutionResult add(OrderId id, UserId user, Side side, Price price,
                      Quantity qty, TimeInForce tif = TimeInForce::GTC) {
    return book.add({id, user, side, price, qty, tif}, trades);
  }
  ExecutionResult buy(OrderId id, Price price, Quantity qty,
                      TimeInForce tif = TimeInForce::GTC) {
    return add(id, /*user=*/id, Side::Buy, price, qty, tif);
  }
  ExecutionResult sell(OrderId id, Price price, Quantity qty,
                       TimeInForce tif = TimeInForce::GTC) {
    return add(id, /*user=*/id, Side::Sell, price, qty, tif);
  }

  void TearDown() override { EXPECT_EQ(book.checkInvariants(), ""); }
};

const ExecutionResult kResting{OrderStatus::Resting, Reason::None, 0};

// --- Resting and top of book ---------------------------------------------

TEST_F(OrderBookTest, EmptyBookHasNoTopOfBook) {
  EXPECT_FALSE(book.bestBid());
  EXPECT_FALSE(book.bestAsk());
  EXPECT_EQ(book.orderCount(), 0u);
}

TEST_F(OrderBookTest, NonCrossingOrdersRest) {
  EXPECT_EQ(buy(1, 10000, 10), kResting);
  EXPECT_EQ(buy(2, 10050, 5), kResting);
  EXPECT_EQ(sell(3, 10100, 7), kResting);
  EXPECT_EQ(sell(4, 10200, 9), kResting);

  EXPECT_TRUE(trades.empty());
  EXPECT_EQ(book.bestBid(), 10050);
  EXPECT_EQ(book.bestAsk(), 10100);
  EXPECT_EQ(book.orderCount(), 4u);
  EXPECT_EQ(book.volumeAt(Side::Buy, 10000), 10);
  EXPECT_EQ(book.volumeAt(Side::Sell, 10200), 9);
}

TEST_F(OrderBookTest, DepthAggregatesLevelsFromTheTouch) {
  buy(1, 10000, 10);
  buy(2, 10000, 5);
  buy(3, 10010, 1);
  sell(4, 10020, 3);

  EXPECT_EQ(book.depth(Side::Buy, 10),
            (std::vector<LevelInfo>{{10010, 1, 1}, {10000, 15, 2}}));
  EXPECT_EQ(book.depth(Side::Buy, 1), (std::vector<LevelInfo>{{10010, 1, 1}}));
  EXPECT_EQ(book.depth(Side::Sell, 10),
            (std::vector<LevelInfo>{{10020, 3, 1}}));
}

TEST_F(OrderBookTest, PricesAtBothEdgesOfTheBandAreValid) {
  EXPECT_EQ(buy(1, kMin, 1), kResting);
  EXPECT_EQ(sell(2, kMax, 1), kResting);
  EXPECT_EQ(book.bestBid(), kMin);
  EXPECT_EQ(book.bestAsk(), kMax);
}

// --- Matching ------------------------------------------------------------

TEST_F(OrderBookTest, BuyMatchesRestingSellAtMakerPrice) {
  sell(1, 10000, 10);
  const auto r = buy(2, 10050, 10);

  EXPECT_EQ(r, (ExecutionResult{OrderStatus::Filled, Reason::None, 10}));
  EXPECT_EQ(trades, (std::vector<Trade>{{1, 2, 10000, 10, Side::Buy}}));
  EXPECT_EQ(book.orderCount(), 0u);
}

TEST_F(OrderBookTest, SellMatchesRestingBuyAtMakerPrice) {
  buy(1, 10050, 10);
  sell(2, 10000, 10);

  EXPECT_EQ(trades, (std::vector<Trade>{{1, 2, 10050, 10, Side::Sell}}));
}

TEST_F(OrderBookTest, TimePriorityWithinALevel) {
  sell(1, 10000, 10);
  sell(2, 10000, 10);
  sell(3, 10000, 10);
  buy(4, 10000, 25);

  EXPECT_EQ(trades, (std::vector<Trade>{{1, 4, 10000, 10, Side::Buy},
                                        {2, 4, 10000, 10, Side::Buy},
                                        {3, 4, 10000, 5, Side::Buy}}));
  EXPECT_EQ(book.find(3)->remaining, 5);
}

TEST_F(OrderBookTest, PricePriorityAcrossLevels) {
  sell(1, 10030, 10);
  sell(2, 10010, 10);
  sell(3, 10020, 10);
  buy(4, 10030, 30);

  ASSERT_EQ(trades.size(), 3u);
  EXPECT_EQ(trades[0].makerId, 2u);
  EXPECT_EQ(trades[1].makerId, 3u);
  EXPECT_EQ(trades[2].makerId, 1u);
  EXPECT_FALSE(book.bestAsk());
}

TEST_F(OrderBookTest, SweepStopsAtLimitAndRestsRemainder) {
  sell(1, 10010, 10);
  sell(2, 10020, 10);
  const auto r = buy(3, 10015, 25);

  EXPECT_EQ(r, (ExecutionResult{OrderStatus::Resting, Reason::None, 10}));
  EXPECT_EQ(book.bestBid(), 10015);
  EXPECT_EQ(book.volumeAt(Side::Buy, 10015), 15);
  EXPECT_EQ(book.bestAsk(), 10020);
}

TEST_F(OrderBookTest, SellSweepWalksBidsDownward) {
  buy(1, 10020, 5);
  buy(2, 10010, 5);
  buy(3, 10000, 5);
  sell(4, 10005, 100);

  ASSERT_EQ(trades.size(), 2u);
  EXPECT_EQ(trades[0].price, 10020);
  EXPECT_EQ(trades[1].price, 10010);
  EXPECT_EQ(book.bestBid(), 10000);
  EXPECT_EQ(book.bestAsk(), 10005);
}

// --- Time in force -------------------------------------------------------

TEST_F(OrderBookTest, IocCancelsRemainderInsteadOfResting) {
  sell(1, 10000, 5);
  const auto r = buy(2, 10000, 10, TimeInForce::IOC);

  EXPECT_EQ(r, (ExecutionResult{OrderStatus::Cancelled, Reason::None, 5}));
  EXPECT_FALSE(book.bestBid());
  EXPECT_FALSE(book.contains(2));
}

TEST_F(OrderBookTest, IocWithNothingToMatchDoesNothing) {
  const auto r = buy(1, 10000, 10, TimeInForce::IOC);
  EXPECT_EQ(r, (ExecutionResult{OrderStatus::Cancelled, Reason::None, 0}));
  EXPECT_EQ(book.orderCount(), 0u);
}

TEST_F(OrderBookTest, FokFillsAcrossLevelsWhenEnoughLiquidity) {
  sell(1, 10000, 5);
  sell(2, 10050, 5);
  const auto r = buy(3, 10100, 10, TimeInForce::FOK);

  EXPECT_EQ(r, (ExecutionResult{OrderStatus::Filled, Reason::None, 10}));
  EXPECT_EQ(trades.size(), 2u);
}

TEST_F(OrderBookTest, FokWithoutEnoughLiquidityLeavesBookUntouched) {
  sell(1, 10000, 5);
  sell(2, 10100, 50);  // beyond the limit, must not count
  const auto r = buy(3, 10050, 10, TimeInForce::FOK);

  EXPECT_EQ(r,
            (ExecutionResult{OrderStatus::Cancelled, Reason::NotFillable, 0}));
  EXPECT_TRUE(trades.empty());
  EXPECT_EQ(book.find(1)->remaining, 5);
}

TEST_F(OrderBookTest, FokDoesNotCountLiquidityBehindOwnOrder) {
  add(1, /*user=*/7, Side::Sell, 10000, 5);
  add(2, /*user=*/8, Side::Sell, 10000, 50);
  const auto r = add(3, /*user=*/7, Side::Buy, 10000, 10, TimeInForce::FOK);

  EXPECT_EQ(r.status, OrderStatus::Cancelled);
  EXPECT_EQ(r.reason, Reason::NotFillable);
  EXPECT_TRUE(trades.empty());
}

// --- Self-trade prevention ------------------------------------------------

TEST_F(OrderBookTest, SelfTradeCancelsIncomingOrderAndKeepsBookUncrossed) {
  add(1, /*user=*/7, Side::Buy, 10000, 10);
  const auto r = add(2, /*user=*/7, Side::Sell, 10000, 10);

  EXPECT_EQ(r, (ExecutionResult{OrderStatus::Cancelled, Reason::SelfTrade, 0}));
  EXPECT_TRUE(trades.empty());
  EXPECT_FALSE(book.bestAsk());
  EXPECT_EQ(book.find(1)->remaining, 10);
}

TEST_F(OrderBookTest, SelfTradeStopsAfterFillingBetterLiquidity) {
  add(1, /*user=*/8, Side::Sell, 10000, 5);
  add(2, /*user=*/7, Side::Sell, 10010, 5);
  add(3, /*user=*/8, Side::Sell, 10020, 5);
  const auto r = add(4, /*user=*/7, Side::Buy, 10020, 15);

  EXPECT_EQ(r, (ExecutionResult{OrderStatus::Cancelled, Reason::SelfTrade, 5}));
  EXPECT_EQ(trades.size(), 1u);
  EXPECT_FALSE(book.bestBid());
  EXPECT_EQ(book.bestAsk(), 10010);
}

// Regression: findPrevNonEmptyFrom re-scanned the first 64-level word without
// its mask, so a sell blocked by the same user's bid in the lowest 64 levels
// looped forever.
TEST_F(OrderBookTest, RegressionSelfTradeNearBottomOfBandTerminates) {
  add(1, /*user=*/7, Side::Buy, kMin + 10, 10);
  const auto r = add(2, /*user=*/7, Side::Sell, kMin, 10);
  EXPECT_EQ(r.reason, Reason::SelfTrade);
}

// --- Validation ----------------------------------------------------------

// Regression: out-of-band prices used to be clamped onto the edge level, so a
// bid at half the minimum price could be filled at the minimum.
TEST_F(OrderBookTest, RegressionOutOfBandPriceIsRejected) {
  EXPECT_EQ(buy(1, kMin - 1, 10).reason, Reason::PriceOutOfRange);
  EXPECT_EQ(sell(2, kMax + 1, 10).reason, Reason::PriceOutOfRange);
  EXPECT_EQ(buy(3, kMin / 2, 10).reason, Reason::PriceOutOfRange);
  sell(4, kMin, 10);
  EXPECT_TRUE(trades.empty());
  EXPECT_EQ(book.orderCount(), 1u);
}

// Regression: a second order with a live id overwrote the index and orphaned
// the first order, which could then never be cancelled.
TEST_F(OrderBookTest, RegressionDuplicateIdIsRejected) {
  buy(5, 10000, 10);
  const auto r = buy(5, 10010, 10);

  EXPECT_EQ(
      r, (ExecutionResult{OrderStatus::Rejected, Reason::DuplicateOrderId, 0}));
  EXPECT_TRUE(book.cancel(5));
  EXPECT_EQ(book.orderCount(), 0u);
}

TEST_F(OrderBookTest, IdCanBeReusedAfterOrderIsGone) {
  buy(1, 10000, 10);
  sell(2, 10000, 10);  // fills id 1
  EXPECT_EQ(buy(1, 10000, 3), kResting);
}

TEST_F(OrderBookTest, NonPositiveQuantityIsRejected) {
  EXPECT_EQ(buy(1, 10000, 0).reason, Reason::InvalidQuantity);
  EXPECT_EQ(buy(2, 10000, -5).reason, Reason::InvalidQuantity);
  EXPECT_EQ(book.orderCount(), 0u);
}

// Regression: quantities were unbounded, so two resting INT64_MAX orders
// overflowed the level total (signed overflow, UB).
TEST_F(OrderBookTest, RegressionQuantityAboveMaximumIsRejected) {
  EXPECT_EQ(buy(1, 10000, kMaxQuantity).status, OrderStatus::Resting);
  EXPECT_EQ(buy(2, 10000, kMaxQuantity + 1).reason, Reason::InvalidQuantity);
  EXPECT_EQ(buy(3, 10000, INT64_MAX).reason, Reason::InvalidQuantity);
  EXPECT_EQ(book.modify(1, 10000, INT64_MAX, trades).reason,
            Reason::InvalidQuantity);
  EXPECT_EQ(book.volumeAt(Side::Buy, 10000), kMaxQuantity);
}

TEST(OrderBookConfig, InvalidBandThrows) {
  EXPECT_THROW(OrderBook({.minPrice = 10, .maxPrice = 9}),
               std::invalid_argument);
  EXPECT_THROW(OrderBook({.minPrice = 0, .maxPrice = Price{1} << 30}),
               std::invalid_argument);
  EXPECT_NO_THROW(OrderBook({.minPrice = 5, .maxPrice = 5}));
  // At most 2^24 levels: a span of exactly 2^24 ticks (2^24 + 1 levels) is
  // rejected. The largest valid band allocates ~800 MB, so it isn't built here.
  constexpr Price kSpan = Price{1} << 24;
  EXPECT_THROW(OrderBook({.minPrice = -1, .maxPrice = kSpan - 1}),
               std::invalid_argument);
  EXPECT_NO_THROW(OrderBook({.minPrice = -1, .maxPrice = (kSpan >> 4) - 2}));
}

TEST(OrderBookConfig, NegativePricesWork) {
  OrderBook book({.minPrice = -100, .maxPrice = 100});
  std::vector<Trade> trades;
  book.add({1, 1, Side::Sell, -50, 10, TimeInForce::GTC}, trades);
  book.add({2, 2, Side::Buy, -40, 4, TimeInForce::GTC}, trades);
  ASSERT_EQ(trades.size(), 1u);
  EXPECT_EQ(trades[0].price, -50);
  EXPECT_EQ(book.checkInvariants(), "");
}

// --- Cancel --------------------------------------------------------------

TEST_F(OrderBookTest, CancelRemovesOrderAndUpdatesTopOfBook) {
  buy(1, 10010, 10);
  buy(2, 10000, 10);
  EXPECT_TRUE(book.cancel(1));

  EXPECT_EQ(book.bestBid(), 10000);
  EXPECT_FALSE(book.contains(1));
  sell(3, 10010, 10);
  EXPECT_TRUE(trades.empty());
}

TEST_F(OrderBookTest, CancelUnknownOrTwiceReturnsFalse) {
  EXPECT_FALSE(book.cancel(42));
  buy(1, 10000, 10);
  EXPECT_TRUE(book.cancel(1));
  EXPECT_FALSE(book.cancel(1));
}

TEST_F(OrderBookTest, CancelPartiallyFilledOrder) {
  sell(1, 10000, 50);
  buy(2, 10000, 20);
  EXPECT_TRUE(book.cancel(1));
  EXPECT_EQ(book.volumeAt(Side::Sell, 10000), 0);
  EXPECT_FALSE(book.bestAsk());
}

TEST_F(OrderBookTest, CancelFromMiddleOfQueuePreservesOrder) {
  sell(1, 10000, 1);
  sell(2, 10000, 1);
  sell(3, 10000, 1);
  book.cancel(2);
  buy(4, 10000, 2);
  ASSERT_EQ(trades.size(), 2u);
  EXPECT_EQ(trades[0].makerId, 1u);
  EXPECT_EQ(trades[1].makerId, 3u);
}

// --- Modify --------------------------------------------------------------

TEST_F(OrderBookTest, ModifyDownSamePriceKeepsPriority) {
  sell(1, 10000, 10);
  sell(2, 10000, 10);
  EXPECT_EQ(book.modify(1, 10000, 4, trades), kResting);
  EXPECT_EQ(book.volumeAt(Side::Sell, 10000), 14);

  buy(3, 10000, 4);
  ASSERT_EQ(trades.size(), 1u);
  EXPECT_EQ(trades[0].makerId, 1u);
}

TEST_F(OrderBookTest, ModifyUpLosesPriority) {
  sell(1, 10000, 10);
  sell(2, 10000, 10);
  book.modify(1, 10000, 11, trades);
  EXPECT_EQ(book.volumeAt(Side::Sell, 10000), 21);

  buy(3, 10000, 10);
  ASSERT_EQ(trades.size(), 1u);
  EXPECT_EQ(trades[0].makerId, 2u);
}

TEST_F(OrderBookTest, ModifyPriceCanTrade) {
  buy(1, 10000, 10);
  sell(2, 10050, 10);
  const auto r = book.modify(1, 10050, 10, trades);

  EXPECT_EQ(r, (ExecutionResult{OrderStatus::Filled, Reason::None, 10}));
  EXPECT_EQ(trades, (std::vector<Trade>{{2, 1, 10050, 10, Side::Buy}}));
}

TEST_F(OrderBookTest, RejectedModifyLeavesOrderUntouched) {
  buy(1, 10000, 10);
  EXPECT_EQ(book.modify(1, kMax + 1, 10, trades).reason,
            Reason::PriceOutOfRange);
  EXPECT_EQ(book.modify(1, 10000, 0, trades).reason, Reason::InvalidQuantity);
  EXPECT_EQ(book.modify(99, 10000, 1, trades).reason, Reason::UnknownOrderId);
  EXPECT_EQ(book.find(1), (OrderInfo{1, 1, Side::Buy, 10000, 10}));
}

TEST_F(OrderBookTest, ModifyKeepsUser) {
  add(1, /*user=*/7, Side::Buy, 10000, 10);
  add(2, /*user=*/7, Side::Sell, 10050, 10);
  const auto r = book.modify(1, 10050, 10, trades);
  EXPECT_EQ(r.reason, Reason::SelfTrade);
}

// --- Larger scenario -----------------------------------------------------

TEST_F(OrderBookTest, ManyLevelsAcrossBitmapWords) {
  // Levels spread over several 64-bit words on both sides.
  for (OrderId i = 0; i < 200; ++i) {
    buy(1000 + i, kMin + static_cast<Price>(i), 1);
    sell(2000 + i, kMax - static_cast<Price>(i), 1);
  }
  EXPECT_EQ(book.bestBid(), kMin + 199);
  EXPECT_EQ(book.bestAsk(), kMax - 199);

  for (OrderId i = 0; i < 200; ++i) {
    ASSERT_TRUE(book.cancel(1000 + 199 - i));
    ASSERT_TRUE(book.cancel(2000 + 199 - i));
    ASSERT_EQ(book.checkInvariants(), "") << "after cancel " << i;
  }
  EXPECT_EQ(book.orderCount(), 0u);
}

}  // namespace
}  // namespace ob

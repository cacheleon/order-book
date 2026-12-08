// A short walk through the order book API. Prices are in ticks (here 1 tick =
// $0.01, so 10000 = $100.00).
#include <iostream>
#include <vector>

#include "orderbook/OrderBook.h"

using namespace ob;

int main() {
  OrderBook book({.minPrice = 9000, .maxPrice = 11000});
  std::vector<Trade> trades;

  auto submit = [&](const OrderRequest& r) {
    trades.clear();
    const ExecutionResult res = book.add(r, trades);
    std::cout << toString(r.side) << ' ' << r.quantity << " @ " << r.price
              << " (" << toString(r.tif) << ", id " << r.id << ") -> " << res
              << '\n';
    for (const Trade& t : trades) std::cout << "  trade " << t << '\n';
  };

  // OrderRequest fields: {id, user, side, price, quantity, time in force}.
  using enum Side;
  using enum TimeInForce;

  // Build a small book: three asks and two bids from different users.
  submit({1, 10, Sell, 10010, 50, GTC});
  submit({2, 11, Sell, 10010, 30, GTC});
  submit({3, 12, Sell, 10020, 40, GTC});
  submit({4, 13, Buy, 10000, 25, GTC});
  submit({5, 14, Buy, 9990, 60, GTC});
  std::cout << '\n' << book << '\n';

  // An aggressive buy sweeps 10010 in time priority (id 1, then id 2) and
  // rests its remainder at 10015.
  submit({6, 15, Buy, 10015, 100, GTC});
  std::cout << '\n' << book << '\n';

  // FOK for more than is available does nothing; IOC takes what it can.
  submit({7, 16, Sell, 9990, 500, FOK});
  submit({8, 16, Sell, 9990, 500, IOC});

  // Self-trade prevention: user 12 crossing its own resting ask is cancelled.
  submit({9, 12, Buy, 10020, 10, GTC});

  // Rejections leave the book unchanged.
  submit({3, 99, Buy, 9000, 1, GTC});   // id 3 is still resting
  submit({10, 99, Buy, 5000, 1, GTC});  // below the price band

  std::cout << '\n' << book;
}

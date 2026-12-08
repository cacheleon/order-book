# order-book

A single-instrument limit order book and matching engine in C++20, with
price-time (FIFO) priority, GTC / IOC / FOK orders, self-trade prevention,
and amend-in-place.

The book is built for predictable latency: orders live in a pre-sized pool
with a free list, prices are integers, top of book is O(1), and price levels
are found with a bitmap scan rather than a tree walk. The one remaining
allocation per resting order is the id index's hash-map node (see
[Possible extensions](#possible-extensions)). Correctness is checked by a
randomized differential test against an independent reference implementation,
under AddressSanitizer and UBSan.

```cpp
#include "orderbook/OrderBook.h"

ob::OrderBook book({.minPrice = 9000, .maxPrice = 11000});  // prices in ticks
std::vector<ob::Trade> trades;

book.add({.id = 1, .user = 10, .side = ob::Side::Sell, .price = 10010, .quantity = 50}, trades);
auto r = book.add({.id = 2, .user = 11, .side = ob::Side::Buy, .price = 10015, .quantity = 80}, trades);
// r == {Resting, None, filled=50}; trades == [{maker=1, taker=2, px=10010, qty=50}]
// book.bestBid() == 10015 (30 resting), book.bestAsk() == nullopt
```

`examples/demo.cpp` walks through every order type and outcome.

## Semantics

| Behaviour | Rule |
|---|---|
| Priority | Best price first, then arrival order within a price level. |
| Trade price | Always the resting (maker) order's price. |
| `GTC` | Matches what it can; the remainder rests. |
| `IOC` | Matches what it can; the remainder is cancelled. |
| `FOK` | Fills completely, or the book is left untouched (`NotFillable`). |
| Self-trade prevention | *Cancel newest*: when an incoming order reaches a resting order from the same user, matching stops and the incoming remainder is cancelled (`SelfTrade`). Fills against better-priced liquidity before that point stand. The book can therefore never cross. |
| `modify` | Same price and quantity not increased: amended in place, **keeps** time priority. Anything else: cancel/replace, **loses** priority, and re-enters exactly like a new GTC order (it may trade, or be cancelled by self-trade prevention). |
| Validation | `quantity <= 0` or above `kMaxQuantity`, a price outside `[minPrice, maxPrice]`, or an id that is already resting is rejected and leaves the book unchanged. A rejected `modify` leaves the original order untouched. |

Every `add` / `modify` returns an `ExecutionResult {status, reason, filled}`;
trades are appended to a caller-owned vector so the caller controls its
allocation.

## Design

```
            bids_ (PriceLadder)                 asks_ (PriceLadder)
 bitmap:  ...0010110|0000001...           ...1000000|0101100...
                  │                                  │
 levels:  [ head, tail, count, total ] per tick, indexed by (price - minPrice)
                  │
                  ▼
 pool:    Node ⇄ Node ⇄ Node   (intrusive doubly-linked FIFO, 32-bit indices)

 index_:  unordered_map<OrderId, uint32_t>  ->  pool slot
```

- **Price ladder.** Each side is a dense array with one level per tick in the
  configured band. A parallel bitmap holds one bit per non-empty level. When
  the best level empties, the next one is found with `countr_zero` /
  `countl_zero` over 64 levels per word. The best bid and ask indices are
  cached, so top of book is O(1).
- **Order pool.** Orders live in one contiguous `std::vector<Node>` with an
  intrusive free list. Each price level is a doubly-linked FIFO through
  32-bit indices, so cancelling from the middle of a queue is O(1), and
  indices stay valid when the pool grows (pointers would not).
- **Single id index.** `OrderId` maps to a pool slot. The node stores its own
  side and price, so cancel and modify need one hash lookup and then erase
  through the iterator.
- **No floating point.** Prices are `int64_t` ticks; the tick size is the
  caller's business. Quantities are capped at 2³¹ − 1, so level totals cannot
  overflow.
- **Determinism.** No clocks, no randomness: the same input sequence always
  gives the same trades. That is what makes the differential test and
  benchmark replay possible.

| Operation | Cost |
|---|---|
| Add (rests, no match) | O(1) |
| Cancel | O(1) |
| Amend down in place | O(1) |
| Match | O(fills + levels emptied × words scanned) |
| Best bid / ask | O(1) |
| FOK pre-check | O(orders visited + words scanned), same walk as matching |

"Words scanned" is the number of 64-level bitmap words between two non-empty
levels, which is small when liquidity sits near the touch.

**Trade-offs.** The dense ladder costs memory proportional to the price band
(24 bytes per tick per side; the band is capped at 2²⁴ ticks), so it suits
instruments whose prices stay within a known range. A wide, sparse book would
want a two-level bitmap or a tree. The book is single-threaded by design: a
matching engine usually pins one book per instrument to one core.

## Testing

```bash
cmake -S . -B build && cmake --build build -j && ctest --test-dir build
```

- **Unit tests** (`tests/test_order_book.cpp`) cover each rule above, with
  exact expected trades. They include regression tests for four bugs found in
  an earlier version: an infinite loop in the bid-side level search, a bid
  below the band that was clamped onto the band and filled at the band edge,
  duplicate ids orphaning resting orders, and unbounded quantities overflowing
  level totals.
- **Bitmap tests** (`tests/test_price_ladder.cpp`) compare `findNext` and
  `findPrev` against a brute-force search on random ladders, including word
  boundaries.
- **Differential test** (`tests/test_differential.cpp`) drives the book and
  `tests/ReferenceBook.h` (a deliberately naive `std::map<Price,
  std::list<Order>>` book that shares no code with the real one) with the same
  random operation stream: 80 seeds, about 210k operations in total, including
  invalid input, duplicates, huge quantities, negative prices and a two-user
  scenario where self-trade prevention fires constantly. After every operation
  the results, trades and top of book must match exactly. Periodically the full depth, every order's
  state and `checkInvariants()` (links, counts, totals, bitmap, cached best
  prices, uncrossed book) are checked as well. To confirm the test has teeth,
  four bugs were injected by hand (the old level-search bug, amend losing
  priority, FOK ignoring self-trade, best price not updated); each one made
  it fail.
- **CI** (`.github/workflows/ci.yml`) builds with GCC 14, Clang 18 and Apple
  Clang with `-Werror`, runs the tests under ASan + UBSan, checks formatting,
  and smoke-runs the benchmarks.

## Benchmarks

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
./build/orderbook_bench        # throughput (Google Benchmark)
./build/orderbook_latency      # per-operation latency percentiles
```

Both replay a deterministic synthetic workload (`bench/Workload.h`). It starts
from 100k resting orders clustered near the touch, then runs 1M operations:
50% adds (10% of them marketable), 35% cancels, 15% modifies (half amend-down,
half re-price). The stream is generated before timing against a shadow book,
so every cancel and modify targets an order that is really live. Adds slightly
outnumber removals, so the book grows to about 150k orders by the end.

Measured on an Apple M4 Max (macOS, Apple Clang 21, `-O3` + LTO, single
thread, 5 repetitions, coefficient of variation ≤ 2%):

| Benchmark | Result |
|---|---|
| Mixed workload, 1M ops | **41 ms → 24.2M ops/s, 41 ns/op mean** (0.098 trades per op) |
| Add + cancel a passive order (book of 100k) | 21 ns per pair |
| Add a maker + fully match it with a taker | 27 ns per pair |
| Rest 100 single-order levels, then sweep them with one IOC | 2.3 µs (≈ 23 ns per operation) |

**Per-operation latency, measured honestly.** On Apple Silicon the only
user-space clock ticks every ~41.7 ns (24 MHz), so a single operation cannot be
timed more precisely than that. `orderbook_latency` measures the clock's
resolution and read overhead and prints them with the results. On this
machine the median of every operation type is a single clock tick, and
p99 / p99.9 are about 125 / 210 ns. That is an upper bound that includes the
clock read, not a precise figure. On x86-64 Linux the harness uses `rdtsc`
(calibrated against `steady_clock`) and can pin itself to a core with
`PIN_CPU=<n>`; the TSC's sub-nanosecond resolution makes its percentiles
far finer-grained (no Linux numbers are published here yet). The mean above
comes from timing whole batches, so it is not affected by this limit.

## Build options

Tests, benchmarks and examples default to `ON` only when this is the top-level
project, so consuming it with `add_subdirectory` / FetchContent builds just the
library.

| Option | Default | |
|---|---|---|
| `ORDERBOOK_BUILD_TESTS` | `ON` | GoogleTest suite (fetched with FetchContent) |
| `ORDERBOOK_BUILD_BENCHMARKS` | `ON` | Google Benchmark and the latency harness |
| `ORDERBOOK_BUILD_EXAMPLES` | `ON` | `orderbook_demo` |
| `ORDERBOOK_SANITIZE` | `OFF` | AddressSanitizer + UndefinedBehaviorSanitizer |
| `ORDERBOOK_NATIVE` | `OFF` | `-march=native` (binaries then only run on similar CPUs) |
| `ORDERBOOK_WERROR` | `OFF` | Treat warnings as errors |

Requires CMake 3.21+ and a C++20 compiler. CI builds it with GCC 14, Clang 18
and Apple Clang; it has also been built with GCC 16.

## Layout

```
include/orderbook/   OrderBook.h (public API), Types.h, PriceLadder.h, OrderPool.h
src/                 OrderBook.cpp
tests/               unit, bitmap, and differential tests; ReferenceBook.h oracle
bench/               throughput.cpp, latency.cpp, Workload.h
examples/            demo.cpp
```

## Possible extensions

- Market orders and stop orders.
- An open-addressing hash map for the id index. `std::unordered_map` allocates
  a node per entry and is a likely cost in cancel-heavy flow (not yet profiled).
- A two-level bitmap for very wide or sparse price bands.
- An event/callback interface (fills, cancels, book updates) instead of the
  trade vector, for feeding a market-data publisher.

## License

MIT

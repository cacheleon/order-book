// Throughput benchmarks (Google Benchmark). Each reports items/s, where an
// item is one order-book operation.

#include <benchmark/benchmark.h>

#include <memory>
#include <vector>

#include "Workload.h"
#include "orderbook/OrderBook.h"

namespace ob::bench {
namespace {

const Workload& mixedWorkload() {
  static const Workload w = makeWorkload(WorkloadConfig{});
  return w;
}

// Replays a 1M-operation stream (50% add, 35% cancel, 15% modify; 10% of adds
// marketable) against a book pre-filled with 100k resting orders.
void BM_MixedWorkload(benchmark::State& state) {
  const Workload& w = mixedWorkload();
  std::vector<Trade> trades;
  trades.reserve(1024);
  std::size_t tradeCount = 0;

  // The book outlives each timed region so that neither its construction nor
  // its destruction (freeing ~100k orders) is measured.
  std::unique_ptr<OrderBook> book;
  for (auto _ : state) {
    state.PauseTiming();
    book.reset();
    book = std::make_unique<OrderBook>(w.book);
    for (const Op& op : w.warmup) apply(*book, op, trades);
    state.ResumeTiming();

    for (const Op& op : w.ops) tradeCount += apply(*book, op, trades);
    benchmark::DoNotOptimize(tradeCount);
  }
  state.SetItemsProcessed(state.iterations() *
                          static_cast<std::int64_t>(w.ops.size()));
  state.counters["trades/op"] =
      benchmark::Counter(static_cast<double>(tradeCount) /
                         (static_cast<double>(state.iterations()) *
                          static_cast<double>(w.ops.size())));
}
BENCHMARK(BM_MixedWorkload)->Unit(benchmark::kMillisecond);

// Add a passive order and cancel it, behind a book of `range(0)` orders.
void BM_AddCancelPassive(benchmark::State& state) {
  WorkloadConfig cfg;
  cfg.restingOrders = static_cast<std::size_t>(state.range(0));
  cfg.operations = 0;
  const Workload w = makeWorkload(cfg);
  OrderBook book(w.book);
  std::vector<Trade> trades;
  for (const Op& op : w.warmup) apply(book, op, trades);

  const Price price = *book.bestBid() - 3;
  OrderId id = 1'000'000'000;
  for (auto _ : state) {
    benchmark::DoNotOptimize(
        book.add({id, 1, Side::Buy, price, 10, TimeInForce::GTC}, trades));
    benchmark::DoNotOptimize(book.cancel(id));
    ++id;
  }
  state.SetItemsProcessed(state.iterations() * 2);
}
BENCHMARK(BM_AddCancelPassive)->Arg(1'000)->Arg(100'000);

// Rest a maker, then hit it with a taker: one add, one full fill per item.
void BM_AddAndMatch(benchmark::State& state) {
  OrderBook book({.minPrice = 0, .maxPrice = 1000});
  std::vector<Trade> trades;
  trades.reserve(16);
  OrderId id = 1;
  for (auto _ : state) {
    trades.clear();
    book.add({id++, 1, Side::Sell, 500, 10, TimeInForce::GTC}, trades);
    book.add({id++, 2, Side::Buy, 500, 10, TimeInForce::GTC}, trades);
    benchmark::DoNotOptimize(trades.data());
  }
  state.SetItemsProcessed(state.iterations() * 2);
}
BENCHMARK(BM_AddAndMatch);

// Rest one order on each of `range(0)` price levels, then sweep them all with
// a single IOC. Timed as a whole (pausing the timer per iteration costs more
// than the work); items = orders added + 1 sweep.
void BM_BuildAndSweep(benchmark::State& state) {
  const auto levels = static_cast<Price>(state.range(0));
  OrderBook book({.minPrice = 0, .maxPrice = 10'000});
  std::vector<Trade> trades;
  trades.reserve(static_cast<std::size_t>(levels));
  OrderId id = 1;
  for (auto _ : state) {
    for (Price p = 0; p < levels; ++p) {
      book.add({id++, 1, Side::Sell, 1000 + p * 3, 1, TimeInForce::GTC},
               trades);
    }
    trades.clear();
    book.add({id++, 2, Side::Buy, 1000 + levels * 3, levels, TimeInForce::IOC},
             trades);
    benchmark::DoNotOptimize(trades.data());
  }
  state.SetItemsProcessed(state.iterations() * (levels + 1));
}
BENCHMARK(BM_BuildAndSweep)->Arg(10)->Arg(100);

}  // namespace
}  // namespace ob::bench

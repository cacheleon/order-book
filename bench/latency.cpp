// Per-operation latency distribution for a realistic mixed workload.
//
// Usage: orderbook_latency [operations] [resting_orders]
//        PIN_CPU=<n> pins the thread to CPU n (Linux only).
//
// Each operation is timed individually. The timer's resolution and overhead
// are measured and printed: percentiles at or below the resolution are not
// meaningful. On x86-64 the TSC is used (calibrated against steady_clock); on
// other targets steady_clock, which on Apple Silicon ticks every ~41.7 ns.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "Workload.h"
#include "orderbook/OrderBook.h"

#if defined(__x86_64__) || defined(_M_X64)
#include <x86intrin.h>
#define OB_USE_TSC 1
#endif

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#endif

namespace {

using namespace ob;
using namespace ob::bench;

#ifdef OB_USE_TSC
std::uint64_t now() {
  _mm_lfence();
  const std::uint64_t t = __rdtsc();
  _mm_lfence();
  return t;
}
double ticksPerNs() {
  const auto c0 = std::chrono::steady_clock::now();
  const std::uint64_t t0 = now();
  while (std::chrono::steady_clock::now() - c0 <
         std::chrono::milliseconds(200)) {
  }
  const std::uint64_t t1 = now();
  const auto ns = std::chrono::duration<double, std::nano>(
                      std::chrono::steady_clock::now() - c0)
                      .count();
  return static_cast<double>(t1 - t0) / ns;
}
constexpr const char* kClockName = "rdtsc";
#else
std::uint64_t now() {
  return static_cast<std::uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count());
}
double ticksPerNs() {
  using P = std::chrono::steady_clock::period;
  return 1e-9 * static_cast<double>(P::den) / static_cast<double>(P::num);
}
constexpr const char* kClockName = "steady_clock";
#endif

void pinCpu() {
  const char* env = std::getenv("PIN_CPU");
  if (env == nullptr) return;
#if defined(__linux__)
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(static_cast<std::size_t>(std::atoi(env)), &set);
  if (pthread_setaffinity_np(pthread_self(), sizeof(set), &set) != 0) {
    std::fprintf(stderr, "warning: could not pin to CPU %s\n", env);
  }
#else
  std::fprintf(stderr, "warning: PIN_CPU is only supported on Linux\n");
#endif
}

struct ClockStats {
  double resolutionNs;  // smallest non-zero step between two reads
  double overheadNs;    // average cost of one read
};

ClockStats measureClock(double tpn) {
  // Resolution: the smallest non-zero step between two consecutive reads.
  std::uint64_t minStep = UINT64_MAX;
  for (int i = 0; i < 100'000; ++i) {
    const std::uint64_t a = now();
    const std::uint64_t b = now();
    if (b > a) minStep = std::min(minStep, b - a);
  }
  // Overhead: averaged over many reads, since one read can be far shorter
  // than the resolution.
  constexpr int kReads = 1'000'000;
  const std::uint64_t start = now();
  for (int i = 0; i < kReads; ++i) (void)now();
  const std::uint64_t elapsed = now() - start;
  return {static_cast<double>(minStep) / tpn,
          static_cast<double>(elapsed) / tpn / kReads};
}

void report(const char* name, std::vector<std::uint64_t>& ticks, double tpn) {
  if (ticks.empty()) return;
  std::sort(ticks.begin(), ticks.end());
  auto pct = [&](double p) {
    const auto i =
        static_cast<std::size_t>(p * static_cast<double>(ticks.size() - 1));
    return static_cast<double>(ticks[i]) / tpn;
  };
  std::printf("%-8s %9zu %8.0f %8.0f %8.0f %8.0f %9.0f %10.0f\n", name,
              ticks.size(), pct(0.50), pct(0.90), pct(0.99), pct(0.999),
              pct(0.9999), static_cast<double>(ticks.back()) / tpn);
}

}  // namespace

int main(int argc, char** argv) {
  pinCpu();
  WorkloadConfig cfg;
  if (argc > 1) cfg.operations = std::stoul(argv[1]);
  if (argc > 2) cfg.restingOrders = std::stoul(argv[2]);

  const double tpn = ticksPerNs();
  const ClockStats clock = measureClock(tpn);
  std::printf(
      "clock: %s, resolution %.1f ns, read overhead %.1f ns "
      "(included in the numbers below)\n",
      kClockName, clock.resolutionNs, clock.overheadNs);
  std::printf("workload: %zu ops on a book of %zu resting orders, seed %llu\n",
              cfg.operations, cfg.restingOrders,
              static_cast<unsigned long long>(cfg.seed));

  const Workload w = makeWorkload(cfg);
  std::vector<Trade> trades;
  trades.reserve(1024);

  // One untimed pass warms caches, the allocator and the branch predictors.
  {
    OrderBook book(w.book);
    for (const Op& op : w.warmup) apply(book, op, trades);
    for (const Op& op : w.ops) apply(book, op, trades);
  }

  OrderBook book(w.book);
  for (const Op& op : w.warmup) apply(book, op, trades);

  std::vector<std::uint64_t> all, adds, cancels, modifies;
  all.reserve(w.ops.size());
  for (const Op& op : w.ops) {
    const std::uint64_t t0 = now();
    apply(book, op, trades);
    const std::uint64_t t1 = now();
    const std::uint64_t dt = t1 - t0;
    all.push_back(dt);
    (op.type == OpType::Add      ? adds
     : op.type == OpType::Cancel ? cancels
                                 : modifies)
        .push_back(dt);
  }

  std::printf("\n%-8s %9s %8s %8s %8s %8s %9s %10s   (ns)\n", "op", "count",
              "p50", "p90", "p99", "p99.9", "p99.99", "max");
  report("add", adds, tpn);
  report("cancel", cancels, tpn);
  report("modify", modifies, tpn);
  report("all", all, tpn);
  std::printf("\nfinal book: %zu orders, invariants %s\n", book.orderCount(),
              book.checkInvariants().empty() ? "ok" : "BROKEN");
  return 0;
}

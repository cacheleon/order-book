#include <gtest/gtest.h>

#include <map>
#include <random>

#include "orderbook/PriceLadder.h"

namespace ob::detail {
namespace {

// Brute-force oracle for findNext/findPrev over a ladder whose occupancy is
// driven through the public pushBack/unlink API.
class LadderHarness {
 public:
  explicit LadderHarness(std::int32_t n) : ladder(n), pool(1024) {}

  void occupy(std::int32_t lvl) {
    if (nodes.count(lvl)) return;
    const std::uint32_t idx = pool.allocate();
    pool[idx].quantity = 1;
    ladder.pushBack(lvl, idx, pool);
    nodes[lvl] = idx;
  }
  void vacate(std::int32_t lvl) {
    const auto it = nodes.find(lvl);
    if (it == nodes.end()) return;
    EXPECT_TRUE(ladder.unlink(lvl, it->second, pool));
    pool.release(it->second);
    nodes.erase(it);
  }
  std::int32_t expectedNext(std::int32_t from) const {
    for (const auto& [lvl, _] : nodes) {
      if (lvl >= from) return lvl;
    }
    return -1;
  }
  std::int32_t expectedPrev(std::int32_t from) const {
    for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
      if (it->first <= from) return it->first;
    }
    return -1;
  }

  PriceLadder ladder;
  OrderPool pool;
  std::map<std::int32_t, std::uint32_t> nodes;
};

TEST(PriceLadder, EmptyLadderFindsNothing) {
  PriceLadder l(130);
  EXPECT_EQ(l.findNext(0), -1);
  EXPECT_EQ(l.findPrev(129), -1);
  EXPECT_EQ(l.findNext(500), -1);
  EXPECT_EQ(l.findPrev(-1), -1);
}

// Regression for the original findPrevNonEmptyFrom bug: a level above `from`
// in the first word must not be returned.
TEST(PriceLadder, FindPrevIgnoresHigherLevelsInFirstWord) {
  LadderHarness h(200);
  h.occupy(10);
  EXPECT_EQ(h.ladder.findPrev(9), -1);
  EXPECT_EQ(h.ladder.findPrev(10), 10);
  EXPECT_EQ(h.ladder.findNext(11), -1);
}

TEST(PriceLadder, WordBoundaries) {
  LadderHarness h(200);
  for (std::int32_t lvl : {0, 63, 64, 127, 128, 199}) h.occupy(lvl);
  EXPECT_EQ(h.ladder.findNext(1), 63);
  EXPECT_EQ(h.ladder.findNext(64), 64);
  EXPECT_EQ(h.ladder.findNext(65), 127);
  EXPECT_EQ(h.ladder.findPrev(126), 64);
  EXPECT_EQ(h.ladder.findPrev(63), 63);
  EXPECT_EQ(h.ladder.findPrev(62), 0);
  EXPECT_EQ(h.ladder.findPrev(1000), 199);
}

TEST(PriceLadder, RandomizedAgainstBruteForce) {
  for (std::int32_t size : {1, 63, 64, 65, 200, 1001}) {
    LadderHarness h(size);
    std::mt19937 rng(static_cast<unsigned>(size));
    std::uniform_int_distribution<std::int32_t> lvl(0, size - 1);
    std::uniform_int_distribution<std::int32_t> probe(-2, size + 2);
    for (int step = 0; step < 5000; ++step) {
      if (rng() % 2) {
        h.occupy(lvl(rng));
      } else {
        h.vacate(lvl(rng));
      }
      const std::int32_t p = probe(rng);
      ASSERT_EQ(h.ladder.findNext(p), h.expectedNext(p))
          << "size " << size << " from " << p;
      ASSERT_EQ(h.ladder.findPrev(p), h.expectedPrev(p))
          << "size " << size << " from " << p;
    }
  }
}

TEST(PriceLadder, FifoOrderAndTotals) {
  PriceLadder l(10);
  OrderPool pool(8);
  std::uint32_t a = pool.allocate(), b = pool.allocate(), c = pool.allocate();
  pool[a].quantity = 1;
  pool[b].quantity = 2;
  pool[c].quantity = 4;
  l.pushBack(3, a, pool);
  l.pushBack(3, b, pool);
  l.pushBack(3, c, pool);
  EXPECT_EQ(l.level(3).total, 7);
  EXPECT_EQ(l.level(3).count, 3u);

  EXPECT_FALSE(l.unlink(3, b, pool));
  EXPECT_EQ(l.level(3).head, a);
  EXPECT_EQ(pool[a].next, c);
  EXPECT_EQ(pool[c].prev, a);
  EXPECT_EQ(l.level(3).total, 5);

  EXPECT_FALSE(l.unlink(3, a, pool));
  EXPECT_TRUE(l.unlink(3, c, pool));
  EXPECT_FALSE(l.occupied(3));
}

}  // namespace
}  // namespace ob::detail

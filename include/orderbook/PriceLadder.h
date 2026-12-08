#pragma once

#include <bit>
#include <cassert>
#include <cstdint>
#include <vector>

#include "orderbook/OrderPool.h"

namespace ob::detail {

struct Level {
  std::uint32_t head = kNil;
  std::uint32_t tail = kNil;
  std::uint32_t count = 0;  // orders at this level
  Quantity total = 0;       // sum of their remaining quantity
};

// One side of the book: a dense array of price levels indexed by
// (price - minPrice), plus a bitmap with one bit per non-empty level. Finding
// the next non-empty level scans 64 levels per word with ctz/clz, so the walk
// after a level empties is short even when the book is sparse near the touch.
class PriceLadder {
 public:
  explicit PriceLadder(std::int32_t numLevels)
      : levels_(static_cast<std::size_t>(numLevels)),
        bits_((static_cast<std::size_t>(numLevels) + 63) / 64, 0) {}

  std::int32_t size() const noexcept {
    return static_cast<std::int32_t>(levels_.size());
  }

  Level& level(std::int32_t i) { return levels_[static_cast<std::size_t>(i)]; }
  const Level& level(std::int32_t i) const {
    return levels_[static_cast<std::size_t>(i)];
  }

  bool occupied(std::int32_t i) const {
    return (bits_[word(i)] >> bit(i)) & 1U;
  }

  // Appends the node to the back of level i's queue (time priority).
  void pushBack(std::int32_t i, std::uint32_t nodeIdx, OrderPool& pool) {
    Level& lvl = level(i);
    Node& node = pool[nodeIdx];
    node.prev = lvl.tail;
    node.next = kNil;
    if (lvl.tail == kNil) {
      lvl.head = nodeIdx;
      bits_[word(i)] |= mask(i);
    } else {
      pool[lvl.tail].next = nodeIdx;
    }
    lvl.tail = nodeIdx;
    ++lvl.count;
    lvl.total += node.quantity;
  }

  // Removes the node from level i, subtracting its remaining quantity from the
  // level total. Returns true if the level became empty.
  bool unlink(std::int32_t i, std::uint32_t nodeIdx, OrderPool& pool) {
    Level& lvl = level(i);
    const Node& node = pool[nodeIdx];
    if (node.prev != kNil) {
      pool[node.prev].next = node.next;
    } else {
      lvl.head = node.next;
    }
    if (node.next != kNil) {
      pool[node.next].prev = node.prev;
    } else {
      lvl.tail = node.prev;
    }
    assert(lvl.count > 0);
    --lvl.count;
    lvl.total -= node.quantity;
    if (lvl.count == 0) {
      assert(lvl.total == 0 && lvl.head == kNil && lvl.tail == kNil);
      bits_[word(i)] &= ~mask(i);
      return true;
    }
    return false;
  }

  // Lowest occupied level >= from, or -1.
  std::int32_t findNext(std::int32_t from) const {
    if (from < 0) from = 0;
    std::size_t w = word(from);
    if (from >= size() || w >= bits_.size()) return -1;
    std::uint64_t bits = bits_[w] & (~std::uint64_t{0} << bit(from));
    for (;;) {
      if (bits != 0) {
        return static_cast<std::int32_t>(
            w * 64 + static_cast<unsigned>(std::countr_zero(bits)));
      }
      if (++w == bits_.size()) return -1;
      bits = bits_[w];
    }
  }

  // Highest occupied level <= from, or -1.
  std::int32_t findPrev(std::int32_t from) const {
    if (from < 0) return -1;
    if (from >= size()) from = size() - 1;
    std::size_t w = word(from);
    std::uint64_t bits = bits_[w] & (~std::uint64_t{0} >> (63 - bit(from)));
    for (;;) {
      if (bits != 0) {
        return static_cast<std::int32_t>(
            w * 64 + 63 - static_cast<unsigned>(std::countl_zero(bits)));
      }
      if (w == 0) return -1;
      bits = bits_[--w];
    }
  }

 private:
  static std::size_t word(std::int32_t i) {
    assert(i >= 0);
    return static_cast<std::size_t>(i) / 64;
  }
  static unsigned bit(std::int32_t i) { return static_cast<unsigned>(i) % 64; }
  static std::uint64_t mask(std::int32_t i) {
    return std::uint64_t{1} << bit(i);
  }

  std::vector<Level> levels_;
  std::vector<std::uint64_t> bits_;
};

}  // namespace ob::detail

#pragma once

#include <cassert>
#include <cstdint>
#include <vector>

#include "orderbook/Types.h"

namespace ob::detail {

inline constexpr std::uint32_t kNil = UINT32_MAX;

// A resting order. Nodes live in one contiguous pool and are linked into their
// price level's FIFO queue by 32-bit indices instead of pointers: half the size
// of a pointer, and stable when the pool's storage grows.
struct Node {
  OrderId id;
  UserId user;
  Price price;
  Quantity quantity;  // remaining
  std::uint32_t prev;
  std::uint32_t next;  // also the free-list link while the node is free
  Side side;
};

// Fixed-size object pool with an intrusive free list. After warm-up, adding
// and removing orders performs no heap allocation.
class OrderPool {
 public:
  explicit OrderPool(std::size_t reserve) { nodes_.reserve(reserve); }

  std::uint32_t allocate() {
    if (freeHead_ != kNil) {
      const std::uint32_t idx = freeHead_;
      freeHead_ = nodes_[idx].next;
      ++live_;
      return idx;
    }
    assert(nodes_.size() < kNil);
    nodes_.emplace_back();
    ++live_;
    return static_cast<std::uint32_t>(nodes_.size() - 1);
  }

  void release(std::uint32_t idx) {
    assert(idx < nodes_.size() && live_ > 0);
    nodes_[idx].next = freeHead_;
    freeHead_ = idx;
    --live_;
  }

  // References are invalidated by allocate() when the pool grows.
  Node& operator[](std::uint32_t idx) { return nodes_[idx]; }
  const Node& operator[](std::uint32_t idx) const { return nodes_[idx]; }

  std::size_t live() const noexcept { return live_; }

 private:
  std::vector<Node> nodes_;
  std::uint32_t freeHead_ = kNil;
  std::size_t live_ = 0;
};

}  // namespace ob::detail

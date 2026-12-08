#include "orderbook/OrderBook.h"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace ob {

namespace {

constexpr std::uint64_t kMaxLevels = std::uint64_t{1} << 24;

std::int32_t levelCount(const BookConfig& c) {
  if (c.maxPrice < c.minPrice) {
    throw std::invalid_argument("BookConfig: maxPrice < minPrice");
  }
  const auto span = static_cast<std::uint64_t>(c.maxPrice) -
                    static_cast<std::uint64_t>(c.minPrice);
  if (span >= kMaxLevels) {
    throw std::invalid_argument("BookConfig: price band exceeds 2^24 ticks");
  }
  return static_cast<std::int32_t>(span + 1);
}

// Price priority from the taker's point of view: a buy takes asks from the
// lowest level up, a sell takes bids from the highest level down.
template <Side Taker>
bool crosses(std::int32_t makerLevel, std::int32_t limitLevel) {
  if constexpr (Taker == Side::Buy) {
    return makerLevel <= limitLevel;
  } else {
    return makerLevel >= limitLevel;
  }
}

// Next maker level after `level`, moving away from the touch.
template <Side Taker>
std::int32_t nextMakerLevel(const detail::PriceLadder& makers,
                            std::int32_t level) {
  if constexpr (Taker == Side::Buy) {
    return makers.findNext(level + 1);
  } else {
    return makers.findPrev(level - 1);
  }
}

}  // namespace

OrderBook::OrderBook(const BookConfig& config)
    : config_(config),
      pool_(config.expectedOrders),
      bids_(levelCount(config)),
      asks_(levelCount(config)) {
  index_.reserve(config.expectedOrders);
}

ExecutionResult OrderBook::validate(Price price, Quantity quantity) const {
  if (quantity <= 0 || quantity > kMaxQuantity) {
    return {OrderStatus::Rejected, Reason::InvalidQuantity, 0};
  }
  if (price < config_.minPrice || price > config_.maxPrice) {
    return {OrderStatus::Rejected, Reason::PriceOutOfRange, 0};
  }
  return {OrderStatus::Resting, Reason::None, 0};
}

ExecutionResult OrderBook::add(const OrderRequest& request,
                               std::vector<Trade>& trades) {
  if (const auto v = validate(request.price, request.quantity);
      v.status == OrderStatus::Rejected) {
    return v;
  }
  if (contains(request.id)) {
    return {OrderStatus::Rejected, Reason::DuplicateOrderId, 0};
  }
  return request.side == Side::Buy ? execute<Side::Buy>(request, trades)
                                   : execute<Side::Sell>(request, trades);
}

template <Side S>
Quantity OrderBook::fillableQuantity(const OrderRequest& request) const {
  constexpr Side M = opposite(S);
  const detail::PriceLadder& makers = ladder(M);
  const std::int32_t limit = toLevel(request.price);
  Quantity available = 0;
  for (std::int32_t lvl = M == Side::Buy ? bestBid_ : bestAsk_;
       lvl != -1 && crosses<S>(lvl, limit);
       lvl = nextMakerLevel<S>(makers, lvl)) {
    // Mirrors execute(): matching stops at the first own order.
    for (std::uint32_t cur = makers.level(lvl).head; cur != detail::kNil;
         cur = pool_[cur].next) {
      const detail::Node& node = pool_[cur];
      if (node.user == request.user) return available;
      available += node.quantity;
      if (available >= request.quantity) return available;
    }
  }
  return available;
}

template <Side S>
ExecutionResult OrderBook::execute(const OrderRequest& request,
                                   std::vector<Trade>& trades) {
  constexpr Side M = opposite(S);

  if (request.tif == TimeInForce::FOK &&
      fillableQuantity<S>(request) < request.quantity) {
    return {OrderStatus::Cancelled, Reason::NotFillable, 0};
  }

  detail::PriceLadder& makers = ladder(M);
  std::int32_t& bestMaker = best(M);
  const std::int32_t limit = toLevel(request.price);
  Quantity remaining = request.quantity;
  bool selfTrade = false;

  while (remaining > 0 && bestMaker != -1 && crosses<S>(bestMaker, limit)) {
    const std::int32_t lvlIdx = bestMaker;
    detail::Level& lvl = makers.level(lvlIdx);
    const Price px = toPrice(lvlIdx);

    std::uint32_t cur = lvl.head;
    while (cur != detail::kNil && remaining > 0) {
      detail::Node& maker = pool_[cur];
      if (maker.user == request.user) {
        selfTrade = true;
        break;
      }
      const Quantity qty = std::min(remaining, maker.quantity);
      trades.push_back(Trade{maker.id, request.id, px, qty, S});
      maker.quantity -= qty;
      lvl.total -= qty;
      remaining -= qty;

      const std::uint32_t next = maker.next;
      if (maker.quantity == 0) {
        index_.erase(maker.id);
        remove(M, lvlIdx, cur);  // advances bestMaker if the level empties
      }
      cur = next;
    }
    if (selfTrade) break;
  }

  const Quantity filled = request.quantity - remaining;
  if (remaining == 0) {
    return {OrderStatus::Filled, Reason::None, filled};
  }
  if (selfTrade) {
    return {OrderStatus::Cancelled, Reason::SelfTrade, filled};
  }
  if (request.tif != TimeInForce::GTC) {
    // FOK cannot get here: the pre-check guarantees a full fill.
    return {OrderStatus::Cancelled, Reason::None, filled};
  }
  rest(request, remaining);
  return {OrderStatus::Resting, Reason::None, filled};
}

void OrderBook::rest(const OrderRequest& request, Quantity remaining) {
  const std::uint32_t idx = pool_.allocate();
  detail::Node& node = pool_[idx];
  node.id = request.id;
  node.user = request.user;
  node.price = request.price;
  node.quantity = remaining;
  node.side = request.side;

  try {
    index_.emplace(request.id, idx);
  } catch (...) {
    pool_.release(idx);
    throw;
  }
  // Nothing below can throw, so the book stays consistent if emplace fails.
  const std::int32_t lvl = toLevel(request.price);
  ladder(request.side).pushBack(lvl, idx, pool_);

  std::int32_t& b = best(request.side);
  const bool better = request.side == Side::Buy ? lvl > b : lvl < b;
  if (b == -1 || better) b = lvl;
}

void OrderBook::remove(Side side, std::int32_t level, std::uint32_t nodeIdx) {
  detail::PriceLadder& l = ladder(side);
  if (l.unlink(level, nodeIdx, pool_)) {
    std::int32_t& b = best(side);
    if (b == level) {
      b = side == Side::Buy ? l.findPrev(level - 1) : l.findNext(level + 1);
    }
  }
  pool_.release(nodeIdx);
}

bool OrderBook::cancel(OrderId id) {
  const auto it = index_.find(id);
  if (it == index_.end()) return false;
  const std::uint32_t idx = it->second;
  index_.erase(it);
  const detail::Node& node = pool_[idx];
  remove(node.side, toLevel(node.price), idx);
  return true;
}

ExecutionResult OrderBook::modify(OrderId id, Price newPrice,
                                  Quantity newQuantity,
                                  std::vector<Trade>& trades) {
  const auto it = index_.find(id);
  if (it == index_.end()) {
    return {OrderStatus::Rejected, Reason::UnknownOrderId, 0};
  }
  if (const auto v = validate(newPrice, newQuantity);
      v.status == OrderStatus::Rejected) {
    return v;
  }

  const std::uint32_t idx = it->second;
  detail::Node& node = pool_[idx];
  if (newPrice == node.price && newQuantity <= node.quantity) {
    // Reducing size at the same price keeps time priority.
    ladder(node.side).level(toLevel(node.price)).total -=
        node.quantity - newQuantity;
    node.quantity = newQuantity;
    return {OrderStatus::Resting, Reason::None, 0};
  }

  const OrderRequest replacement{id,       node.user,   node.side,
                                 newPrice, newQuantity, TimeInForce::GTC};
  index_.erase(it);
  remove(node.side, toLevel(node.price), idx);
  return replacement.side == Side::Buy
             ? execute<Side::Buy>(replacement, trades)
             : execute<Side::Sell>(replacement, trades);
}

std::optional<Price> OrderBook::bestBid() const {
  if (bestBid_ == -1) return std::nullopt;
  return toPrice(bestBid_);
}

std::optional<Price> OrderBook::bestAsk() const {
  if (bestAsk_ == -1) return std::nullopt;
  return toPrice(bestAsk_);
}

Quantity OrderBook::volumeAt(Side side, Price price) const {
  if (price < config_.minPrice || price > config_.maxPrice) return 0;
  return ladder(side).level(toLevel(price)).total;
}

std::vector<LevelInfo> OrderBook::depth(Side side,
                                        std::size_t maxLevels) const {
  std::vector<LevelInfo> out;
  const detail::PriceLadder& l = ladder(side);
  std::int32_t lvl = side == Side::Buy ? bestBid_ : bestAsk_;
  while (lvl != -1 && out.size() < maxLevels) {
    const detail::Level& level = l.level(lvl);
    out.push_back({toPrice(lvl), level.total, level.count});
    lvl = side == Side::Buy ? l.findPrev(lvl - 1) : l.findNext(lvl + 1);
  }
  return out;
}

std::optional<OrderInfo> OrderBook::find(OrderId id) const {
  const auto it = index_.find(id);
  if (it == index_.end()) return std::nullopt;
  const detail::Node& n = pool_[it->second];
  return OrderInfo{n.id, n.user, n.side, n.price, n.quantity};
}

std::string OrderBook::checkInvariants() const {
  std::ostringstream err;
  std::size_t nodesSeen = 0;

  for (const Side side : {Side::Buy, Side::Sell}) {
    const detail::PriceLadder& l = ladder(side);
    std::int32_t expectedBest = -1;
    for (std::int32_t i = 0; i < l.size(); ++i) {
      const detail::Level& lvl = l.level(i);
      if (l.occupied(i) != (lvl.head != detail::kNil)) {
        err << toString(side) << " level " << i << ": bitmap mismatch\n";
      }
      if (lvl.head == detail::kNil) {
        if (lvl.tail != detail::kNil || lvl.count != 0 || lvl.total != 0) {
          err << toString(side) << " level " << i << ": empty but dirty\n";
        }
        continue;
      }
      if (side == Side::Buy || expectedBest == -1) expectedBest = i;

      std::uint32_t prev = detail::kNil;
      std::uint32_t count = 0;
      Quantity total = 0;
      for (std::uint32_t cur = lvl.head; cur != detail::kNil;
           prev = cur, cur = pool_[cur].next) {
        const detail::Node& n = pool_[cur];
        if (n.prev != prev) err << "order " << n.id << ": bad prev link\n";
        if (n.side != side || n.price != toPrice(i)) {
          err << "order " << n.id << ": on wrong side or level\n";
        }
        if (n.quantity <= 0) err << "order " << n.id << ": quantity <= 0\n";
        const auto it = index_.find(n.id);
        if (it == index_.end() || it->second != cur) {
          err << "order " << n.id << ": missing from index\n";
        }
        ++count;
        total += n.quantity;
        if (count > pool_.live()) {
          err << toString(side) << " level " << i << ": cycle\n";
          break;
        }
      }
      if (lvl.tail != prev) err << "level " << i << ": bad tail\n";
      if (lvl.count != count) err << "level " << i << ": bad count\n";
      if (lvl.total != total) err << "level " << i << ": bad total\n";
      nodesSeen += count;
    }
    const std::int32_t actualBest = side == Side::Buy ? bestBid_ : bestAsk_;
    if (actualBest != expectedBest) {
      err << toString(side) << ": cached best " << actualBest << " != actual "
          << expectedBest << "\n";
    }
  }

  if (nodesSeen != index_.size() || nodesSeen != pool_.live()) {
    err << "order count mismatch: levels " << nodesSeen << ", index "
        << index_.size() << ", pool " << pool_.live() << "\n";
  }
  if (bestBid_ != -1 && bestAsk_ != -1 && bestBid_ >= bestAsk_) {
    err << "book is crossed\n";
  }
  return err.str();
}

std::ostream& operator<<(std::ostream& os, const OrderBook& book) {
  constexpr std::size_t kLevels = 10;
  const auto asks = book.depth(Side::Sell, kLevels);
  const auto bids = book.depth(Side::Buy, kLevels);
  os << std::setw(12) << "price" << std::setw(12) << "qty" << std::setw(8)
     << "orders" << '\n';
  for (auto it = asks.rbegin(); it != asks.rend(); ++it) {
    os << "ask " << std::setw(8) << it->price << std::setw(12) << it->quantity
       << std::setw(8) << it->orders << '\n';
  }
  os << "----------------------------------\n";
  for (const auto& l : bids) {
    os << "bid " << std::setw(8) << l.price << std::setw(12) << l.quantity
       << std::setw(8) << l.orders << '\n';
  }
  return os;
}

// --- Types.h printing ------------------------------------------------------

const char* toString(Side s) noexcept {
  return s == Side::Buy ? "Buy" : "Sell";
}

const char* toString(TimeInForce t) noexcept {
  switch (t) {
    case TimeInForce::GTC: return "GTC";
    case TimeInForce::IOC: return "IOC";
    case TimeInForce::FOK: return "FOK";
  }
  return "?";
}

const char* toString(OrderStatus s) noexcept {
  switch (s) {
    case OrderStatus::Rejected: return "Rejected";
    case OrderStatus::Filled: return "Filled";
    case OrderStatus::Resting: return "Resting";
    case OrderStatus::Cancelled: return "Cancelled";
  }
  return "?";
}

const char* toString(Reason r) noexcept {
  switch (r) {
    case Reason::None: return "None";
    case Reason::InvalidQuantity: return "InvalidQuantity";
    case Reason::PriceOutOfRange: return "PriceOutOfRange";
    case Reason::DuplicateOrderId: return "DuplicateOrderId";
    case Reason::UnknownOrderId: return "UnknownOrderId";
    case Reason::NotFillable: return "NotFillable";
    case Reason::SelfTrade: return "SelfTrade";
  }
  return "?";
}

std::ostream& operator<<(std::ostream& os, Side s) { return os << toString(s); }
std::ostream& operator<<(std::ostream& os, OrderStatus s) {
  return os << toString(s);
}
std::ostream& operator<<(std::ostream& os, Reason r) {
  return os << toString(r);
}
std::ostream& operator<<(std::ostream& os, const ExecutionResult& r) {
  return os << "{" << r.status << ", " << r.reason << ", filled=" << r.filled
            << "}";
}
std::ostream& operator<<(std::ostream& os, const Trade& t) {
  return os << "{maker=" << t.makerId << ", taker=" << t.takerId
            << ", px=" << t.price << ", qty=" << t.quantity << ", "
            << t.takerSide << "}";
}

}  // namespace ob

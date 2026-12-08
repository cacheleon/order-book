#pragma once

#include <cstdint>
#include <ostream>

namespace ob {

using OrderId = std::uint64_t;
using UserId = std::uint64_t;

// Prices are integer ticks. The mapping from ticks to currency (e.g. 1 tick =
// $0.01) belongs to the caller; the book never touches floating point.
using Price = std::int64_t;

// Signed so that a negative input is detectable and rejected instead of
// silently wrapping around.
using Quantity = std::int64_t;

// Largest accepted order quantity. With at most 2^32 resting orders, level
// totals and fill sums stay far below INT64_MAX, so they cannot overflow.
inline constexpr Quantity kMaxQuantity = (Quantity{1} << 31) - 1;

enum class Side : std::uint8_t { Buy, Sell };

constexpr Side opposite(Side s) noexcept {
  return s == Side::Buy ? Side::Sell : Side::Buy;
}

enum class TimeInForce : std::uint8_t {
  GTC,  // Good till cancel: any unfilled remainder rests in the book.
  IOC,  // Immediate or cancel: fill what is possible, cancel the remainder.
  FOK,  // Fill or kill: fill completely and immediately, or do nothing.
};

struct OrderRequest {
  OrderId id = 0;
  UserId user = 0;
  Side side = Side::Buy;
  Price price = 0;
  Quantity quantity = 0;
  TimeInForce tif = TimeInForce::GTC;
};

enum class OrderStatus : std::uint8_t {
  Rejected,   // Invalid request; the book is unchanged.
  Filled,     // Fully executed on arrival.
  Resting,    // Remainder (possibly all of it) rests in the book.
  Cancelled,  // Remainder cancelled: IOC leftover, FOK unfillable, or STP.
};

enum class Reason : std::uint8_t {
  None,
  InvalidQuantity,   // quantity <= 0 or > kMaxQuantity
  PriceOutOfRange,   // price outside the book's configured band
  DuplicateOrderId,  // id already resting in the book
  UnknownOrderId,    // modify of an id that is not resting
  NotFillable,       // FOK could not be filled in full
  SelfTrade,         // matching stopped at the same user's resting order
};

struct ExecutionResult {
  OrderStatus status = OrderStatus::Rejected;
  Reason reason = Reason::None;
  Quantity filled = 0;  // quantity executed by this call

  friend bool operator==(const ExecutionResult&,
                         const ExecutionResult&) = default;
};

struct Trade {
  OrderId makerId;  // resting (passive) order
  OrderId takerId;  // incoming (aggressive) order
  Price price;      // always the maker's price
  Quantity quantity;
  Side takerSide;

  friend bool operator==(const Trade&, const Trade&) = default;
};

const char* toString(Side s) noexcept;
const char* toString(TimeInForce t) noexcept;
const char* toString(OrderStatus s) noexcept;
const char* toString(Reason r) noexcept;

std::ostream& operator<<(std::ostream& os, Side s);
std::ostream& operator<<(std::ostream& os, OrderStatus s);
std::ostream& operator<<(std::ostream& os, Reason r);
std::ostream& operator<<(std::ostream& os, const ExecutionResult& r);
std::ostream& operator<<(std::ostream& os, const Trade& t);

}  // namespace ob

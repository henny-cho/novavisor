#pragma once

// Key ranges claimed once at init: dispatch is one lookup instead of a broadcast whose every subscriber
// re-decides ownership.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace nova {

template <typename KeyT, typename HandlerT, std::size_t Capacity>
class RouteTable {
public:
  using Key     = KeyT;
  using Handler = HandlerT;

  struct Route {
    Key     lo{};
    Key     hi{};
    Handler handler = nullptr;
  };

  // Claim the closed range [lo, hi]. False when full, the range is empty, the handler is null, or any key
  // is already claimed. Routes stay sorted by lo and disjoint, so only the two neighbours of the insertion
  // point can overlap.
  [[nodiscard]] constexpr auto declare(Key lo, Key hi, Handler handler) noexcept -> bool {
    if (count_ == Capacity || hi < lo || handler == nullptr) {
      return false;
    }
    std::size_t at = 0;
    while (at < count_ && routes_[at].lo <= lo) {
      ++at;
    }
    if ((at < count_ && routes_[at].lo <= hi) || (at > 0 && lo <= routes_[at - 1].hi)) {
      return false;
    }
    std::move_backward(routes_.begin() + at, routes_.begin() + count_, routes_.begin() + count_ + 1);
    routes_[at] = Route{.lo = lo, .hi = hi, .handler = handler};
    ++count_;
    return true;
  }

  // The handler that claimed `key`; nullptr when nobody did. Key order, not declaration order, decides the
  // cost: the scan stops at the first route starting past `key`.
  [[nodiscard]] constexpr auto find(Key key) const noexcept -> Handler {
    for (const Route& route : routes()) {
      if (key < route.lo) {
        break;
      }
      if (key <= route.hi) {
        return route.handler;
      }
    }
    return nullptr;
  }

  [[nodiscard]] constexpr auto routes() const noexcept -> std::span<const Route> { return {routes_.data(), count_}; }

private:
  std::array<Route, Capacity> routes_{};
  std::size_t                 count_ = 0;
};

// Handed to every declaring component at init; the dispatcher fails the boot once, naming the first key
// refused.
template <typename Table>
struct RouteCall {
  Table*              table   = nullptr;
  std::uint32_t       refused = 0;
  typename Table::Key first_refused{};

  void declare(typename Table::Key lo, typename Table::Key hi, typename Table::Handler handler) noexcept {
    if (table->declare(lo, hi, handler)) {
      return;
    }
    if (refused == 0) {
      first_refused = lo;
    }
    ++refused;
  }

  void declare(typename Table::Key key, typename Table::Handler handler) noexcept { declare(key, key, handler); }
};

} // namespace nova

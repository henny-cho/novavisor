#pragma once

// The one bounded wait. `Budget` says when to give up, so a host test counts polls where the target counts time.

namespace nova {

// Whether `done` came true within the budget. It is read before the budget is judged: an answer already there never
// times out.
template <typename Budget, typename Done>
[[nodiscard]] constexpr auto poll_until(Budget budget, Done&& done) noexcept -> bool {
  for (;;) {
    if (done()) {
      return true;
    }
    if (budget.expired()) {
      return false;
    }
  }
}

} // namespace nova

#pragma once

// Forced ahead of every TU that links nova_cib: stdx binds a panic handler only where its specialization is
// visible, so cib's own stdx::panic calls (an uninitialized service among them) reach the report too.

#include <stdx/ct_string.hpp>
#include <stdx/panic.hpp>
#include <string_view>

namespace nova {

// The assembly root defines it; it ends in the first-failure panic report.
[[noreturn]] void stdx_panic(std::string_view reason) noexcept;

struct StdxPanicHandler {
  template <typename... Args>
  [[noreturn]] static auto panic(Args&&... /*args*/) noexcept -> void {
    stdx_panic("stdx panic");
  }

  template <stdx::ct_string S, typename... Args>
  [[noreturn]] static auto panic(Args&&... /*args*/) noexcept -> void {
    stdx_panic(std::string_view{S});
  }
};

} // namespace nova

namespace stdx {
// The name is stdx's, so the project's g_ prefix cannot apply.
template <>
inline auto panic_handler<> = nova::StdxPanicHandler{}; // NOLINT(readability-identifier-naming)
} // namespace stdx

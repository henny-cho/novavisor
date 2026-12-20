// libstdc++'s assertion sink and a stdx panic handler, both ending in the first-failure report. The handler
// specialization binds only where it is visible, which is this file alone: cib's own stdx::panic calls miss it.

#include "hal/console.hpp"
#include "hal/panic.hpp"

#include <cstdint>
#include <stdx/ct_string.hpp>
#include <stdx/panic.hpp>
#include <string_view>

namespace nova {

struct NovaPanicHandler {
  template <typename... Args>
  static auto panic(Args&&... /*args*/) noexcept -> void {
    ::nova::panic::fail("stdx assertion failed");
  }

  template <stdx::ct_string S, typename... Args>
  static auto panic(Args&&... /*args*/) noexcept -> void {
    ::nova::panic::fail(std::string_view{S.data(), S.size()});
  }
};

} // namespace nova

namespace stdx {
// The name is stdx's, so the project's g_ prefix cannot apply.
template <>
inline auto panic_handler<> = nova::NovaPanicHandler{}; // NOLINT(readability-identifier-naming)
} // namespace stdx

namespace std {

// Hosted runtimes define this; with it in the link, an out-of-bounds std::array or string_view subscript
// panics under _GLIBCXX_ASSERTIONS. No [[noreturn]]: clang-tidy sees GCC's first declaration without it
// and rejects a definition that adds it; the attribute is inherited either way.
void __glibcxx_assert_fail(const char* file, int line, const char* function, const char* condition) noexcept {
  nova::panic::fail("libstdc++ assertion failed: ", condition != nullptr ? condition : "?",
                    "\n  in: ", function != nullptr ? function : "?", "\n  at: ", file != nullptr ? file : "?", ":",
                    nova::console::Dec{static_cast<std::uint64_t>(line)});
}

} // namespace std

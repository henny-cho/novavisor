// The fatal sinks a hosted runtime would provide: libstdc++'s assertion hook and the stdx panic every TU binds
// through stdx_panic.hpp, both ending in the first-failure report.

#include "hal/console.hpp"
#include "hal/panic.hpp"

#include <cstdint>
#include <string_view>

void nova::stdx_panic(std::string_view reason) noexcept {
  panic::fail(reason);
}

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

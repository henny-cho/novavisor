#pragma once

// A function plus its typed argument, stored inline: a soft timer or a cross-core call hands back exactly
// what its sender bound, so no callback re-parses a raw word.

#include <array>
#include <bit>
#include <cstddef>
#include <cstring>
#include <type_traits>

namespace nova {

template <std::size_t MaxBytes>
class BoundCall {
public:
  template <auto Fn, typename Arg>
    requires(std::is_trivially_copyable_v<Arg> && sizeof(Arg) <= MaxBytes)
  [[nodiscard]] static auto make(const Arg& arg) noexcept -> BoundCall {
    BoundCall call;
    call.invoke_ = [](const void* raw) noexcept {
      std::array<std::byte, sizeof(Arg)> bytes{};
      std::memcpy(bytes.data(), raw, sizeof(Arg));
      Fn(std::bit_cast<Arg>(bytes)); // no default-constructed Arg: VmId and VcpuSlot have none
    };
    std::memcpy(call.data_.data(), &arg, sizeof(Arg));
    return call;
  }

  template <auto Fn>
  [[nodiscard]] static auto make() noexcept -> BoundCall {
    BoundCall call;
    call.invoke_ = [](const void* /*unused*/) noexcept { Fn(); };
    return call;
  }

  void operator()() const noexcept { invoke_(data_.data()); }

private:
  void (*invoke_)(const void*) noexcept = [](const void* /*unused*/) noexcept {}; // an empty call does nothing
  alignas(8) std::array<std::byte, MaxBytes> data_{};
};

} // namespace nova

#pragma once

#include <array>
#include <cstddef>
#include <cstring>
#include <new>
#include <optional>
#include <span>
#include <type_traits>

namespace nova {

// Up to Capacity values held in place, with `count_` the only record of how many: the storage past it
// is raw bytes, so element types need no default constructor and no empty state. A trivially copyable,
// trivially copy-constructible T is an implicit-lifetime type, so bytes_ implicitly holds a T[Capacity]
// whose elements push() writes.
template <typename T, std::size_t Capacity>
  requires(std::is_trivially_copyable_v<T> && std::is_trivially_copy_constructible_v<T>)
class BoundedVec {
public:
  // False when full; the value is not stored.
  [[nodiscard]] auto push(const T& value) noexcept -> bool {
    if (count_ == Capacity) {
      return false;
    }
    std::memcpy(bytes_.data() + (count_ * sizeof(T)), &value, sizeof(T));
    ++count_;
    return true;
  }

  [[nodiscard]] auto span() noexcept -> std::span<T> { return {items(), count_}; }
  [[nodiscard]] auto span() const noexcept -> std::span<const T> { return {items(), count_}; }
  [[nodiscard]] auto size() const noexcept -> std::size_t { return count_; }
  void               clear() noexcept { count_ = 0; }

  // Remove and return the oldest value, nullopt when empty; the rest move down, so it costs the values left.
  [[nodiscard]] auto take_front() noexcept -> std::optional<T> {
    if (count_ == 0) {
      return std::nullopt;
    }
    std::optional<T> front{span().front()};
    --count_;
    std::memmove(bytes_.data(), bytes_.data() + sizeof(T), count_ * sizeof(T));
    return front;
  }

private:
  [[nodiscard]] auto items() noexcept -> T* { return std::launder(reinterpret_cast<T*>(bytes_.data())); }
  [[nodiscard]] auto items() const noexcept -> const T* {
    return std::launder(reinterpret_cast<const T*>(bytes_.data()));
  }

  alignas(T) std::array<std::byte, sizeof(T) * Capacity> bytes_{};
  std::size_t count_ = 0;
};

} // namespace nova

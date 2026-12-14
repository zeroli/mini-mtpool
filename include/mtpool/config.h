#pragma once
#include <cstddef>
#include <thread>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace mtpool {

// Fixed at 64 rather than std::hardware_destructive_interference_size, which
// is not available (or warns about ABI instability) on every toolchain.
inline constexpr std::size_t kCacheLine = 64;

inline void cpu_relax() noexcept {
#if defined(_MSC_VER)
  _mm_pause();
#elif defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#elif defined(__aarch64__)
  asm volatile("yield");
#else
  std::this_thread::yield();
#endif
}

inline constexpr bool is_pow2(std::size_t x) noexcept { return x && !(x & (x - 1)); }

inline std::size_t round_up_pow2(std::size_t x) noexcept {
  std::size_t p = 1;
  while (p < x) p <<= 1;
  return p;
}

}  // namespace mtpool

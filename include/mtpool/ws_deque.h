#pragma once
// Chase-Lev work-stealing deque, C11 memory model version from
// "Correct and Efficient Work-Stealing for Weak Memory Models" (Le et al., PPoPP'13).
//
// Single owner thread: push() / pop() at the bottom (LIFO).
// Any thread:          steal() at the top (FIFO).
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <type_traits>
#include <vector>

#include "mtpool/config.h"

namespace mtpool {

template <typename T>
class WorkStealingDeque {
  static_assert(std::is_trivially_copyable<T>::value,
                "elements are read racily via std::atomic<T>; use pointers/handles");

  struct Array {
    explicit Array(std::int64_t cap) : capacity(cap), mask(cap - 1), slots(new std::atomic<T>[cap]) {}
    T get(std::int64_t i) const noexcept { return slots[i & mask].load(std::memory_order_relaxed); }
    void put(std::int64_t i, T v) noexcept { slots[i & mask].store(v, std::memory_order_relaxed); }
    Array* grow(std::int64_t b, std::int64_t t) const {
      auto* a = new Array(capacity * 2);
      for (std::int64_t i = t; i != b; ++i) a->put(i, get(i));
      return a;
    }
    const std::int64_t capacity;
    const std::int64_t mask;
    std::unique_ptr<std::atomic<T>[]> slots;
  };

 public:
  explicit WorkStealingDeque(std::size_t capacity = 256) {
    auto* a = new Array(static_cast<std::int64_t>(round_up_pow2(capacity < 2 ? 2 : capacity)));
    garbage_.emplace_back(a);
    array_.store(a, std::memory_order_relaxed);
  }

  WorkStealingDeque(const WorkStealingDeque&) = delete;
  WorkStealingDeque& operator=(const WorkStealingDeque&) = delete;

  // Owner only.
  void push(T v) {
    std::int64_t b = bottom_.load(std::memory_order_relaxed);
    std::int64_t t = top_.load(std::memory_order_acquire);
    Array* a = array_.load(std::memory_order_relaxed);
    if (b - t > a->capacity - 1) {
      // Thieves may still read the old array, so it is retired, not freed.
      Array* bigger = a->grow(b, t);
      garbage_.emplace_back(bigger);
      array_.store(bigger, std::memory_order_release);
      a = bigger;
    }
    a->put(b, v);
    std::atomic_thread_fence(std::memory_order_release);
    bottom_.store(b + 1, std::memory_order_relaxed);
  }

  // Owner only.
  std::optional<T> pop() {
    std::int64_t b = bottom_.load(std::memory_order_relaxed) - 1;
    Array* a = array_.load(std::memory_order_relaxed);
    bottom_.store(b, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    std::int64_t t = top_.load(std::memory_order_relaxed);
    if (t > b) {  // empty
      bottom_.store(b + 1, std::memory_order_relaxed);
      return std::nullopt;
    }
    T x = a->get(b);
    if (t == b) {  // last element: race with thieves
      bool won = top_.compare_exchange_strong(t, t + 1, std::memory_order_seq_cst,
                                              std::memory_order_relaxed);
      bottom_.store(b + 1, std::memory_order_relaxed);
      if (!won) return std::nullopt;
    }
    return x;
  }

  // Any thread. Returns nullopt if empty or if it lost a race (caller may retry).
  std::optional<T> steal() {
    std::int64_t t = top_.load(std::memory_order_acquire);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    std::int64_t b = bottom_.load(std::memory_order_acquire);
    if (t >= b) return std::nullopt;
    Array* a = array_.load(std::memory_order_acquire);
    T x = a->get(t);
    if (!top_.compare_exchange_strong(t, t + 1, std::memory_order_seq_cst,
                                      std::memory_order_relaxed))
      return std::nullopt;
    return x;
  }

  std::size_t size_approx() const noexcept {
    std::int64_t b = bottom_.load(std::memory_order_relaxed);
    std::int64_t t = top_.load(std::memory_order_relaxed);
    return b > t ? static_cast<std::size_t>(b - t) : 0;
  }
  bool empty_approx() const noexcept { return size_approx() == 0; }
  std::size_t capacity() const noexcept {
    return static_cast<std::size_t>(array_.load(std::memory_order_relaxed)->capacity);
  }

 private:
  alignas(kCacheLine) std::atomic<std::int64_t> top_{0};
  alignas(kCacheLine) std::atomic<std::int64_t> bottom_{0};
  alignas(kCacheLine) std::atomic<Array*> array_{nullptr};
  std::vector<std::unique_ptr<Array>> garbage_;  // owner-only; freed with the deque
};

}  // namespace mtpool

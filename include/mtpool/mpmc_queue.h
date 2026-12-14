#pragma once
// Bounded lock-free multi-producer / multi-consumer queue (Dmitry Vyukov).
#include <atomic>
#include <cstddef>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

#include "mtpool/config.h"

namespace mtpool {

template <typename T>
class MPMCQueue {
  static_assert(std::is_nothrow_move_constructible<T>::value,
                "T must be nothrow move constructible");

  struct Cell {
    std::atomic<std::size_t> seq;
    alignas(T) unsigned char storage[sizeof(T)];
    T* ptr() noexcept { return std::launder(reinterpret_cast<T*>(storage)); }
  };

 public:
  explicit MPMCQueue(std::size_t capacity)
      : capacity_(round_up_pow2(capacity < 2 ? 2 : capacity)),
        mask_(capacity_ - 1),
        cells_(new Cell[capacity_]) {
    for (std::size_t i = 0; i < capacity_; ++i) cells_[i].seq.store(i, std::memory_order_relaxed);
    enqueue_pos_.store(0, std::memory_order_relaxed);
    dequeue_pos_.store(0, std::memory_order_relaxed);
  }

  MPMCQueue(const MPMCQueue&) = delete;
  MPMCQueue& operator=(const MPMCQueue&) = delete;

  // Must not run concurrently with other operations.
  ~MPMCQueue() {
    std::size_t e = enqueue_pos_.load(std::memory_order_relaxed);
    for (std::size_t p = dequeue_pos_.load(std::memory_order_relaxed); p != e; ++p)
      cells_[p & mask_].ptr()->~T();
  }

  std::size_t capacity() const noexcept { return capacity_; }

  bool try_push(T&& v) noexcept { return push_impl(v); }
  bool try_push(const T& v) {
    T tmp(v);  // a throwing copy must happen before a slot is claimed
    return push_impl(tmp);
  }

  bool try_pop(T& out) noexcept(std::is_nothrow_move_assignable<T>::value) {
    Cell* cell;
    std::size_t pos = dequeue_pos_.load(std::memory_order_relaxed);
    for (;;) {
      cell = &cells_[pos & mask_];
      std::size_t seq = cell->seq.load(std::memory_order_acquire);
      auto diff = static_cast<std::ptrdiff_t>(seq - (pos + 1));
      if (diff == 0) {
        if (dequeue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) break;
      } else if (diff < 0) {
        return false;  // empty
      } else {
        pos = dequeue_pos_.load(std::memory_order_relaxed);
      }
    }
    T* p = cell->ptr();
    out = std::move(*p);
    p->~T();
    cell->seq.store(pos + capacity_, std::memory_order_release);
    return true;
  }

  // Approximate under concurrency.
  std::size_t size_approx() const noexcept {
    auto e = enqueue_pos_.load(std::memory_order_relaxed);
    auto d = dequeue_pos_.load(std::memory_order_relaxed);
    return e > d ? e - d : 0;
  }
  bool empty_approx() const noexcept { return size_approx() == 0; }

 private:
  bool push_impl(T& v) noexcept {
    Cell* cell;
    std::size_t pos = enqueue_pos_.load(std::memory_order_relaxed);
    for (;;) {
      cell = &cells_[pos & mask_];
      std::size_t seq = cell->seq.load(std::memory_order_acquire);
      auto diff = static_cast<std::ptrdiff_t>(seq - pos);
      if (diff == 0) {
        if (enqueue_pos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) break;
      } else if (diff < 0) {
        return false;  // full
      } else {
        pos = enqueue_pos_.load(std::memory_order_relaxed);
      }
    }
    ::new (cell->storage) T(std::move(v));
    cell->seq.store(pos + 1, std::memory_order_release);
    return true;
  }

  const std::size_t capacity_;
  const std::size_t mask_;
  std::unique_ptr<Cell[]> cells_;
  alignas(kCacheLine) std::atomic<std::size_t> enqueue_pos_;
  alignas(kCacheLine) std::atomic<std::size_t> dequeue_pos_;
};

}  // namespace mtpool

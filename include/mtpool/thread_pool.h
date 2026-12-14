#pragma once
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <future>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "mtpool/config.h"
#include "mtpool/mpmc_queue.h"
#include "mtpool/task.h"

namespace mtpool {

struct PoolOptions {
  std::size_t threads = 0;                 // 0 => hardware_concurrency
  std::size_t global_queue_capacity = 1 << 16;
  unsigned spin_rounds = 64;               // busy-poll rounds before parking
};

class ThreadPool {
 public:
  explicit ThreadPool(PoolOptions opt = {}) : opt_(opt), global_(opt.global_queue_capacity) {
    std::size_t n = opt_.threads ? opt_.threads : std::thread::hardware_concurrency();
    if (n == 0) n = 1;
    workers_.reserve(n);
    for (std::size_t i = 0; i < n; ++i) workers_.emplace_back([this] { worker_loop(); });
  }

  explicit ThreadPool(std::size_t threads) : ThreadPool(make_opt(threads)) {}

  ThreadPool(const ThreadPool&) = delete;
  ThreadPool& operator=(const ThreadPool&) = delete;

  // Waits for all submitted tasks (including ones they spawn) to finish.
  ~ThreadPool() {
    wait_idle();
    {
      std::lock_guard<std::mutex> lk(park_mu_);
      stop_.store(true, std::memory_order_seq_cst);
    }
    park_cv_.notify_all();
    for (auto& t : workers_) t.join();
  }

  std::size_t size() const noexcept { return workers_.size(); }

  template <typename F>
  void post(F&& f) {
    enqueue(make_task(std::forward<F>(f)));
  }

  template <typename F, typename... Args>
  auto submit(F&& f, Args&&... args) {
    auto [task, fut] = make_future_task(std::forward<F>(f), std::forward<Args>(args)...);
    enqueue(task);
    return std::move(fut);
  }

  // Blocks until no task is queued or running. Must not be called from a worker.
  void wait_idle() {
    std::unique_lock<std::mutex> lk(idle_mu_);
    idle_cv_.wait(lk, [this] { return in_flight_.load(std::memory_order_acquire) == 0; });
  }

  // Number of exceptions thrown by post()-ed tasks (submit() routes them to futures).
  std::size_t exception_count() const noexcept {
    return exceptions_.load(std::memory_order_relaxed);
  }

 private:
  static PoolOptions make_opt(std::size_t threads) {
    PoolOptions o;
    o.threads = threads;
    return o;
  }

  void enqueue(TaskBase* t) {
    in_flight_.fetch_add(1, std::memory_order_relaxed);
    while (!global_.try_push(t)) std::this_thread::yield();  // back-pressure when full
    notify_one();
  }

  TaskBase* find_task() {
    TaskBase* t = nullptr;
    if (global_.try_pop(t)) return t;
    return nullptr;
  }

  bool has_visible_work() const { return !global_.empty_approx(); }

  void execute(TaskBase* t) {
    try {
      TaskBase::run_and_destroy(t);
    } catch (...) {
      exceptions_.fetch_add(1, std::memory_order_relaxed);
    }
    if (in_flight_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      std::lock_guard<std::mutex> lk(idle_mu_);
      idle_cv_.notify_all();
    }
  }

  // Dekker-style handshake with park(): publish work, full fence, then check sleepers.
  void notify_one() {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (sleepers_.load(std::memory_order_relaxed) > 0) {
      { std::lock_guard<std::mutex> lk(park_mu_); }
      park_cv_.notify_one();
    }
  }

  // Returns false when the pool is stopping.
  bool park() {
    std::unique_lock<std::mutex> lk(park_mu_);
    sleepers_.fetch_add(1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    while (!has_visible_work() && !stop_.load(std::memory_order_relaxed)) park_cv_.wait(lk);
    sleepers_.fetch_sub(1, std::memory_order_relaxed);
    return !(stop_.load(std::memory_order_relaxed) && !has_visible_work());
  }

  void worker_loop() {
    unsigned idle_rounds = 0;
    for (;;) {
      if (TaskBase* t = find_task()) {
        execute(t);
        idle_rounds = 0;
        continue;
      }
      if (idle_rounds < opt_.spin_rounds) {
        ++idle_rounds;
        if (idle_rounds < opt_.spin_rounds / 2)
          cpu_relax();
        else
          std::this_thread::yield();
        continue;
      }
      idle_rounds = 0;
      if (!park()) return;
    }
  }

  PoolOptions opt_;
  MPMCQueue<TaskBase*> global_;
  std::vector<std::thread> workers_;

  alignas(kCacheLine) std::atomic<std::int64_t> in_flight_{0};
  alignas(kCacheLine) std::atomic<int> sleepers_{0};
  std::atomic<bool> stop_{false};
  std::atomic<std::size_t> exceptions_{0};

  std::mutex park_mu_;
  std::condition_variable park_cv_;
  std::mutex idle_mu_;
  std::condition_variable idle_cv_;
};

}  // namespace mtpool

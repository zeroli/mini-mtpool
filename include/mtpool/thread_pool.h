#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "mtpool/config.h"
#include "mtpool/mpmc_queue.h"
#include "mtpool/task.h"
#include "mtpool/ws_deque.h"

namespace mtpool {

struct PoolOptions {
  std::size_t threads = 0;                 // 0 => hardware_concurrency
  std::size_t global_queue_capacity = 1 << 16;
  std::size_t local_queue_capacity = 256;  // initial; local deques grow on demand
  unsigned spin_rounds = 64;               // busy-poll rounds before parking
};

struct PoolStats {
  std::uint64_t executed = 0;
  std::uint64_t local_pops = 0;
  std::uint64_t global_pops = 0;
  std::uint64_t steals = 0;
};

class ThreadPool {
  struct alignas(kCacheLine) Worker {
    explicit Worker(std::size_t idx, std::size_t cap)
        : deque(cap), index(idx), rng(0x9E3779B97F4A7C15ull * (idx + 1)) {}
    WorkStealingDeque<TaskBase*> deque;
    std::size_t index;
    std::uint64_t rng;
    // Written only by the owning worker; relaxed atomics so stats() may read them.
    std::atomic<std::uint64_t> executed{0}, local_pops{0}, global_pops{0}, steals{0};
  };

 public:
  explicit ThreadPool(PoolOptions opt = {}) : opt_(opt), global_(opt.global_queue_capacity) {
    std::size_t n = opt_.threads ? opt_.threads : std::thread::hardware_concurrency();
    if (n == 0) n = 1;
    for (std::size_t i = 0; i < n; ++i)
      workers_.push_back(std::make_unique<Worker>(i, opt_.local_queue_capacity));
    threads_.reserve(n);
    for (std::size_t i = 0; i < n; ++i) threads_.emplace_back([this, i] { worker_loop(i); });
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
    for (auto& t : threads_) t.join();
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

  // Waits for a future. Called from a worker of this pool, it keeps executing
  // other tasks meanwhile, so recursive fork/join cannot starve the pool.
  template <typename R>
  R wait_help(std::future<R>& fut) {
    if (Worker* w = current_worker()) {
      unsigned idle = 0;
      while (fut.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        if (TaskBase* t = find_task(*w)) {
          execute(*w, t);
          idle = 0;
        } else if (++idle < 64) {
          cpu_relax();
        } else {
          std::this_thread::yield();
        }
      }
    }
    return fut.get();
  }

  // Calls fn(i) for every i in [begin, end). The range is split recursively;
  // halves land in the local deque so idle workers steal large chunks first.
  // grain == 0 picks ~8 chunks per worker. Rethrows the first exception.
  // Safe to call from inside a task (the caller helps while waiting).
  template <typename F>
  void parallel_for(std::size_t begin, std::size_t end, F&& fn, std::size_t grain = 0) {
    if (begin >= end) return;
    const std::size_t n = end - begin;
    if (grain == 0) grain = std::max<std::size_t>(1, n / (workers_.size() * 8));

    struct State {
      std::atomic<std::size_t> remaining;
      std::atomic<bool> failed{false};
      std::exception_ptr error;
      std::promise<void> done;
      std::decay_t<F>* body;
      std::size_t grain;
    };
    std::decay_t<F> body(std::forward<F>(fn));
    auto st = std::make_shared<State>();
    st->remaining.store(n, std::memory_order_relaxed);
    st->body = &body;
    st->grain = grain;
    std::future<void> fut = st->done.get_future();

    post([this, st, begin, end] { pf_split(st, begin, end); });
    wait_help(fut);
  }

 private:
  template <typename StatePtr>
  void pf_split(const StatePtr& st, std::size_t lo, std::size_t hi) {
    while (hi - lo > st->grain) {
      std::size_t mid = lo + (hi - lo) / 2;
      post([this, st, mid, hi] { pf_split(st, mid, hi); });
      hi = mid;
    }
    if (!st->failed.load(std::memory_order_relaxed)) {
      try {
        for (std::size_t i = lo; i < hi; ++i) (*st->body)(i);
      } catch (...) {
        if (!st->failed.exchange(true, std::memory_order_acq_rel)) st->error = std::current_exception();
      }
    }
    if (st->remaining.fetch_sub(hi - lo, std::memory_order_acq_rel) == hi - lo) {
      if (st->error)
        st->done.set_exception(st->error);
      else
        st->done.set_value();
    }
  }

 public:
  // Blocks until no task is queued or running. Must not be called from a worker.
  void wait_idle() {
    std::unique_lock<std::mutex> lk(idle_mu_);
    idle_cv_.wait(lk, [this] { return in_flight_.load(std::memory_order_acquire) == 0; });
  }

  // Number of exceptions thrown by post()-ed tasks (submit() routes them to futures).
  std::size_t exception_count() const noexcept {
    return exceptions_.load(std::memory_order_relaxed);
  }

  PoolStats stats() const {
    PoolStats s;
    for (auto& w : workers_) {
      s.executed += w->executed.load(std::memory_order_relaxed);
      s.local_pops += w->local_pops.load(std::memory_order_relaxed);
      s.global_pops += w->global_pops.load(std::memory_order_relaxed);
      s.steals += w->steals.load(std::memory_order_relaxed);
    }
    return s;
  }

  // Index of the calling worker in this pool, or -1 for external threads.
  int current_worker_index() const noexcept {
    Worker* w = current_worker();
    return w ? static_cast<int>(w->index) : -1;
  }

 private:
  static PoolOptions make_opt(std::size_t threads) {
    PoolOptions o;
    o.threads = threads;
    return o;
  }

  struct TlsSlot {
    const ThreadPool* pool = nullptr;
    Worker* worker = nullptr;
  };
  static TlsSlot& tls() {
    static thread_local TlsSlot slot;
    return slot;
  }
  Worker* current_worker() const noexcept {
    TlsSlot& s = tls();
    return s.pool == this ? s.worker : nullptr;
  }

  void enqueue(TaskBase* t) {
    in_flight_.fetch_add(1, std::memory_order_relaxed);
    if (Worker* w = current_worker()) {
      w->deque.push(t);  // unbounded, owner-only, no contention
    } else {
      while (!global_.try_push(t)) std::this_thread::yield();  // back-pressure when full
    }
    notify_one();
  }

  static std::uint64_t next_rand(std::uint64_t& x) noexcept {
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
  }

  // Lookup order: own deque (LIFO, hot cache) -> global queue -> steal (FIFO).
  TaskBase* find_task(Worker& w) {
    if (auto t = w.deque.pop()) {
      w.local_pops.fetch_add(1, std::memory_order_relaxed);
      return *t;
    }
    TaskBase* t = nullptr;
    if (global_.try_pop(t)) {
      w.global_pops.fetch_add(1, std::memory_order_relaxed);
      return t;
    }
    const std::size_t n = workers_.size();
    if (n > 1) {
      std::size_t start = static_cast<std::size_t>(next_rand(w.rng) % n);
      for (std::size_t k = 0; k < n; ++k) {
        Worker& victim = *workers_[(start + k) % n];
        if (&victim == &w) continue;
        if (auto s = victim.deque.steal()) {
          w.steals.fetch_add(1, std::memory_order_relaxed);
          // The victim still has work: wake a sleeper to help (wake-up cascade).
          if (!victim.deque.empty_approx()) notify_one();
          return *s;
        }
      }
    }
    return nullptr;
  }

  bool has_visible_work() const {
    if (!global_.empty_approx()) return true;
    for (auto& w : workers_)
      if (!w->deque.empty_approx()) return true;
    return false;
  }

  void execute(Worker& w, TaskBase* t) {
    try {
      TaskBase::run_and_destroy(t);
    } catch (...) {
      exceptions_.fetch_add(1, std::memory_order_relaxed);
    }
    w.executed.fetch_add(1, std::memory_order_relaxed);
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

  void worker_loop(std::size_t idx) {
    Worker& w = *workers_[idx];
    tls() = TlsSlot{this, &w};
    unsigned idle_rounds = 0;
    for (;;) {
      if (TaskBase* t = find_task(w)) {
        execute(w, t);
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
      if (!park()) break;
    }
    tls() = TlsSlot{};
  }

  PoolOptions opt_;
  MPMCQueue<TaskBase*> global_;
  std::vector<std::unique_ptr<Worker>> workers_;
  std::vector<std::thread> threads_;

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

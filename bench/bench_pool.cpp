// Compares mtpool::ThreadPool against a classic mutex + condition_variable pool.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <thread>
#include <vector>

#include "mtpool/thread_pool.h"

class MutexPool {
 public:
  explicit MutexPool(std::size_t n) {
    for (std::size_t i = 0; i < n; ++i)
      ts_.emplace_back([this] {
        for (;;) {
          std::function<void()> f;
          {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [this] { return stop_ || !q_.empty(); });
            if (stop_ && q_.empty()) return;
            f = std::move(q_.front());
            q_.pop_front();
          }
          f();
          if (pending_.fetch_sub(1) == 1) {
            std::lock_guard<std::mutex> lk(mu_);
            idle_cv_.notify_all();
          }
        }
      });
  }
  ~MutexPool() {
    {
      std::lock_guard<std::mutex> lk(mu_);
      stop_ = true;
    }
    cv_.notify_all();
    for (auto& t : ts_) t.join();
  }
  void post(std::function<void()> f) {
    pending_.fetch_add(1);
    {
      std::lock_guard<std::mutex> lk(mu_);
      q_.push_back(std::move(f));
    }
    cv_.notify_one();
  }
  void wait_idle() {
    std::unique_lock<std::mutex> lk(mu_);
    idle_cv_.wait(lk, [this] { return pending_.load() == 0; });
  }

 private:
  std::vector<std::thread> ts_;
  std::deque<std::function<void()>> q_;
  std::mutex mu_;
  std::condition_variable cv_, idle_cv_;
  std::atomic<long> pending_{0};
  bool stop_ = false;
};

template <typename F>
static double time_ms(F&& f) {
  auto t0 = std::chrono::steady_clock::now();
  f();
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

static void report(const char* name, double base, double mt) {
  std::printf("%-34s mutex-pool %9.2f ms | mtpool %9.2f ms | speedup %5.2fx\n", name, base, mt,
              base / mt);
}

int main() {
  const std::size_t threads = std::max(2u, std::thread::hardware_concurrency());
  std::printf("threads = %zu\n", threads);

  {  // 1) Many tiny tasks submitted from one external thread.
    constexpr int kTasks = 1000000;
    std::atomic<long> sink{0};
    double base, mt;
    {
      MutexPool p(threads);
      base = time_ms([&] {
        for (int i = 0; i < kTasks; ++i) p.post([&] { sink.fetch_add(1, std::memory_order_relaxed); });
        p.wait_idle();
      });
    }
    {
      mtpool::ThreadPool p(threads);
      mt = time_ms([&] {
        for (int i = 0; i < kTasks; ++i) p.post([&] { sink.fetch_add(1, std::memory_order_relaxed); });
        p.wait_idle();
      });
    }
    report("1M tiny tasks (external submit)", base, mt);
  }

  {  // 2) Fan-out: tasks spawning tasks (stresses local deques + stealing).
    constexpr int kRoots = 1000, kChildren = 1000;
    std::atomic<long> sink{0};
    double base, mt;
    {
      MutexPool p(threads);
      base = time_ms([&] {
        for (int r = 0; r < kRoots; ++r)
          p.post([&] {
            for (int c = 0; c < kChildren; ++c) p.post([&] { sink.fetch_add(1, std::memory_order_relaxed); });
          });
        p.wait_idle();
      });
    }
    {
      mtpool::ThreadPool p(threads);
      mt = time_ms([&] {
        for (int r = 0; r < kRoots; ++r)
          p.post([&] {
            for (int c = 0; c < kChildren; ++c) p.post([&] { sink.fetch_add(1, std::memory_order_relaxed); });
          });
        p.wait_idle();
      });
    }
    report("1M nested tasks (fan-out)", base, mt);
  }

  {  // 3) Data-parallel loop with uneven per-item cost.
    constexpr std::size_t kN = 1 << 20;
    std::vector<double> out(kN);
    auto work = [&](std::size_t i) {
      double x = 0;
      for (std::size_t k = 0; k < (i % 64); ++k) x += static_cast<double>(k * i) * 1e-9;
      out[i] = x;
    };
    double base, mt;
    {
      MutexPool p(threads);
      base = time_ms([&] {
        const std::size_t chunk = kN / (threads * 8);
        for (std::size_t lo = 0; lo < kN; lo += chunk)
          p.post([&, lo] {
            for (std::size_t i = lo; i < std::min(kN, lo + chunk); ++i) work(i);
          });
        p.wait_idle();
      });
    }
    {
      mtpool::ThreadPool p(threads);
      mt = time_ms([&] { p.parallel_for(0, kN, work); });
      auto s = p.stats();
      std::printf("  [mtpool stats] executed=%llu local=%llu global=%llu steals=%llu\n",
                  (unsigned long long)s.executed, (unsigned long long)s.local_pops,
                  (unsigned long long)s.global_pops, (unsigned long long)s.steals);
    }
    report("parallel_for 1M uneven items", base, mt);
  }
  return 0;
}

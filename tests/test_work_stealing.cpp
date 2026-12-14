#include <atomic>
#include <chrono>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "mini_test.h"
#include "mtpool/thread_pool.h"

using namespace mtpool;

static void busy_wait_us(int us) {
  auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(us);
  while (std::chrono::steady_clock::now() < end) {
  }
}

TEST(worker_index_visible_inside_tasks_only) {
  ThreadPool pool(3);
  EXPECT_EQ(pool.current_worker_index(), -1);
  int idx = pool.submit([&] { return pool.current_worker_index(); }).get();
  EXPECT_TRUE(idx >= 0 && idx < 3);
}

TEST(nested_tasks_go_to_local_deque) {
  ThreadPool pool(1);
  std::atomic<int> n{0};
  pool.post([&] {
    for (int i = 0; i < 100; ++i) pool.post([&] { n.fetch_add(1); });
  });
  pool.wait_idle();
  EXPECT_EQ(n.load(), 100);
  PoolStats s = pool.stats();
  EXPECT_EQ(s.executed, 101u);
  EXPECT_EQ(s.global_pops, 1u);  // only the root came from the global queue
  EXPECT_EQ(s.local_pops, 100u);
  EXPECT_EQ(s.steals, 0u);
}

// One root task spawns all work into its own deque; others must steal it.
TEST(idle_workers_steal_from_busy_one) {
  ThreadPool pool(4);
  std::mutex mu;
  std::set<int> executors;
  std::atomic<int> n{0};
  pool.post([&] {
    for (int i = 0; i < 400; ++i)
      pool.post([&] {
        busy_wait_us(200);
        {
          std::lock_guard<std::mutex> lk(mu);
          executors.insert(pool.current_worker_index());
        }
        n.fetch_add(1);
      });
  });
  pool.wait_idle();
  EXPECT_EQ(n.load(), 400);
  EXPECT_TRUE(pool.stats().steals > 0u);
  EXPECT_TRUE(executors.size() > 1u);
}

static long fib(ThreadPool& pool, int n) {
  if (n < 12) {
    long a = 0, b = 1;
    for (int i = 0; i < n; ++i) {
      long c = a + b;
      a = b;
      b = c;
    }
    return a;
  }
  auto left = pool.submit([&pool, n] { return fib(pool, n - 1); });
  long right = fib(pool, n - 2);
  return pool.wait_help(left) + right;
}

// Recursive fork/join with blocking waits must not deadlock even with 2 threads.
TEST(recursive_fork_join_with_wait_help) {
  ThreadPool pool(2);
  long r = pool.submit([&] { return fib(pool, 25); }).get();
  EXPECT_EQ(r, 75025L);
}

TEST(wait_help_from_external_thread) {
  ThreadPool pool(2);
  auto f = pool.submit([] { return 9; });
  EXPECT_EQ(pool.wait_help(f), 9);
}

TEST(mixed_external_and_internal_producers) {
  ThreadPool pool(4);
  std::atomic<int> n{0};
  std::vector<std::thread> producers;
  for (int p = 0; p < 4; ++p)
    producers.emplace_back([&] {
      for (int i = 0; i < 2000; ++i)
        pool.post([&] {
          n.fetch_add(1);
          if (n.load() % 7 == 0) pool.post([&] { n.fetch_add(1); });
        });
    });
  for (auto& t : producers) t.join();
  pool.wait_idle();
  PoolStats s = pool.stats();
  EXPECT_EQ(static_cast<std::uint64_t>(n.load()), s.executed);
  EXPECT_TRUE(n.load() >= 8000);
}

// Internal submits never touch the bounded global queue, so a tiny global
// capacity cannot deadlock a pool whose tasks fan out.
TEST(fan_out_with_tiny_global_queue) {
  PoolOptions o;
  o.threads = 2;
  o.global_queue_capacity = 2;
  o.local_queue_capacity = 2;
  ThreadPool pool(o);
  std::atomic<int> n{0};
  for (int i = 0; i < 50; ++i)
    pool.post([&] {
      for (int j = 0; j < 200; ++j) pool.post([&] { n.fetch_add(1); });
    });
  pool.wait_idle();
  EXPECT_EQ(n.load(), 10000);
}

TEST(stress_wakeups_from_parked_state) {
  ThreadPool pool(4);
  for (int round = 0; round < 100; ++round) {
    std::this_thread::sleep_for(std::chrono::microseconds(500));
    std::atomic<int> n{0};
    pool.post([&] {
      for (int i = 0; i < 32; ++i) pool.post([&] { n.fetch_add(1); });
    });
    pool.wait_idle();
    EXPECT_EQ(n.load(), 32);
  }
}

MINI_TEST_MAIN()

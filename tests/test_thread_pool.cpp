#include <atomic>
#include <chrono>
#include <numeric>
#include <stdexcept>
#include <vector>

#include "mini_test.h"
#include "mtpool/thread_pool.h"

using namespace mtpool;

TEST(submit_returns_future_value) {
  ThreadPool pool(4);
  auto f = pool.submit([](int a, int b) { return a + b; }, 2, 3);
  EXPECT_EQ(f.get(), 5);
}

TEST(many_tasks_all_run) {
  ThreadPool pool(4);
  std::atomic<int> n{0};
  for (int i = 0; i < 100000; ++i) pool.post([&] { n.fetch_add(1, std::memory_order_relaxed); });
  pool.wait_idle();
  EXPECT_EQ(n.load(), 100000);
}

TEST(futures_collect_results) {
  ThreadPool pool(3);
  std::vector<std::future<long>> fs;
  for (long i = 0; i < 1000; ++i) fs.push_back(pool.submit([i] { return i * i; }));
  long sum = 0;
  for (auto& f : fs) sum += f.get();
  long expect = 0;
  for (long i = 0; i < 1000; ++i) expect += i * i;
  EXPECT_EQ(sum, expect);
}

TEST(exception_via_future_and_post) {
  ThreadPool pool(2);
  auto f = pool.submit([]() -> int { throw std::runtime_error("x"); });
  EXPECT_THROW(f.get(), std::runtime_error);
  pool.post([] { throw std::runtime_error("y"); });
  pool.wait_idle();
  EXPECT_EQ(pool.exception_count(), 1u);
  EXPECT_EQ(pool.submit([] { return 7; }).get(), 7);  // workers survived
}

TEST(nested_submit_from_task) {
  ThreadPool pool(2);
  std::atomic<int> n{0};
  for (int i = 0; i < 100; ++i)
    pool.post([&] {
      for (int j = 0; j < 10; ++j) pool.post([&] { n.fetch_add(1); });
    });
  pool.wait_idle();
  EXPECT_EQ(n.load(), 1000);
}

TEST(destructor_drains_pending_tasks) {
  std::atomic<int> n{0};
  {
    ThreadPool pool(2);
    for (int i = 0; i < 1000; ++i) pool.post([&] { n.fetch_add(1); });
  }
  EXPECT_EQ(n.load(), 1000);
}

TEST(wake_after_long_idle) {
  ThreadPool pool(4);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));  // all workers parked
  for (int round = 0; round < 200; ++round) EXPECT_EQ(pool.submit([round] { return round; }).get(), round);
}

TEST(small_queue_back_pressure) {
  PoolOptions o;
  o.threads = 2;
  o.global_queue_capacity = 4;
  ThreadPool pool(o);
  std::atomic<int> n{0};
  for (int i = 0; i < 10000; ++i) pool.post([&] { n.fetch_add(1); });
  pool.wait_idle();
  EXPECT_EQ(n.load(), 10000);
}

TEST(repeated_create_destroy) {
  for (int i = 0; i < 50; ++i) {
    ThreadPool pool(3);
    EXPECT_EQ(pool.submit([] { return 1; }).get(), 1);
  }
}

MINI_TEST_MAIN()

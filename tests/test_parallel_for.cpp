#include <atomic>
#include <numeric>
#include <stdexcept>
#include <vector>

#include "mini_test.h"
#include "mtpool/thread_pool.h"

using namespace mtpool;

TEST(each_index_visited_exactly_once) {
  ThreadPool pool(4);
  const std::size_t n = 100003;
  std::vector<std::atomic<int>> hits(n);
  for (auto& h : hits) h.store(0);
  pool.parallel_for(0, n, [&](std::size_t i) { hits[i].fetch_add(1); });
  bool ok = true;
  for (auto& h : hits) ok &= (h.load() == 1);
  EXPECT_TRUE(ok);
}

TEST(empty_and_tiny_ranges) {
  ThreadPool pool(2);
  int calls = 0;
  pool.parallel_for(5, 5, [&](std::size_t) { ++calls; });
  pool.parallel_for(7, 3, [&](std::size_t) { ++calls; });
  EXPECT_EQ(calls, 0);
  std::atomic<int> c{0};
  pool.parallel_for(10, 11, [&](std::size_t i) { c.fetch_add(static_cast<int>(i)); });
  EXPECT_EQ(c.load(), 10);
}

TEST(explicit_grain_and_offset_range) {
  ThreadPool pool(3);
  std::vector<long> v(1000, 0);
  pool.parallel_for(100, 900, [&](std::size_t i) { v[i] = static_cast<long>(i); }, 7);
  long sum = std::accumulate(v.begin(), v.end(), 0L);
  long expect = 0;
  for (long i = 100; i < 900; ++i) expect += i;
  EXPECT_EQ(sum, expect);
  EXPECT_EQ(v[99], 0L);
  EXPECT_EQ(v[900], 0L);
}

TEST(exception_is_rethrown_to_caller) {
  ThreadPool pool(4);
  EXPECT_THROW(pool.parallel_for(0, 10000,
                                 [](std::size_t i) {
                                   if (i == 4321) throw std::runtime_error("bad index");
                                 }),
               std::runtime_error);
  std::atomic<int> c{0};
  pool.parallel_for(0, 100, [&](std::size_t) { c.fetch_add(1); });  // pool still usable
  EXPECT_EQ(c.load(), 100);
}

TEST(nested_parallel_for_inside_task) {
  ThreadPool pool(2);
  std::atomic<long> total{0};
  pool.parallel_for(0, 8, [&](std::size_t) {
    pool.parallel_for(0, 1000, [&](std::size_t j) { total.fetch_add(static_cast<long>(j)); });
  });
  EXPECT_EQ(total.load(), 8L * 999 * 1000 / 2);
}

TEST(work_is_spread_by_stealing) {
  ThreadPool pool(4);
  std::vector<std::atomic<int>> per_worker(4);
  for (auto& p : per_worker) p.store(0);
  pool.parallel_for(0, 4000, [&](std::size_t) {
    volatile double x = 0;
    for (int k = 0; k < 20000; ++k) x = x + k * 0.5;
    per_worker[static_cast<std::size_t>(pool.current_worker_index())].fetch_add(1);
  });
  int participants = 0;
  for (auto& p : per_worker) participants += p.load() > 0;
  EXPECT_TRUE(participants > 1);
  EXPECT_TRUE(pool.stats().steals > 0u);
}

MINI_TEST_MAIN()

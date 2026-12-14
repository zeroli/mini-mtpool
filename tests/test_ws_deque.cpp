#include <atomic>
#include <thread>
#include <vector>

#include "mini_test.h"
#include "mtpool/ws_deque.h"

using namespace mtpool;

TEST(owner_pop_is_lifo) {
  WorkStealingDeque<int> d(4);
  for (int i = 0; i < 3; ++i) d.push(i);
  EXPECT_EQ(*d.pop(), 2);
  EXPECT_EQ(*d.pop(), 1);
  EXPECT_EQ(*d.pop(), 0);
  EXPECT_FALSE(d.pop().has_value());
}

TEST(steal_is_fifo) {
  WorkStealingDeque<int> d(4);
  for (int i = 0; i < 3; ++i) d.push(i);
  EXPECT_EQ(*d.steal(), 0);
  EXPECT_EQ(*d.steal(), 1);
  EXPECT_EQ(*d.pop(), 2);
  EXPECT_FALSE(d.steal().has_value());
}

TEST(grows_beyond_initial_capacity) {
  WorkStealingDeque<int> d(2);
  for (int i = 0; i < 1000; ++i) d.push(i);
  EXPECT_TRUE(d.capacity() >= 1000u);
  EXPECT_EQ(d.size_approx(), 1000u);
  for (int i = 0; i < 500; ++i) EXPECT_EQ(*d.steal(), i);
  for (int i = 999; i >= 500; --i) EXPECT_EQ(*d.pop(), i);
  EXPECT_TRUE(d.empty_approx());
}

TEST(empty_after_interleaved_ops) {
  WorkStealingDeque<int> d(2);
  for (int r = 0; r < 100; ++r) {
    d.push(r);
    EXPECT_EQ(*d.pop(), r);
    EXPECT_FALSE(d.pop().has_value());
    EXPECT_FALSE(d.steal().has_value());
  }
}

// Owner pushes/pops while thieves steal concurrently, starting from a tiny
// capacity so resizing happens under contention. Every item must be taken once.
TEST(concurrent_owner_and_thieves) {
  constexpr int kItems = 200000, kThieves = 4;
  WorkStealingDeque<int> d(2);
  std::vector<std::atomic<int>> seen(kItems);
  for (auto& s : seen) s.store(0);
  std::atomic<int> taken{0};
  std::atomic<bool> done_pushing{false};

  std::vector<std::thread> thieves;
  for (int i = 0; i < kThieves; ++i)
    thieves.emplace_back([&] {
      while (!done_pushing.load() || taken.load() < kItems) {
        if (auto v = d.steal()) {
          seen[*v].fetch_add(1);
          taken.fetch_add(1);
        } else if (done_pushing.load() && d.empty_approx()) {
          std::this_thread::yield();
        }
      }
    });

  for (int i = 0; i < kItems; ++i) {
    d.push(i);
    if (i % 3 == 0)
      if (auto v = d.pop()) {
        seen[*v].fetch_add(1);
        taken.fetch_add(1);
      }
  }
  done_pushing.store(true);
  while (auto v = d.pop()) {
    seen[*v].fetch_add(1);
    taken.fetch_add(1);
  }
  for (auto& t : thieves) t.join();

  EXPECT_EQ(taken.load(), kItems);
  bool all_once = true;
  for (auto& s : seen) all_once &= (s.load() == 1);
  EXPECT_TRUE(all_once);
}

MINI_TEST_MAIN()

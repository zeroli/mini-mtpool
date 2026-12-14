#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "mini_test.h"
#include "mtpool/mpmc_queue.h"

using namespace mtpool;

TEST(capacity_rounds_to_pow2) {
  MPMCQueue<int> q(5);
  EXPECT_EQ(q.capacity(), 8u);
}

TEST(fifo_single_thread) {
  MPMCQueue<int> q(4);
  for (int i = 0; i < 4; ++i) EXPECT_TRUE(q.try_push(i));
  EXPECT_FALSE(q.try_push(99));  // full
  int v = -1;
  for (int i = 0; i < 4; ++i) {
    EXPECT_TRUE(q.try_pop(v));
    EXPECT_EQ(v, i);
  }
  EXPECT_FALSE(q.try_pop(v));  // empty
}

TEST(wraps_around_many_times) {
  MPMCQueue<int> q(2);
  int v = -1;
  for (int i = 0; i < 1000; ++i) {
    EXPECT_TRUE(q.try_push(i));
    EXPECT_TRUE(q.try_pop(v));
    EXPECT_EQ(v, i);
  }
}

TEST(move_only_and_destructor_releases) {
  auto tracker = std::make_shared<int>(0);
  {
    MPMCQueue<std::shared_ptr<int>> q(8);
    for (int i = 0; i < 5; ++i) EXPECT_TRUE(q.try_push(std::shared_ptr<int>(tracker)));
    EXPECT_EQ(tracker.use_count(), 6L);
    std::shared_ptr<int> out;
    EXPECT_TRUE(q.try_pop(out));
    out.reset();
    EXPECT_EQ(tracker.use_count(), 5L);
  }
  EXPECT_EQ(tracker.use_count(), 1L);  // remaining elements destroyed
}

TEST(mpmc_stress_no_loss_no_dup) {
  constexpr int kProducers = 4, kConsumers = 4, kPerProducer = 100000;
  MPMCQueue<int> q(1024);
  std::vector<std::atomic<int>> seen(kProducers * kPerProducer);
  for (auto& s : seen) s.store(0);
  std::atomic<int> consumed{0};
  std::vector<std::thread> ts;
  for (int p = 0; p < kProducers; ++p)
    ts.emplace_back([&, p] {
      for (int i = 0; i < kPerProducer; ++i)
        while (!q.try_push(p * kPerProducer + i)) std::this_thread::yield();
    });
  for (int c = 0; c < kConsumers; ++c)
    ts.emplace_back([&] {
      int v = 0;
      while (consumed.load() < kProducers * kPerProducer) {
        if (q.try_pop(v)) {
          seen[v].fetch_add(1);
          consumed.fetch_add(1);
        } else {
          std::this_thread::yield();
        }
      }
    });
  for (auto& t : ts) t.join();
  bool all_once = true;
  for (auto& s : seen) all_once &= (s.load() == 1);
  EXPECT_TRUE(all_once);
  EXPECT_TRUE(q.empty_approx());
}

MINI_TEST_MAIN()

#include <memory>
#include <stdexcept>
#include <string>

#include "mini_test.h"
#include "mtpool/task.h"

using namespace mtpool;

TEST(fire_and_forget_runs_and_frees) {
  auto alive = std::make_shared<int>(0);
  int counter = 0;
  TaskBase* t = make_task([alive, &counter] { ++counter; });
  EXPECT_EQ(alive.use_count(), 2L);
  TaskBase::run_and_destroy(t);
  EXPECT_EQ(counter, 1);
  EXPECT_EQ(alive.use_count(), 1L);
}

TEST(future_task_returns_value_with_args) {
  auto [t, fut] = make_future_task([](int a, std::string s) { return s + std::to_string(a); }, 7,
                                   std::string("x"));
  TaskBase::run_and_destroy(t);
  EXPECT_EQ(fut.get(), std::string("x7"));
}

TEST(future_task_move_only_capture) {
  auto p = std::make_unique<int>(41);
  auto [t, fut] = make_future_task([q = std::move(p)] { return *q + 1; });
  TaskBase::run_and_destroy(t);
  EXPECT_EQ(fut.get(), 42);
}

TEST(future_task_propagates_exception) {
  auto [t, fut] = make_future_task([]() -> int { throw std::runtime_error("boom"); });
  TaskBase::run_and_destroy(t);  // packaged_task stores the exception, does not throw
  EXPECT_THROW(fut.get(), std::runtime_error);
}

TEST(plain_task_exception_still_frees) {
  auto alive = std::make_shared<int>(0);
  TaskBase* t = make_task([alive] { throw std::logic_error("x"); });
  EXPECT_THROW(TaskBase::run_and_destroy(t), std::logic_error);
  EXPECT_EQ(alive.use_count(), 1L);
}

MINI_TEST_MAIN()

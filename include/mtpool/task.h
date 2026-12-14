#pragma once
// Type-erased, heap-allocated task node. Queues carry raw TaskBase* so that
// every queue operation moves only one machine word.
#include <functional>
#include <future>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>

namespace mtpool {

class TaskBase {
 public:
  virtual ~TaskBase() = default;
  virtual void run() = 0;

  // Runs and frees the task; the task is destroyed even if run() throws.
  static void run_and_destroy(TaskBase* t) {
    std::unique_ptr<TaskBase> guard(t);
    t->run();
  }
};

template <typename F>
class FunctionTask final : public TaskBase {
 public:
  explicit FunctionTask(F&& f) : f_(std::move(f)) {}
  explicit FunctionTask(const F& f) : f_(f) {}
  void run() override { f_(); }

 private:
  F f_;
};

// Fire-and-forget task.
template <typename F>
TaskBase* make_task(F&& f) {
  return new FunctionTask<std::decay_t<F>>(std::forward<F>(f));
}

template <typename F, typename... Args>
using invoke_result_t = std::invoke_result_t<std::decay_t<F>, std::decay_t<Args>...>;

// Task whose result (or exception) is delivered through a std::future.
template <typename F, typename... Args>
std::pair<TaskBase*, std::future<invoke_result_t<F, Args...>>> make_future_task(F&& f,
                                                                               Args&&... args) {
  using R = invoke_result_t<F, Args...>;
  auto bound = [fn = std::forward<F>(f),
                tup = std::make_tuple(std::forward<Args>(args)...)]() mutable -> R {
    return std::apply(std::move(fn), std::move(tup));
  };
  std::packaged_task<R()> pt(std::move(bound));
  auto fut = pt.get_future();
  return {make_task(std::move(pt)), std::move(fut)};
}

}  // namespace mtpool

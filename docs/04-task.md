# 04 任务对象（tag: v0.4-task）

文件：`include/mtpool/task.h`，测试：`tests/test_task.cpp`

## 1. 设计取舍
候选方案：
| 方案 | 入队成本 | 问题 |
|---|---|---|
| `std::function<void()>` 值入队 | 拷贝 32~64 字节 | 要求可拷贝，无法装 `packaged_task`/`unique_ptr` 捕获；不满足 Chase-Lev 的 trivially copyable 要求 |
| 带 SBO 的 move-only 包装 | 移动 64+ 字节 | 同样不能放进 `std::atomic<T>` |
| **侵入式堆节点 `TaskBase*`**（采用） | 1 个指针 | 每任务 1 次堆分配 |

Chase-Lev deque 的槽必须是 `std::atomic<T>`，因此元素只能是指针这样的平凡类型。
采用"每个任务一次 `new`，队列只搬运指针"的方案：所有队列操作都是单字原子操作，
任务对象大小任意（lambda 捕获、`packaged_task`、move-only 对象均可）。

## 2. 结构
```cpp
class TaskBase { virtual ~TaskBase(); virtual void run() = 0;
                 static void run_and_destroy(TaskBase*); };
template<F> class FunctionTask : TaskBase { F f_; void run() override { f_(); } };

TaskBase* make_task(F&&);                                  // fire-and-forget
pair<TaskBase*, future<R>> make_future_task(F&&, Args&&...); // 带返回值
```

- **所有权**：`make_*` 返回的裸指针由"拿到它的人"负责；最终总是由 `run_and_destroy` 执行并释放。
  用 `unique_ptr` 作 guard，`run()` 抛异常也不会泄漏。线程池析构时对残留任务同样调用 delete。
- **future 任务**：参数按值 `decay` 存入 tuple，用 `std::apply` 调用；外面包一层
  `std::packaged_task<R()>`，返回值和异常都写入共享状态，`run()` 本身不抛。
- **fire-and-forget 任务的异常**：`run()` 直接抛出，由线程池 worker 捕获（见第 5/6 步），避免 worker 线程崩溃。

## 3. 测试
| 用例 | 验证点 |
|---|---|
| fire_and_forget_runs_and_frees | 执行一次并释放捕获对象 |
| future_task_returns_value_with_args | 带参数、返回值 |
| future_task_move_only_capture | 支持 move-only 捕获 |
| future_task_propagates_exception | 异常经 future 传递 |
| plain_task_exception_still_frees | 异常时任务仍被释放 |

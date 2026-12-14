# 05 基础线程池（tag: v0.5-basic-pool）

文件：`include/mtpool/thread_pool.h`，测试：`tests/test_thread_pool.cpp`

## 1. 本步范围
只有一个全局 MPMC 无锁队列，所有 worker 从中取任务。目的是先把 **API、生命周期、空闲/唤醒协议、
完成等待** 做对，第 6 步再在此基础上加入本地 deque 与窃取。

## 2. API
```cpp
struct PoolOptions { size_t threads; size_t global_queue_capacity; unsigned spin_rounds; };
ThreadPool(PoolOptions = {}); ThreadPool(size_t threads);
void post(F&&);                         // fire-and-forget
std::future<R> submit(F&&, Args&&...);  // 带返回值/异常
void wait_idle();                       // 等到没有排队或执行中的任务
size_t exception_count();               // post 任务抛出的异常数
~ThreadPool();                          // 先 wait_idle，再停止并 join
```

## 3. Worker 主循环
```
loop:
  t = find_task()            // 本步：global.try_pop
  if t: execute(t); continue
  自旋 spin_rounds 轮：前一半 cpu_relax()，后一半 yield()
  park()                     // 条件变量睡眠，返回 false 表示退出
```
三段式空闲策略：任务密集时自旋避免系统调用延迟；稍久的空闲让出 CPU；长期空闲彻底睡眠、零 CPU 占用。

## 4. 不丢唤醒的 park 协议（Dekker 握手）
经典难点：worker 检查"队列为空"之后、真正 `wait` 之前，生产者入队并 notify —— 通知丢失，任务滞留。

```
生产者 enqueue:                         worker park:
  global.push(t)                          lock(park_mu)
  fence(seq_cst)                          sleepers++
  if sleepers > 0:                        fence(seq_cst)
     lock(park_mu); unlock               while !has_work && !stop: cv.wait
     cv.notify_one()                      sleepers--
```
- 两个 seq_cst fence 保证：**要么生产者看到 sleepers>0，要么 worker 看到新任务**（不会两者都看到旧值）。
- 生产者在 notify 前短暂获取 `park_mu`：若 worker 正处于"已检查、未 wait"窗口，它持有锁，
  生产者会被阻塞直到 worker 进入 `wait`（wait 原子地释放锁），因此 notify 必然送达。
- 快路径：无人睡眠时生产者只多一次 fence + 一次 relaxed load，不碰互斥锁。

## 5. 完成计数与 wait_idle
- `in_flight_`：入队前 `+1`，执行完 `-1`。嵌套提交时子任务在父任务结束前已 `+1`，计数不会提前归零。
- 归零的 worker 在 `idle_mu_` 下 `notify_all`，`wait_idle()` 用谓词等待，无丢失唤醒。

## 6. 异常处理
- `submit`：异常由 `packaged_task` 存入 future；
- `post`：worker 捕获所有异常并计数，worker 不会因用户代码崩溃。

## 7. 关闭语义
析构：`wait_idle()` → 在 `park_mu_` 下置 `stop_` → `notify_all` → join。
`park()` 只有在 `stop_ && 没有可见任务` 时返回 false，保证不会丢弃任务。

## 8. 背压
全局队列满时 `enqueue` 会 `yield` 重试。已知限制：若所有 worker 都在任务内部向已满的全局队列提交，
会相互等待。第 6 步中 worker 内部提交改走本地无界 deque，从根本上消除该问题。

## 9. 测试
| 用例 | 验证点 |
|---|---|
| submit_returns_future_value | 参数绑定与返回值 |
| many_tasks_all_run | 10 万任务全部执行，wait_idle 正确 |
| futures_collect_results | 1000 个 future 结果正确 |
| exception_via_future_and_post | 两种异常路径；worker 存活 |
| nested_submit_from_task | 任务内提交任务，wait_idle 等待全部 |
| destructor_drains_pending_tasks | 析构前执行完所有任务 |
| wake_after_long_idle | 全部 park 后反复唤醒（检测丢失唤醒） |
| small_queue_back_pressure | 容量 4 的全局队列下 1 万任务 |
| repeated_create_destroy | 反复创建销毁无死锁 |

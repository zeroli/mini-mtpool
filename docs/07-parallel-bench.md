# 07 parallel_for 与基准测试（tag: v0.7-parallel-bench）

文件：`include/mtpool/thread_pool.h`（`parallel_for`），`tests/test_parallel_for.cpp`，`bench/bench_pool.cpp`

## 1. `parallel_for(begin, end, fn, grain = 0)`
```
parallel_for:
  state = { remaining = n, failed, error, promise, body*, grain }
  post(split(begin, end)); wait_help(future)

split(lo, hi):                      // 在某个 worker 上执行
  while hi - lo > grain:
     mid = (lo+hi)/2
     post(split(mid, hi))           // 右半进入本 worker 的 deque —— 可被窃取
     hi = mid                       // 自己继续拆左半
  for i in [lo, hi): fn(i)
  if remaining.fetch_sub(hi-lo) == hi-lo: 完成 promise
```

### 为什么递归二分而不是平均切块
- 本 worker 的 deque 里自底向上是越来越小的区间；窃贼从 top 偷，拿到的是 **最大** 的半区间，
  一次窃取就能获得大量工作，然后在自己的 deque 中继续二分 —— 负载在 O(log n) 次窃取内铺满所有 worker。
- 每项成本不均匀时，空闲 worker 自动去偷，没有静态切块的"长尾"问题。

### 粒度
`grain == 0` 时取 `n / (workers * 8)`：每个 worker 约 8 个叶子块，兼顾负载均衡和任务开销。

### 完成检测与异常
- `remaining` 以 **元素个数** 递减，最后一个把它减到 0 的叶子负责 `set_value/set_exception`；
  `acq_rel` 的 RMW 链保证所有叶子的写入（包括 `error`）对完成者可见。
- 第一个异常经 `failed.exchange(true)` 记录，其余叶子跳过计算但仍递减计数，最终 `wait_help` 重新抛出。
- `body` 存在调用者栈上，`state` 用 `shared_ptr`；调用者在 future 就绪前不会返回，所以栈引用安全。

### 嵌套
`parallel_for` 内部用 `wait_help` 等待：在 worker 内调用时边等边执行任务，嵌套 `parallel_for` 不会死锁。

## 2. 测试
| 用例 | 验证点 |
|---|---|
| each_index_visited_exactly_once | 100003（非 2 的幂）个下标恰好访问一次 |
| empty_and_tiny_ranges | 空区间、反向区间、单元素 |
| explicit_grain_and_offset_range | 自定义粒度、非零起点、不越界 |
| exception_is_rethrown_to_caller | 异常传回调用者，池仍可用 |
| nested_parallel_for_inside_task | 2 线程下嵌套 parallel_for |
| work_is_spread_by_stealing | 多个 worker 参与，steals>0 |

## 3. 基准（`build/bench_pool.exe`，Release，MinGW g++ 16，18 线程）
基线为经典 `mutex + condition_variable + std::deque<std::function>` 线程池。

| 场景 | mutex-pool | mtpool | 加速 |
|---|---|---|---|
| 外部线程提交 100 万个微任务 | 19146 ms | 1842 ms | 10.4x |
| 1000 个任务各自再提交 1000 个子任务 | 912 ms | 206 ms | 4.4x |
| 100 万个成本不均的循环项（`parallel_for` vs 静态分块） | 13.9 ms | 7.3 ms | 1.9x |

parallel_for 统计：`executed=256 local=156 global=1 steals=99` —— 只有 1 个根任务来自全局队列，
其余全部在 deque 内分发，99 次窃取即完成 18 个线程间的负载均衡。

分析：
- 微任务场景中基线的瓶颈是单把锁上 18 个消费者 + 1 个生产者的激烈竞争；mtpool 的生产/消费各只需一次 CAS，
  且无人睡眠时提交不触碰互斥锁。
- 扇出场景中子任务进入本地 deque，owner 端无原子 RMW，绝大部分任务零竞争。

## 4. 可继续优化的方向
- 任务对象池/每线程 slab 分配，消除每任务一次 `new/delete`；
- 外部提交批量化，减少 `notify_one` 中的 fence；
- epoch/hazard pointer 回收 deque 旧数组；
- 每个 worker 独立 park 槽 + 定向唤醒，减少 `park_mu_` 争用；
- CPU 亲和性绑定、NUMA 感知的窃取顺序。

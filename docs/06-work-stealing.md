# 06 工作窃取（tag: v0.6-work-stealing）

文件：`include/mtpool/thread_pool.h`，测试：`tests/test_work_stealing.cpp`（第 5 步测试全部保留并通过）

## 1. 结构变化
```
ThreadPool
 ├─ global_  : MPMCQueue<TaskBase*>            外部线程提交入口（有界）
 ├─ workers_ : vector<unique_ptr<Worker>>      每个 worker 独占一个缓存行起始
 │    Worker { WorkStealingDeque<TaskBase*> deque; index; rng; 统计计数器 }
 └─ thread_local TlsSlot { pool, worker }      识别"当前线程是不是本池 worker"
```
`Worker` 含原子变量不可移动，所以用 `unique_ptr` 存放；`alignas(64)` 避免相邻 worker 的统计计数器伪共享。

## 2. 提交路由
| 调用者 | 去向 | 原因 |
|---|---|---|
| 外部线程 | 全局 MPMC 队列 | 外部线程不拥有 deque |
| 本池 worker（任务内部） | 自己 deque 的 bottom | 无竞争（只有 owner 写 bottom）、缓存热、无界 |

`TlsSlot` 同时记录 pool 指针，多个线程池共存时，A 池的 worker 向 B 池提交会正确地走 B 的全局队列。

## 3. 取任务顺序 `find_task`
1. `own.deque.pop()` —— LIFO，刚产生的子任务数据仍在 L1/L2；
2. `global_.try_pop()` —— 外部任务；
3. **随机起点轮询窃取**：`start = xorshift() % n`，依次尝试 n-1 个受害者的 `steal()`（FIFO，拿最老 = 通常最大的任务）。
   随机起点使多个窃贼分散到不同受害者，避免都挤在 worker 0 上 CAS。
4. 窃取成功后若受害者仍有任务且有人在睡，`notify_one()` 唤醒下一个 —— **唤醒级联**：
   一个任务扇出大量子任务时，只需一次外部唤醒，空闲 worker 会逐个被拉起来参与。

## 4. park 协议的扩展
`has_visible_work()` 现在检查全局队列 **以及所有 deque**。
deque 的 `push` 末尾是 `fence(release); bottom.store(relaxed)`，随后 `notify_one()` 中 `fence(seq_cst)`；
park 端 `sleepers++; fence(seq_cst); 读 top/bottom`。仍是第 5 步的 Dekker 握手，不会丢失唤醒。

## 5. `wait_help(future)`：防止 fork/join 饿死
在 worker 内对 future 调 `get()` 会阻塞该 worker。递归分治（如 fib）在线程数少时所有 worker 都会阻塞在
等待子任务上，而子任务就在它们自己的 deque 里 → 死锁。

`wait_help` 在 worker 线程上轮询 future，未就绪期间不断 `find_task + execute`（先执行自己 deque 里的任务，
通常恰好就是正在等的那个子任务），即 "help-first / work-first" 调度的简化版。外部线程调用时退化为 `get()`。

## 6. 背压问题的解决
第 5 步中"所有 worker 向满的全局队列提交 → 互相等待"的问题消失：worker 内部提交只进本地无界 deque。
测试 `fan_out_with_tiny_global_queue` 用容量 2 的全局队列和容量 2 的初始 deque 验证。

## 7. 统计 `stats()`
`executed / local_pops / global_pops / steals`，每个 worker 自己的计数器（relaxed，无共享写），读取时求和。

## 8. 测试
| 用例 | 验证点 |
|---|---|
| worker_index_visible_inside_tasks_only | TLS 识别 worker / 外部线程 |
| nested_tasks_go_to_local_deque | 单线程下 1 个全局 pop + 100 个本地 pop，路由正确 |
| idle_workers_steal_from_busy_one | 所有任务都在一个 deque 中，其余 worker 通过窃取参与（steals>0 且执行者>1） |
| recursive_fork_join_with_wait_help | 2 线程递归 fib(25) 不死锁且结果正确 |
| wait_help_from_external_thread | 外部线程退化为 get() |
| mixed_external_and_internal_producers | 4 个外部生产者 + 任务内二次提交，计数一致 |
| fan_out_with_tiny_global_queue | 极小队列下扇出不死锁 |
| stress_wakeups_from_parked_state | 100 轮 "全部 park → 扇出 → 唤醒级联" |

测试在 3 个进程并发（CPU 超额订阅）下各跑 8 次，全部通过。

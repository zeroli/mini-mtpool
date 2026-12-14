# 02 有界 MPMC 无锁队列（tag: v0.2-mpmc-queue）

文件：`include/mtpool/mpmc_queue.h`，测试：`tests/test_mpmc_queue.cpp`

## 1. 作用
线程池的 **全局注入队列**：任何外部线程都可以 `submit()`（多生产者），所有 worker 都会来取（多消费者）。
要求：无锁、无 ABA、FIFO、push/pop 各只需一次 CAS。

## 2. 算法：Vyukov bounded MPMC
环形数组，容量 `N`（2 的幂），每个槽 `Cell` 带一个序号 `seq`：

```
Cell { atomic<size_t> seq; storage[sizeof(T)]; }
初始：cells[i].seq = i
enqueue_pos_ / dequeue_pos_ ：单调递增的全局位置（各自独占缓存行）
```

**push**（位置 `pos`，槽 `c = cells[pos & mask]`）：
| `c.seq - pos` | 含义 | 动作 |
|---|---|---|
| `== 0` | 槽空且轮到 pos | CAS `enqueue_pos_: pos→pos+1` 抢占槽 |
| `< 0`  | 槽还存着上一圈数据 | 队列满，返回 false |
| `> 0`  | 其他生产者已抢走 pos | 重新读 `enqueue_pos_` |

抢到后：placement-new 构造元素 → `c.seq.store(pos+1, release)` 发布给消费者。

**pop**：期待 `c.seq == pos+1`（已被写入）。抢到后：移动取出元素、析构 →
`c.seq.store(pos + N, release)`，即标记为"下一圈 pos+N 的生产者可写"。

### 为什么没有 ABA
`seq` 与位置都是单调递增的 64 位计数，同一个槽每一圈的期望值都不同（`pos`, `pos+1`, `pos+N`, …），
旧值不可能再次出现。

### 内存序
- `seq` 的 `release` 写 / `acquire` 读 构成 happens-before：生产者对元素的写入对消费者可见，
  消费者的析构对下一圈生产者可见；
- `enqueue_pos_ / dequeue_pos_` 只用于"分号"，`relaxed` 即可，正确性由 `seq` 保证。

### 差值计算
`static_cast<ptrdiff_t>(seq - pos)`：先做无符号减法（回绕安全），再转有符号判断正负。

## 3. 异常安全
- 要求 `T` 为 nothrow move constructible（`static_assert`）；
- 槽一旦被 CAS 抢到就**必须**发布，否则该槽永远卡死、队列活锁。所以 `try_push(const T&)` 先在本地完成
  可能抛异常的拷贝，再调用只做 nothrow move 的 `push_impl`。

## 4. 伪共享
`enqueue_pos_`、`dequeue_pos_` 分别 `alignas(64)`，生产者和消费者不互相使对方缓存行失效。

## 5. 析构
析构函数（要求无并发）从 `dequeue_pos_` 遍历到 `enqueue_pos_` 析构残留元素，不要求 `T` 可默认构造。

## 6. 测试
| 用例 | 验证点 |
|---|---|
| capacity_rounds_to_pow2 | 容量向上取 2 的幂 |
| fifo_single_thread | FIFO、满/空返回 false |
| wraps_around_many_times | 序号多圈回绕正确 |
| move_only_and_destructor_releases | 支持 `shared_ptr`、析构释放残留元素 |
| mpmc_stress_no_loss_no_dup | 4 生产者 × 4 消费者 × 40 万元素：不丢、不重 |

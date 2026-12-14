# 03 Chase-Lev 工作窃取双端队列（tag: v0.3-ws-deque）

文件：`include/mtpool/ws_deque.h`，测试：`tests/test_ws_deque.cpp`

## 1. 作用
每个 worker 拥有一个 deque：
- **owner**（worker 自己）在 bottom 端 `push / pop`，LIFO —— 最新任务 cache 最热，且通常无竞争；
- **thief**（其他 worker）在 top 端 `steal`，FIFO —— 偷最老的任务，在分治场景里往往是粒度最大的子问题，
  一次窃取能换来大量工作，窃取次数少。

## 2. 数据结构
```
top_    : atomic<int64>  只增不减，被 thief CAS 推进（独占缓存行）
bottom_ : atomic<int64>  只有 owner 写（独占缓存行）
array_  : atomic<Array*> 环形数组，2 的幂容量，可扩容
元素    : std::atomic<T>  (T 必须 trivially copyable，线程池里存 Task*)
```
有效元素区间为 `[top, bottom)`。

## 3. 算法（Lê, Pop, Cohen, Zappa Nardelli, PPoPP'13 的 C11 版本）

**push(x)**（owner）
```
b = bottom(relaxed); t = top(acquire); a = array
if b - t > cap-1: a = grow(a)            // 满则扩容
a[b] = x
fence(release)                            // 让元素写入先于 bottom 可见
bottom = b+1 (relaxed)
```

**pop()**（owner）
```
b = bottom-1; bottom = b                  // 先"预定"最后一个元素
fence(seq_cst)                            // 关键：与 steal 中的 seq_cst fence 构成全序
t = top
if t > b:  bottom = b+1; 空
x = a[b]
if t == b:                                // 仅剩一个，可能与 thief 竞争
    won = CAS(top, t, t+1); bottom = b+1
    if !won: 空（被偷走）
return x
```

**steal()**（任意线程）
```
t = top(acquire); fence(seq_cst); b = bottom(acquire)
if t >= b: 空
x = array[t]
if !CAS(top, t, t+1): 失败（与其他 thief 或 owner 竞争失败）
return x
```

### 为什么需要两个 seq_cst fence
pop 是 "写 bottom → 读 top"，steal 是 "读 top → 读 bottom"。这是典型的 store-load 模式，
仅靠 acquire/release 无法阻止双方都看到旧值，从而 **同一元素被 owner 和 thief 同时拿走**。
两边的 seq_cst fence 保证至少有一方看到另一方的写入；对最后一个元素则由 top 上的 CAS 仲裁。

### 为什么元素要用 `std::atomic<T>`
thief 读 `a[t]` 时 owner 可能正在写同一下标的另一圈数据（随后 CAS 会失败并丢弃读到的值），
这在 C++ 内存模型中是数据竞争（UB）。用 relaxed atomic 读写即可合法化，且在 x86/ARM 上对指针零开销。

## 4. 扩容与内存回收
- 满时 owner 分配 2 倍数组，复制 `[t, b)`，`release` 发布新指针；
- thief 可能仍持有旧数组指针，**不能立即释放**。这里采用最简单且安全的策略：旧数组放入 owner 私有
  `garbage_` 列表，随 deque 析构统一释放。由于容量倍增，总浪费 < 当前容量（几何级数），可接受。
  （生产级实现可用 hazard pointer / epoch 回收。）

## 5. 返回值语义
`pop/steal` 返回 `std::optional<T>`。`steal` 返回空既可能是"真空"也可能是"竞争失败"，
调用方（线程池）会继续尝试其他受害者或稍后重试，不需要区分。

## 6. 测试
| 用例 | 验证点 |
|---|---|
| owner_pop_is_lifo | owner 端 LIFO |
| steal_is_fifo | thief 端 FIFO，与 pop 混合 |
| grows_beyond_initial_capacity | 容量 2 起步扩容到 ≥1000，数据完整 |
| empty_after_interleaved_ops | 空 deque 的 pop/steal 不破坏 top/bottom |
| concurrent_owner_and_thieves | 1 owner + 4 thief、20 万元素、并发扩容：每个元素恰好被取一次 |

## 7. 测试中发现的问题
`EXPECT_EQ(*d.pop(), 2)` 曾用 `auto&&` 绑定 `*临时optional`，表达式结束后悬垂。已将测试宏改为按值拷贝。

# 00 总体设计与实现计划

mini-mtpool 是一个 C++17、header-only 的高性能线程池，核心特性：

- **无锁多任务队列**：全局注入队列使用有界 MPMC 无锁环形队列（Vyukov 算法）；
- **每线程本地队列**：Chase-Lev 无锁工作窃取双端队列（owner 端 LIFO push/pop，thief 端 FIFO steal）；
- **Work Stealing**：空闲线程按随机起点轮询其他 worker 的队列窃取任务；
- **自适应空闲**：spin → yield → 条件变量 park，避免忙等占满 CPU；
- **易用 API**：`submit()` 返回 `std::future`，`parallel_for`、`wait_idle()` 等。

## 1. 总体架构

```
 外部线程 submit()                     worker 线程内 submit()（递归/嵌套任务）
        │                                         │
        ▼                                         ▼
 ┌───────────────────┐               ┌──────────────────────────┐
 │ 全局 MPMC 无锁队列 │               │  本 worker 的 Chase-Lev   │ push/pop (LIFO, 无竞争)
 │ (Vyukov ring)     │               │  WorkStealingDeque        │
 └─────────┬─────────┘               └────────────┬─────────────┘
           │ try_pop                              │ steal (FIFO, CAS)
           ▼                                      ▼
 ┌──────────────────────────────────────────────────────────────┐
 │ Worker 主循环：local.pop → global.pop → steal(随机受害者) → park │
 └──────────────────────────────────────────────────────────────┘
```

worker 获取任务的顺序（缓存局部性优先）：
1. 自己本地 deque 的底部（最新、cache 最热）；
2. 全局注入队列；
3. 从随机起点开始遍历其他 worker 的 deque 顶部窃取（最老、通常粒度最大）；
4. 都失败 → 自旋若干次 → yield → park 等待通知。

## 2. 目录结构

| 路径 | 内容 |
|---|---|
| `include/mtpool/config.h` | 缓存行常量、`cpu_relax`、2 的幂工具 |
| `include/mtpool/mpmc_queue.h` | 有界 MPMC 无锁队列 |
| `include/mtpool/ws_deque.h` | Chase-Lev 工作窃取双端队列 |
| `include/mtpool/task.h` | 侵入式类型擦除任务节点（队列只传 `TaskBase*`） |
| `include/mtpool/thread_pool.h` | 线程池（worker、窃取、park、API） |
| `tests/` | 自带零依赖测试框架 `mini_test.h` + 各模块单元测试 |
| `bench/` | 性能基准 |
| `docs/` | 每一步的设计实现文档 |

## 3. 分步计划（每步一个 git tag）

| Tag | 内容 | 文档 |
|---|---|---|
| `v0.1-skeleton` | CMake 工程、测试框架、基础工具 | `docs/01-skeleton.md` |
| `v0.2-mpmc-queue` | 有界 MPMC 无锁队列 | `docs/02-mpmc-queue.md` |
| `v0.3-ws-deque` | Chase-Lev 工作窃取双端队列（可扩容） | `docs/03-ws-deque.md` |
| `v0.4-task` | 侵入式类型擦除任务节点 + future 任务 | `docs/04-task.md` |
| `v0.5-basic-pool` | 基础线程池：全局队列 + future + park 协议 + `wait_idle` | `docs/05-basic-pool.md` |
| `v0.6-work-stealing` | 本地 deque + 随机窃取 + 自适应 park | `docs/06-work-stealing.md` |
| `v0.7-parallel-bench` | `parallel_for`、基准测试 | `docs/07-parallel-bench.md` |

## 4. 构建与测试

```powershell
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

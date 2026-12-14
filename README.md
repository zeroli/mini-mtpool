# mini-mtpool

C++17 header-only 高性能线程池：无锁 MPMC 全局队列 + Chase-Lev 工作窃取双端队列 + 自适应 park。

```powershell
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

```cpp
#include "mtpool/thread_pool.h"
mtpool::ThreadPool pool;                       // 默认 hardware_concurrency 个 worker
auto f = pool.submit([](int a, int b) { return a + b; }, 1, 2);
int x = f.get();                               // 3
pool.parallel_for(0, 1000000, [&](std::size_t i) { /* ... */ });
pool.wait_idle();
```

设计文档见 [docs/00-plan.md](docs/00-plan.md)，每一步对应一个 git tag 和一篇 `docs/0N-*.md`。

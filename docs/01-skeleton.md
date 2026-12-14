# 01 工程骨架（tag: v0.1-skeleton）

## 目标
搭建可构建、可测试的空工程，后续每一步只需增加头文件与 `tests/test_*.cpp`。

## 设计

### 1. header-only 库
`mtpool` 是 CMake `INTERFACE` 目标，只导出 include 路径并链接 `Threads::Threads`。
线程池的核心组件都是模板/内联代码，header-only 让编译器能跨组件内联热路径（push/pop/steal）。

### 2. 测试自动发现
`CMakeLists.txt` 用 `file(GLOB tests/test_*.cpp)` 为每个测试源生成独立可执行文件并 `add_test`，
新增测试无需改 CMake。`bench/bench_*.cpp` 同理生成基准程序（不加入 ctest）。

### 3. 零依赖测试框架 `tests/mini_test.h`
- `TEST(name)`：静态对象 `Registrar` 在 main 之前把用例注册进全局 `registry()`；
- `EXPECT_TRUE / EXPECT_FALSE / EXPECT_EQ / EXPECT_THROW`：失败只计数不中断，便于一次看到全部错误；
- `MINI_TEST_MAIN()`：运行全部用例，有失败返回 1，供 ctest 判定。

### 4. `config.h` 基础工具
| 名称 | 说明 |
|---|---|
| `kCacheLine = 64` | 用于 `alignas`，把被不同线程频繁写的原子变量隔离到不同缓存行，避免 **false sharing** |
| `cpu_relax()` | 自旋等待时执行 `pause`(x86)/`yield`(ARM)，降低功耗、让出超线程流水线 |
| `is_pow2 / round_up_pow2` | 环形缓冲容量取 2 的幂，用 `idx & mask` 代替取模 |

## 测试
`tests/test_config.cpp`：验证 2 的幂工具与 `cpu_relax` 可调用。

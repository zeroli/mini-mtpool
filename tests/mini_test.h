// Minimal self-contained unit test framework (no external dependency).
#pragma once
#include <cstdio>
#include <exception>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace mini_test {

struct Case {
  const char* name;
  std::function<void()> fn;
};

inline std::vector<Case>& registry() {
  static std::vector<Case> r;
  return r;
}

inline int& failures() {
  static int f = 0;
  return f;
}

struct Registrar {
  Registrar(const char* n, std::function<void()> f) { registry().push_back({n, std::move(f)}); }
};

inline int run_all() {
  int failed_cases = 0;
  for (auto& c : registry()) {
    int before = failures();
    std::printf("[ RUN  ] %s\n", c.name);
    try {
      c.fn();
    } catch (const std::exception& e) {
      std::printf("  uncaught exception: %s\n", e.what());
      ++failures();
    } catch (...) {
      std::printf("  uncaught unknown exception\n");
      ++failures();
    }
    bool ok = failures() == before;
    if (!ok) ++failed_cases;
    std::printf("[ %s ] %s\n", ok ? " OK " : "FAIL", c.name);
  }
  std::printf("%zu cases, %d failed\n", registry().size(), failed_cases);
  return failed_cases == 0 ? 0 : 1;
}

}  // namespace mini_test

#define MT_CAT2(a, b) a##b
#define MT_CAT(a, b) MT_CAT2(a, b)

#define TEST(name)                                                          \
  static void MT_CAT(test_fn_, name)();                                     \
  static ::mini_test::Registrar MT_CAT(test_reg_, name)(#name, &MT_CAT(test_fn_, name)); \
  static void MT_CAT(test_fn_, name)()

#define EXPECT_TRUE(cond)                                                   \
  do {                                                                      \
    if (!(cond)) {                                                          \
      std::printf("  %s:%d: EXPECT_TRUE(%s) failed\n", __FILE__, __LINE__, #cond); \
      ++::mini_test::failures();                                            \
    }                                                                       \
  } while (0)

#define EXPECT_FALSE(cond) EXPECT_TRUE(!(cond))

#define EXPECT_EQ(a, b)                                                     \
  do {                                                                      \
    auto&& va_ = (a);                                                       \
    auto&& vb_ = (b);                                                       \
    if (!(va_ == vb_)) {                                                    \
      std::ostringstream os_;                                               \
      os_ << va_ << " vs " << vb_;                                          \
      std::printf("  %s:%d: EXPECT_EQ(%s, %s) failed: %s\n", __FILE__, __LINE__, #a, #b, \
                  os_.str().c_str());                                       \
      ++::mini_test::failures();                                            \
    }                                                                       \
  } while (0)

#define EXPECT_THROW(stmt, ex)                                              \
  do {                                                                      \
    bool caught_ = false;                                                   \
    try { stmt; } catch (const ex&) { caught_ = true; }                     \
    if (!caught_) {                                                         \
      std::printf("  %s:%d: EXPECT_THROW(%s) failed\n", __FILE__, __LINE__, #stmt); \
      ++::mini_test::failures();                                            \
    }                                                                       \
  } while (0)

#define MINI_TEST_MAIN() \
  int main() { return ::mini_test::run_all(); }

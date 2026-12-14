#include "mini_test.h"
#include "mtpool/config.h"

using namespace mtpool;

TEST(pow2_helpers) {
  EXPECT_TRUE(is_pow2(1));
  EXPECT_TRUE(is_pow2(64));
  EXPECT_FALSE(is_pow2(0));
  EXPECT_FALSE(is_pow2(12));
  EXPECT_EQ(round_up_pow2(0), 1u);
  EXPECT_EQ(round_up_pow2(5), 8u);
  EXPECT_EQ(round_up_pow2(64), 64u);
}

TEST(cpu_relax_is_callable) { cpu_relax(); }

MINI_TEST_MAIN()

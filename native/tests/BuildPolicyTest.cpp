// What the core says it was built as (core/BuildPolicy.h), and the real binary's answer to
// --corevideo-print-policy (the bundle and release scripts require "policy=shipped").
#include "core/BuildPolicy.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <string>

TEST(BuildPolicy, TheLineNamesThePolicyMinimumOsAndVersion) {
  const auto line = corevideo::core::buildPolicyLine();
#if defined(COREVIDEO_SHIPPED_BUILD) && COREVIDEO_SHIPPED_BUILD
  EXPECT_EQ(std::string(corevideo::core::buildPolicyName()), "shipped");
#else
  EXPECT_EQ(std::string(corevideo::core::buildPolicyName()), "developer");
#endif
  EXPECT_EQ(line.rfind("corevideo-native policy=", 0), 0u) << line;
  EXPECT_NE(line.find(" version=" COREVIDEO_PRODUCT_VERSION), std::string::npos) << line;
#if defined(__APPLE__) && defined(COREVIDEO_EXPECTED_MINOS)
  if (std::string(COREVIDEO_EXPECTED_MINOS).size() > 0) {
    EXPECT_NE(line.find(std::string(" minos=") + COREVIDEO_EXPECTED_MINOS + " "), std::string::npos) << line;
  }
#endif
}

#if defined(COREVIDEO_NATIVE_CORE_PATH)
TEST(BuildPolicy, TheCoreBinaryAnswersTheArgumentAndExits) {
  FILE* pipe = ::popen((std::string("'") + COREVIDEO_NATIVE_CORE_PATH + "' --corevideo-print-policy").c_str(), "r");
  ASSERT_NE(pipe, nullptr);
  char buffer[256] = {};
  const auto got = std::fgets(buffer, sizeof(buffer), pipe);
  const int status = ::pclose(pipe);
  ASSERT_NE(got, nullptr);
  EXPECT_EQ(std::string(buffer), corevideo::core::buildPolicyLine() + "\n");
  EXPECT_EQ(status, 0);
}
#endif

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <string>
#include <string_view>
#include "core/ComApartmentLifetime.h"

int main(int argc, char** argv) {
#ifndef COREVIDEO_USE_SYSTEM_GTEST
  bool listTests = false;
  for (int index = 1; index < argc; ++index) {
    const std::string_view option = argv[index];
    if (option == "--gtest_list_tests") {
      listTests = true;
    } else if (option == "--gtest_also_run_disabled_tests") {
      // upstream gtest flag: DISABLED_* tests run too (still subject to the filter)
    } else if (!option.starts_with("--gtest_filter=")) {
      std::fprintf(stderr, "Unsupported native test argument: %s\n", argv[index]);
      return 2;
    }
  }
  testing::InitGoogleTest(&argc, argv);
  const auto& tests = testing::registry();
  if (std::none_of(tests.begin(), tests.end(), testing::shouldRunTest)) {
    std::fprintf(stderr, "No native tests matched the requested filter; validation is incomplete.\n");
    return 1;
  }
  if (listTests) {
    for (const auto& test : tests) {
      if (testing::shouldRunTest(test)) {
        std::printf("%s.%s\n", test.suite.c_str(), test.name.c_str());
      }
    }
    return 0;
  }
#endif
  // Match production main: COM/WinRT activation caches and worker-owned media
  // must not outlive the final apartment between successive capture fixtures.
  corevideo::core::ComApartmentLifetime apartment;
  if (!apartment.initialized()) {
    std::fprintf(stderr, "Native test COM apartment initialization failed.\n");
    return 1;
  }
#ifdef _WIN32
  // #1577: a decoder that converts a clip's audio writes a WAV to the media
  // cache, which defaults to the owner's %LOCALAPPDATA%. Tests never touch
  // real data: unless a run names its own, the cache goes under %TEMP%.
  if (const char* cache = std::getenv("COREVIDEO_MEDIA_CACHE_DIR"); !cache || !*cache) {
    if (const char* temp = std::getenv("TEMP"); temp && *temp) {
      _putenv_s("COREVIDEO_MEDIA_CACHE_DIR", (std::string(temp) + "\\corevideo-native-tests-media-cache").c_str());
    }
  }
  // OGraf lane 2: the revision cache defaults into the app folder too.
  if (const char* cache = std::getenv("COREVIDEO_OGRAF_CACHE_DIR"); !cache || !*cache) {
    if (const char* temp = std::getenv("TEMP"); temp && *temp) {
      _putenv_s("COREVIDEO_OGRAF_CACHE_DIR", (std::string(temp) + "\\corevideo-native-tests-ograf-cache").c_str());
    }
  }
#endif
  const auto environment = [](const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "<unset; factory default>";
  };
  std::fprintf(stderr, "[gpu-test-run] COREVIDEO_ISOLATE_MONITORS=%s COREVIDEO_CPU_SOURCE_PREPARATION=%s\n",
      environment("COREVIDEO_ISOLATE_MONITORS"), environment("COREVIDEO_CPU_SOURCE_PREPARATION"));
#ifdef COREVIDEO_USE_SYSTEM_GTEST
  testing::InitGoogleTest(&argc, argv);
  const auto result = testing::UnitTest::GetInstance()->Run();
  if (testing::UnitTest::GetInstance()->test_to_run_count() == 0) {
    std::fprintf(stderr, "No native tests matched the requested filter; validation is incomplete.\n");
    return 1;
  }
#else
  const auto result = testing::RUN_ALL_TESTS();
#endif
  return result;
}

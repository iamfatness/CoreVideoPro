// Browser sources (BR-1): restart-policy state machine, SHM seqlock frame
// round-trip (the Mac host's transport), add-request validation, and the
// MediaCore command/telemetry wiring (stub modules, no real host process — the
// adapter is pointed at a nonexistent exe so supervision takes the loud-failure
// path deterministically). The Windows frame ring adapter (OGraf lane 1 Task 5)
// is tested in BrowserRingAdapterTest.cpp.

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "core/BrowserSourceState.h"
#include "core/MediaCore.h"
#include "modules/BrowserHostRestartPolicy.h"
#include "modules/BrowserSourceHostAdapter.h"
#include "modules/BrowserSourceShm.h"
#include "rpc/Json.h"

#include <string>
#include <utility>
#include <vector>

using corevideo::core::MediaCore;
using corevideo::modules::BrowserHostRestartPolicy;
using corevideo::modules::BrowserSourceHostAdapter;
namespace browsershm = corevideo::modules::browsershm;
using corevideo::rpc::Json;

// ---------------------------------------------------------------------------
// BrowserHostRestartPolicy
// ---------------------------------------------------------------------------

TEST(BrowserHostRestartPolicy, BacksOffExponentiallyAndCapsAtSixtySeconds) {
  EXPECT_EQ(BrowserHostRestartPolicy::backoffDelayMs(1), 5000);
  EXPECT_EQ(BrowserHostRestartPolicy::backoffDelayMs(2), 10000);
  EXPECT_EQ(BrowserHostRestartPolicy::backoffDelayMs(3), 20000);
  EXPECT_EQ(BrowserHostRestartPolicy::backoffDelayMs(4), 40000);
  EXPECT_EQ(BrowserHostRestartPolicy::backoffDelayMs(5), 60000);
  EXPECT_EQ(BrowserHostRestartPolicy::backoffDelayMs(9), 60000);
}

TEST(BrowserHostRestartPolicy, GivesUpAfterFiveConsecutiveFailures) {
  BrowserHostRestartPolicy policy;
  int64_t now = 0;
  EXPECT_TRUE(policy.shouldAttemptRestart(now));  // first attempt is immediate
  for (int failure = 1; failure <= 4; ++failure) {
    policy.onFailure(now);
    EXPECT_FALSE(policy.gaveUp());
    EXPECT_FALSE(policy.shouldAttemptRestart(now));  // inside the backoff window
    now = policy.nextAttemptAtMs();
    EXPECT_TRUE(policy.shouldAttemptRestart(now));  // window elapsed
  }
  policy.onFailure(now);  // fifth consecutive failure
  EXPECT_TRUE(policy.gaveUp());
  EXPECT_FALSE(policy.shouldAttemptRestart(now + 3600000));  // no churn, ever
}

TEST(BrowserHostRestartPolicy, FrameResetsTheStreakAndReloadClearsGiveUp) {
  BrowserHostRestartPolicy policy;
  for (int i = 0; i < 3; ++i) {
    policy.onFailure(1000);
  }
  EXPECT_EQ(policy.consecutiveFailures(), 3);
  // #1614 review: frames reset the streak only after 60 s of health.
  policy.onHealthy(1001);  // a real frame landed
  EXPECT_EQ(policy.consecutiveFailures(), 3);
  EXPECT_TRUE(policy.shouldAttemptRestart(1001));
  policy.onHealthy(1001 + BrowserHostRestartPolicy::kHealthyResetMs);
  EXPECT_EQ(policy.consecutiveFailures(), 0);

  for (int i = 0; i < 5; ++i) {
    policy.onFailure(2000);
  }
  EXPECT_TRUE(policy.gaveUp());
  policy.reset();  // operator reload
  EXPECT_FALSE(policy.gaveUp());
  EXPECT_TRUE(policy.shouldAttemptRestart(2001));
}

// #1614 review: a host that paints and then dies again within 60 s (a GPU that
// keeps getting lost: exit 9, or a device that keeps disappearing: exit 8) keeps
// its streak and gives up after 5, instead of restarting about every 15 s forever.
TEST(BrowserHostRestartPolicy, AHostThatDiesWithinAMinuteOfHealthKeepsItsStreak) {
  BrowserHostRestartPolicy policy;
  int64_t now = 0;
  for (int i = 0; i < 5; ++i) {
    EXPECT_FALSE(policy.gaveUp()) << i;
    for (int64_t t = 0; t < 15000; t += 1000) policy.onHealthy(now + t);  // paints for 15 s
    now += 15000;
    if (i % 2 == 0) policy.onFailure(now); else policy.onFailureRetryNow();
    now += BrowserHostRestartPolicy::backoffDelayMs(policy.consecutiveFailures());
  }
  EXPECT_TRUE(policy.gaveUp());
  EXPECT_FALSE(policy.shouldAttemptRestart(now + 10'000'000));
  // A failure inside the window restarts the 60 s count.
  BrowserHostRestartPolicy other;
  other.onFailure(0);
  other.onHealthy(1000);
  other.onFailure(50'000);
  other.onHealthy(52'000);
  other.onHealthy(52'000 + BrowserHostRestartPolicy::kHealthyResetMs - 1);
  EXPECT_EQ(other.consecutiveFailures(), 2);
  other.onHealthy(52'000 + BrowserHostRestartPolicy::kHealthyResetMs);
  EXPECT_EQ(other.consecutiveFailures(), 0);
}

// ---------------------------------------------------------------------------
// BrowserSourceShm seqlock round-trip (pure buffer, no Win32)
// ---------------------------------------------------------------------------

TEST(BrowserSourceShm, WriteThenReadRoundTripsPixelsAndDims) {
  const int width = 4;
  const int height = 3;
  std::vector<uint8_t> buffer(browsershm::mappingBytes(width, height), 0);
  std::vector<uint8_t> bgra(browsershm::frameBytes(width, height));
  for (std::size_t i = 0; i < bgra.size(); ++i) {
    bgra[i] = static_cast<uint8_t>(i * 7 + 3);
  }

  ASSERT_TRUE(browsershm::writeFrame(buffer.data(), buffer.size(), bgra.data(), width, height));

  uint32_t lastSequence = 0;
  const auto read = browsershm::readNewFrame(buffer.data(), buffer.size(), lastSequence);
  ASSERT_TRUE(read.gotNewFrame);
  EXPECT_EQ(read.width, width);
  EXPECT_EQ(read.height, height);
  ASSERT_TRUE(read.pixels != nullptr);
  EXPECT_TRUE(*read.pixels == bgra);

  // Nothing new: the same sequence must not be re-delivered.
  const auto again = browsershm::readNewFrame(buffer.data(), buffer.size(), lastSequence);
  EXPECT_FALSE(again.gotNewFrame);

  // A second publish advances the sequence and delivers again.
  bgra[0] = 0xFF;
  ASSERT_TRUE(browsershm::writeFrame(buffer.data(), buffer.size(), bgra.data(), width, height));
  const auto second = browsershm::readNewFrame(buffer.data(), buffer.size(), lastSequence);
  ASSERT_TRUE(second.gotNewFrame);
  EXPECT_EQ((*second.pixels)[0], 0xFF);
}

TEST(BrowserSourceShm, RejectsMidUpdateAndOversizedFrames) {
  const int width = 2;
  const int height = 2;
  std::vector<uint8_t> buffer(browsershm::mappingBytes(width, height), 0);
  std::vector<uint8_t> bgra(browsershm::frameBytes(width, height), 0xAB);
  ASSERT_TRUE(browsershm::writeFrame(buffer.data(), buffer.size(), bgra.data(), width, height));

  // Odd sequence = writer mid-update: reader must refuse.
  browsershm::storeSeq(buffer.data(), browsershm::loadSeq(buffer.data()) | 1u);
  uint32_t lastSequence = 0;
  EXPECT_FALSE(browsershm::readNewFrame(buffer.data(), buffer.size(), lastSequence).gotNewFrame);

  // A frame larger than the mapping must be refused by the writer (never corrupt).
  EXPECT_FALSE(browsershm::writeFrame(buffer.data(), buffer.size(), bgra.data(), 64, 64));

  // A header claiming more pixels than the mapping holds must be refused by the reader.
  browsershm::storeSeq(buffer.data(), 4);  // even, "new"
  const int bogusWidth = 4096;
  std::memcpy(buffer.data() + 4, &bogusWidth, sizeof(uint32_t));
  lastSequence = 0;
  EXPECT_FALSE(browsershm::readNewFrame(buffer.data(), buffer.size(), lastSequence).gotNewFrame);
}

// ---------------------------------------------------------------------------
// Add-request validation (the URL rides a CreateProcess command line)
// ---------------------------------------------------------------------------

TEST(BrowserSourceValidation, AcceptsNormalUrlsAndRejectsHostileOnes) {
  std::string error;
  EXPECT_TRUE(BrowserSourceHostAdapter::validateAddRequest("https://example.com/overlay?x=1", 1920,
                                                           1080, 30, error));
  EXPECT_TRUE(BrowserSourceHostAdapter::validateAddRequest("data:text/html,%3Ch1%3Ehi%3C/h1%3E",
                                                           640, 360, 30, error));
  EXPECT_TRUE(BrowserSourceHostAdapter::validateAddRequest("file:///C:/show/scoreboard.html", 1280,
                                                           720, 60, error));

  EXPECT_FALSE(BrowserSourceHostAdapter::validateAddRequest("", 1920, 1080, 30, error));
  EXPECT_FALSE(BrowserSourceHostAdapter::validateAddRequest("javascript:alert(1)", 1920, 1080, 30, error));
  EXPECT_FALSE(BrowserSourceHostAdapter::validateAddRequest("https://a.com/\" --evil", 1920, 1080,
                                                            30, error));
  EXPECT_FALSE(BrowserSourceHostAdapter::validateAddRequest("https://a.com/a b", 1920, 1080, 30, error));
  EXPECT_FALSE(BrowserSourceHostAdapter::validateAddRequest("https://a.com/x", 8, 8, 30, error));
  EXPECT_FALSE(BrowserSourceHostAdapter::validateAddRequest("https://a.com/x", 1920, 1080, 0, error));
  EXPECT_FALSE(BrowserSourceHostAdapter::validateAddRequest("https://a.com/x", 1920, 1080, 120, error));
}

// ---------------------------------------------------------------------------
// MediaCore command wiring + snapshot telemetry (stub modules, no host exe)
// ---------------------------------------------------------------------------

namespace {

// Point the adapter's host resolution at a nonexistent exe so tests exercise the
// loud spawn-failure path instead of launching real browser host processes (the dev
// build stages corevideo-browser-host.exe right next to the test binary).
struct NonexistentHostExe {
  std::string previous;
  bool hadValue = false;
  NonexistentHostExe() {
    if (const char* value = std::getenv("COREVIDEO_BROWSER_HOST_PATH")) {
      previous = value; hadValue = true;
    }
#ifdef _WIN32
  _putenv_s("COREVIDEO_BROWSER_HOST_PATH", "C:\\nonexistent\\corevideo-browser-host.exe");
#else
  setenv("COREVIDEO_BROWSER_HOST_PATH", "/nonexistent/corevideo-browser-host", 1);
#endif
  }
  ~NonexistentHostExe() {
#ifdef _WIN32
    _putenv_s("COREVIDEO_BROWSER_HOST_PATH", previous.c_str());
#else
    if (hadValue) setenv("COREVIDEO_BROWSER_HOST_PATH", previous.c_str(), 1);
    else unsetenv("COREVIDEO_BROWSER_HOST_PATH");
#endif
  }
};

const Json* findBrowserSource(const Json& snapshot, const std::string& id) {
  const Json* sources = snapshot.get("browserSources");
  if (sources == nullptr || !sources->isArray()) {
    return nullptr;
  }
  for (const auto& source : sources->asArray()) {
    if (source.getString("id") == id) {
      return &source;
    }
  }
  return nullptr;
}

}  // namespace

TEST(MediaCoreBrowserCommands, AddSurfacesSourceInSnapshotAndCaptureDevices) {
  const NonexistentHostExe pinnedHost;
  MediaCore core(corevideo::modules::createStubModules());
  const Json snapshot = core.applyCommand(Json::Object{
      {"type", "browser-add"},
      {"url", "https://example.com/lower-third"},
      {"width", 1280},
      {"height", 720},
      {"fps", 30},
  });

  const Json* source = findBrowserSource(snapshot, "browser:1");
  ASSERT_NE(source, nullptr);
  EXPECT_EQ(source->getString("url"), "https://example.com/lower-third");
  EXPECT_EQ(static_cast<int>(source->getNumber("width")), 1280);
  EXPECT_EQ(static_cast<int>(source->getNumber("height")), 720);
  EXPECT_EQ(static_cast<int>(source->getNumber("fps")), 30);
  // No host exe has spawned yet (supervisor is async): the source must report a
  // non-live health, never a fake "live".
  EXPECT_NE(source->getString("health"), "live");

  // The source also presents as a capture device (vendor "browser" — the field
  // the wire JSON carries; the shell keys its Browser group on the id prefix +
  // vendor) for the Sources pickers.
  const Json* devices = snapshot.get("captureDevices");
  ASSERT_NE(devices, nullptr);
  bool found = false;
  for (const auto& device : devices->asArray()) {
    if (device.getString("id") == "browser:1") {
      found = true;
      EXPECT_EQ(device.getString("vendor"), "browser");
    }
  }
  EXPECT_TRUE(found);
}

TEST(MediaCoreBrowserCommands, RejectsInvalidUrlWithoutCreatingASource) {
  const NonexistentHostExe pinnedHost;
  MediaCore core(corevideo::modules::createStubModules());
  const Json snapshot = core.applyCommand(Json::Object{
      {"type", "browser-add"},
      {"url", "javascript:alert(1)"},
  });
  const Json* sources = snapshot.get("browserSources");
  ASSERT_NE(sources, nullptr);
  EXPECT_TRUE(sources->asArray().empty());
}

TEST(MediaCoreBrowserCommands, RemoveDeletesTheSource) {
  const NonexistentHostExe pinnedHost;
  MediaCore core(corevideo::modules::createStubModules());
  (void)core.applyCommand(Json::Object{
      {"type", "browser-add"},
      {"url", "https://example.com/a"},
  });
  const Json snapshot = core.applyCommand(Json::Object{
      {"type", "browser-remove"},
      {"browserId", "browser:1"},
  });
  EXPECT_EQ(findBrowserSource(snapshot, "browser:1"), nullptr);
}

TEST(MediaCoreBrowserCommands, AddDefaultsTo1080p30) {
  const NonexistentHostExe pinnedHost;
  MediaCore core(corevideo::modules::createStubModules());
  const Json snapshot = core.applyCommand(Json::Object{
      {"type", "browser-add"},
      {"url", "https://example.com/full-canvas"},
  });
  const Json* source = findBrowserSource(snapshot, "browser:1");
  ASSERT_NE(source, nullptr);
  EXPECT_EQ(static_cast<int>(source->getNumber("width")), 1920);
  EXPECT_EQ(static_cast<int>(source->getNumber("height")), 1080);
  EXPECT_EQ(static_cast<int>(source->getNumber("fps")), 30);
}

// OGraf lane 1 Task 6 (#1571): browser-source health reaches the snapshot.
// The keys every browser source carries, in the session snapshot and in the
// browser-add / remove / reload reply (one serializer for both).
const char* const kBrowserHealthKeys[] = {
    "framesPainted", "framesHeld", "framesLate", "framesDropped", "framesMissed", "steady",
    "generation",    "restartCount", "lastError", "isoReady",     "isoError",     "adapterLuid",
    "engine",
};

TEST(MediaCoreBrowser, SnapshotCarriesFrameCounters) {
  const NonexistentHostExe pinnedHost;
  MediaCore core(corevideo::modules::createStubModules());
  const Json snapshot = core.applyCommand(Json::Object{
      {"type", "browser-add"},
      {"url", "https://example.com/counters"},
  });
  const Json* source = findBrowserSource(snapshot, "browser:1");
  ASSERT_NE(source, nullptr);
  for (const char* key : kBrowserHealthKeys) {
    EXPECT_NE(source->get(key), nullptr) << "snapshot browserSources[] lacks " << key;
  }
  EXPECT_EQ(source->getNumber("framesDropped"), 0.0);
  ASSERT_NE(source->get("steady"), nullptr);
  EXPECT_FALSE(source->get("steady")->asBool(true));
  EXPECT_FALSE(source->getString("engine").empty());

  const Json reply = core.browserSourcesState();
  ASSERT_TRUE(reply.isArray());
  ASSERT_EQ(reply.asArray().size(), 1u);
  for (const char* key : kBrowserHealthKeys) {
    EXPECT_NE(reply.asArray()[0].get(key), nullptr) << "browser-sources reply lacks " << key;
  }
}

TEST(BrowserSourceState, SerializesEveryHealthValue) {
  corevideo::modules::BrowserSourceTelemetry item;
  item.id = "browser:3";
  item.health = "live";
  item.framesPainted = 599;
  item.framesHeld = 7;
  item.framesLate = 2;
  item.framesDropped = 4;
  item.framesMissed = 1;
  item.steady = true;
  item.generation = 5;
  item.restartCount = 4;
  item.lastError = "browser host stopped producing frames";
  item.isoReady = false;
  item.isoError = "ISO conversion failed";
  item.adapterLuid = "0:78530";
  item.engine = "cef 158.0.7";
  const Json json = corevideo::core::browserSourcesJson({item});
  ASSERT_TRUE(json.isArray());
  ASSERT_EQ(json.asArray().size(), 1u);
  const Json& source = json.asArray()[0];
  EXPECT_EQ(source.getString("id"), "browser:3");
  EXPECT_EQ(source.getNumber("framesPainted"), 599.0);
  EXPECT_EQ(source.getNumber("framesHeld"), 7.0);
  EXPECT_EQ(source.getNumber("framesLate"), 2.0);
  EXPECT_EQ(source.getNumber("framesDropped"), 4.0);
  EXPECT_EQ(source.getNumber("framesMissed"), 1.0);
  EXPECT_TRUE(source.get("steady") != nullptr && source.get("steady")->asBool());
  EXPECT_EQ(source.getNumber("generation"), 5.0);
  EXPECT_EQ(source.getNumber("restartCount"), 4.0);
  EXPECT_EQ(source.getString("lastError"), "browser host stopped producing frames");
  EXPECT_TRUE(source.get("isoReady") != nullptr && !source.get("isoReady")->asBool(true));
  EXPECT_EQ(source.getString("isoError"), "ISO conversion failed");
  EXPECT_EQ(source.getString("adapterLuid"), "0:78530");
  EXPECT_EQ(source.getString("engine"), "cef 158.0.7");
}

TEST(BrowserSourceState, EngineNamesTheBrowserThisBuildRuns) {
  const std::string engine = BrowserSourceHostAdapter::engineName();
#if defined(_WIN32) && !COREVIDEO_STUB && COREVIDEO_ENABLE_DEV_ADAPTERS && COREVIDEO_WITH_D3D11
  EXPECT_EQ(engine.rfind("cef ", 0), 0u) << engine;
  EXPECT_GT(engine.size(), 4u);
#elif defined(__APPLE__)
  EXPECT_EQ(engine, "wkwebview");
#else
  EXPECT_EQ(engine, "none");
#endif
}

// ---------------------------------------------------------------------------
// HostOptions: the CEF host's command line (OGraf lane 1, Task 4, #1571).
// Header-only and portable, so it is tested here on every platform.
// ---------------------------------------------------------------------------

#include "cef/HostOptions.h"

namespace browserhost = corevideo::browserhost;

namespace {
std::vector<std::string> clockedArgs() {
  return {"--url",     "https://example.com/g", "--width",       "1280", "--height",
          "720",       "--core-pid",            "4242",          "--ordinal", "3",
          "--generation", "7",                  "--adapter-luid", "1:78530"};
}
}  // namespace

TEST(HostOptions, ParsesClockedArgs) {
  browserhost::HostOptions options;
  std::string error;
  ASSERT_TRUE(browserhost::parseHostOptions(clockedArgs(), options, error)) << error;
  EXPECT_EQ(options.url, "https://example.com/g");
  EXPECT_EQ(options.width, 1280);
  EXPECT_EQ(options.height, 720);
  EXPECT_TRUE(options.clocked);
  EXPECT_EQ(options.corePid, 4242u);
  EXPECT_EQ(options.ordinal, 3u);
  EXPECT_EQ(options.generation, 7u);
  ASSERT_TRUE(options.hasAdapterLuid);
  EXPECT_EQ(options.adapterLuid.high, 1);
  EXPECT_EQ(options.adapterLuid.low, 78530u);
  EXPECT_EQ(browserhost::useAdapterLuidSwitchValue(options.adapterLuid), "1,78530");
  EXPECT_EQ(options.freeRunFps, 0);
  EXPECT_TRUE(options.dumpBmpPath.empty());
}

TEST(HostOptions, RejectsMissingGeneration) {
  auto args = clockedArgs();
  args.erase(args.begin() + 10, args.begin() + 12);  // drop "--generation 7"
  browserhost::HostOptions options;
  std::string error;
  EXPECT_FALSE(browserhost::parseHostOptions(args, options, error));
  EXPECT_NE(error.find("--generation"), std::string::npos) << error;
}

TEST(HostOptions, RejectsSizeOutside16To4096) {
  for (const char* bad : {"15", "4097", "0", "-5", "abc", "1920x"}) {
    auto args = clockedArgs();
    args[3] = bad;  // --width
    browserhost::HostOptions options;
    std::string error;
    EXPECT_FALSE(browserhost::parseHostOptions(args, options, error)) << bad;
    EXPECT_NE(error.find("16..4096"), std::string::npos) << bad << ": " << error;
  }
  auto args = clockedArgs();
  args[5] = "4097";  // --height
  browserhost::HostOptions options;
  std::string error;
  EXPECT_FALSE(browserhost::parseHostOptions(args, options, error));
  EXPECT_NE(error.find("16..4096"), std::string::npos) << error;
}

TEST(HostOptions, FreeRunOnlyWithSelfTest) {
  browserhost::HostOptions options;
  std::string error;
  EXPECT_FALSE(browserhost::parseHostOptions(
      {"--url", "file:///C:/page.html", "--width", "640", "--height", "360", "--free-run-fps", "60"}, options,
      error));
  EXPECT_EQ(error, "free-run is self-test only");

  error.clear();
  ASSERT_TRUE(browserhost::parseHostOptions({"--url", "file:///C:/page.html", "--width", "640", "--height", "360",
                                             "--free-run-fps", "60", "--dump-bmp", "C:\\out.bmp",
                                             "--dump-after-ms", "5000", "--exit-after-ms", "6000"},
                                            options, error))
      << error;
  EXPECT_EQ(options.freeRunFps, 60);
  EXPECT_EQ(options.dumpBmpPath, "C:\\out.bmp");
  EXPECT_EQ(options.dumpAfterMs, 5000);
  EXPECT_EQ(options.exitAfterMs, 6000);
  EXPECT_FALSE(options.clocked);
}

// The adapter LUID rides as two decimal numbers (Chromium's --use-adapter-luid
// stops the GPU process on hex, spike 2026-12-25), so hex and garbage are refused.
TEST(HostOptions, AdapterLuidIsTwoDecimalNumbers) {
  for (const char* bad : {"0x0:0x132c2", "132c2", "1,2", "1:", ":2", "1:2:3", "1:4294967296"}) {
    auto args = clockedArgs();
    args[13] = bad;
    browserhost::HostOptions options;
    std::string error;
    EXPECT_FALSE(browserhost::parseHostOptions(args, options, error)) << bad;
    EXPECT_NE(error.find("--adapter-luid"), std::string::npos) << bad << ": " << error;
  }
  auto args = clockedArgs();
  args[13] = "-1:4294967295";
  browserhost::HostOptions options;
  std::string error;
  ASSERT_TRUE(browserhost::parseHostOptions(args, options, error)) << error;
  EXPECT_EQ(options.adapterLuid.high, -1);
  EXPECT_EQ(options.adapterLuid.low, 4294967295u);
  EXPECT_EQ(browserhost::useAdapterLuidSwitchValue(options.adapterLuid), "-1,4294967295");
}

// Task 5 deleted the Task 4 BGRA bridge: the core spawns only the ring command
// line, and the BR-1 arguments are refused, never silently ignored.
TEST(HostOptions, TheBr1BridgeArgumentsAreRefused) {
  browserhost::HostOptions options;
  std::string error;
  EXPECT_FALSE(browserhost::parseHostOptions({"--url", "https://example.com/a", "--width", "1920", "--height",
                                              "1080", "--fps", "30", "--shm", "Local\\CoreVideoPro.browser.9.1"},
                                             options, error));
  EXPECT_EQ(error, "unknown argument '--fps'");
  auto args = clockedArgs();
  args.insert(args.end(), {"--shm", "Local\\CoreVideoPro.browser.4242.3"});
  EXPECT_FALSE(browserhost::parseHostOptions(args, options, error));
  EXPECT_EQ(error, "unknown argument '--shm'");
  ASSERT_TRUE(browserhost::parseHostOptions(clockedArgs(), options, error)) << error;
  EXPECT_EQ(browserhost::frameClockFps(options), 0);  // the core's doorbell drives it
}

TEST(HostOptions, SomethingMustDriveTheFrameClock) {
  browserhost::HostOptions options;
  std::string error;
  EXPECT_FALSE(
      browserhost::parseHostOptions({"--url", "https://example.com/a", "--width", "640", "--height", "360"}, options,
                                    error));
  EXPECT_NE(error.find("frame clock"), std::string::npos) << error;
  EXPECT_FALSE(browserhost::parseHostOptions({"--width", "640", "--height", "360", "--free-run-fps", "30",
                                              "--dump-bmp", "C:\\o.bmp"}, options, error));
  EXPECT_NE(error.find("--url"), std::string::npos) << error;
  EXPECT_FALSE(browserhost::parseHostOptions({"--url", "https://example.com/a", "--free-run-fps", "30", "--dump-bmp",
                                              "C:\\o.bmp", "--bogus"}, options, error));
  EXPECT_NE(error.find("--bogus"), std::string::npos) << error;
}

TEST(HostOptions, AdapterLuidAloneNamesTheMissingRingArgument) {
  const std::vector<std::pair<int, const char*>> drops = {{6, "--core-pid"}, {8, "--ordinal"}, {10, "--generation"}};
  for (const auto& [index, name] : drops) {
    auto args = clockedArgs();
    args.erase(args.begin() + index, args.begin() + index + 2);
    browserhost::HostOptions options;
    std::string error;
    EXPECT_FALSE(browserhost::parseHostOptions(args, options, error)) << name;
    EXPECT_NE(error.find(name), std::string::npos) << name << ": " << error;
  }
  browserhost::HostOptions options;
  std::string error;
  EXPECT_FALSE(browserhost::parseHostOptions({"--url", "https://example.com/a", "--adapter-luid", "0:78530"}, options,
                                             error));
  EXPECT_NE(error.find("--core-pid"), std::string::npos) << error;
}

// ---------------------------------------------------------------------------
// ProfileKey: the CEF host's per-origin profile folder (cef/ProfileKey.h)
// ---------------------------------------------------------------------------

#include "cef/ProfileKey.h"

TEST(ProfileKey, KeysByOriginAndDropsCredentials) {
  EXPECT_EQ(browserhost::profileOrigin("https://User:pw@Example.com:443/a?b#c"), "https://example.com:443");
  EXPECT_EQ(browserhost::profileKeyUtf8("https://example.com/one"), browserhost::profileKeyUtf8("HTTPS://EXAMPLE.COM/two"));
  EXPECT_NE(browserhost::profileKeyUtf8("https://example.com/"), browserhost::profileKeyUtf8("https://example.org/"));
  EXPECT_NE(browserhost::profileKeyUtf8("http://example.com/"), browserhost::profileKeyUtf8("https://example.com/"));
  EXPECT_EQ(browserhost::profileKeyUtf8("https://example.com:443/x").rfind("example.com_443-", 0), 0u);
}

// Browsers treat '\' as '/' in http(s) URLs: http://evil.com\@good.com loads
// evil.com, so it must key as evil.com, never as good.com.
TEST(ProfileKey, BackslashEndsTheAuthorityLikeABrowser) {
  EXPECT_EQ(browserhost::profileOrigin("http://evil.com\\@good.com/"), "http://evil.com");
  EXPECT_EQ(browserhost::profileKeyUtf8("http://evil.com\\@good.com/"), browserhost::profileKeyUtf8("http://evil.com/"));
  EXPECT_NE(browserhost::profileKeyUtf8("http://evil.com\\@good.com/"), browserhost::profileKeyUtf8("http://good.com/"));
}

TEST(ProfileKey, NonHttpUrlsShareTheLocalFolder) {
  EXPECT_EQ(browserhost::profileOrigin("file:///C:/page.html"), "local");
  EXPECT_EQ(browserhost::profileKeyUtf8("file:///C:/a.html"), browserhost::profileKeyUtf8("data:text/html,x"));
  EXPECT_EQ(browserhost::profileKeyUtf8("file:///C:/a.html").rfind("local-", 0), 0u);
}

// OGraf lane 2 Task 4: harness mode. The URL is fixed (the harness page), so
// --url is refused; the control pipe, revision cache and profile key come with
// the frame ring arguments.
namespace {
std::vector<std::string> harnessArgs() {
  return {"--ograf-harness", "--control-pipe", "\\\\.\\pipe\\CoreVideoPro.ograf.4242.3.7", "--ograf-cache",
          "C:\\cache\\ograf", "--profile-key", "ograf-program-1", "--width", "1920", "--height", "1080",
          "--core-pid", "4242", "--ordinal", "3", "--generation", "7", "--adapter-luid", "1:78530"};
}
}  // namespace

TEST(HostOptions, OgrafHarnessNeedsPipeCacheProfileAndRing) {
  browserhost::HostOptions options;
  std::string error;
  ASSERT_TRUE(browserhost::parseHostOptions(harnessArgs(), options, error)) << error;
  EXPECT_TRUE(options.ografHarness);
  EXPECT_EQ(options.url, std::string(browserhost::kOgrafHarnessUrl));
  EXPECT_EQ(options.controlPipe, "\\\\.\\pipe\\CoreVideoPro.ograf.4242.3.7");
  EXPECT_EQ(options.ografCache, "C:\\cache\\ograf");
  EXPECT_EQ(options.profileKey, "ograf-program-1");
  EXPECT_TRUE(options.clocked);
  for (const char* drop : {"--control-pipe", "--ograf-cache", "--profile-key", "--core-pid"}) {
    auto args = harnessArgs();
    for (size_t i = 0; i < args.size(); ++i) {
      if (args[i] == drop) {
        args.erase(args.begin() + static_cast<std::ptrdiff_t>(i), args.begin() + static_cast<std::ptrdiff_t>(i) + 2);
        break;
      }
    }
    browserhost::HostOptions missing;
    EXPECT_FALSE(browserhost::parseHostOptions(args, missing, error)) << drop;
    EXPECT_NE(error.find(drop), std::string::npos) << error;
  }
  // The three harness arguments mean nothing without --ograf-harness.
  auto plain = clockedArgs();
  plain.push_back("--profile-key");
  plain.push_back("x");
  EXPECT_FALSE(browserhost::parseHostOptions(plain, options, error));
  EXPECT_NE(error.find("--ograf-harness"), std::string::npos) << error;
  // A profile key is a folder name: no separators or dots.
  auto badKey = harnessArgs();
  badKey[6] = "..\\x";
  EXPECT_FALSE(browserhost::parseHostOptions(badKey, options, error));
}

TEST(HostOptions, OgrafHarnessRefusesUrl) {
  auto args = harnessArgs();
  args.push_back("--url");
  args.push_back("https://example.com/");
  browserhost::HostOptions options;
  std::string error;
  EXPECT_FALSE(browserhost::parseHostOptions(args, options, error));
  EXPECT_NE(error.find("--url"), std::string::npos) << error;
}

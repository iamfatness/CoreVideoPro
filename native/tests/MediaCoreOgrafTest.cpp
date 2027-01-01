// OGraf lane 2 Tasks 6-7: the core's ograf-* requests, the snapshot's ograf
// node and the ograf-action-result event (stub modules: no host starts).

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "core/MediaCore.h"
#include "core/Protocol.h"
#include "rpc/Json.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

namespace {

namespace fs = std::filesystem;
using corevideo::core::MediaCore;
using corevideo::rpc::Json;

struct OgrafFolder {
  fs::path root;
  OgrafFolder() {
    std::random_device device;
    root = fs::temp_directory_path() / ("cvp-mc-ograf-" + std::to_string(device()) + std::to_string(device()));
    fs::create_directories(root / "p");
    std::ofstream(root / "p" / "steps.ograf.json")
        << R"({"$schema":"https://ograf.ebu.io/v1/specification/json-schemas/graphics/schema.json","id":"io.test.mc","name":"MC","main":"graphic.mjs","supportsRealTime":true,"supportsNonRealTime":false})";
    std::ofstream(root / "p" / "graphic.mjs") << "export default class extends HTMLElement {}";
  }
  ~OgrafFolder() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

struct NoHostExe {
  std::string previous;
  NoHostExe() {
    if (const char* value = std::getenv("COREVIDEO_BROWSER_HOST_PATH")) previous = value;
#ifdef _WIN32
    _putenv_s("COREVIDEO_BROWSER_HOST_PATH", "C:\\nonexistent\\corevideo-browser-host.exe");
#else
    setenv("COREVIDEO_BROWSER_HOST_PATH", "/nonexistent/corevideo-browser-host", 1);
#endif
  }
  ~NoHostExe() {
#ifdef _WIN32
    _putenv_s("COREVIDEO_BROWSER_HOST_PATH", previous.c_str());
#else
    if (previous.empty()) unsetenv("COREVIDEO_BROWSER_HOST_PATH");
    else setenv("COREVIDEO_BROWSER_HOST_PATH", previous.c_str(), 1);
#endif
  }
};

}  // namespace

TEST(MediaCoreOgraf, SnapshotCarriesOgrafNodeKeys) {
  const NoHostExe noHost;
  MediaCore core(corevideo::modules::createStubModules());
  const Json snapshot = core.applyCommand(Json::Object{{"type", "browser-remove"}, {"browserId", "browser:none"}});
  const Json* node = snapshot.get("ograf");
  ASSERT_TRUE(node != nullptr && node->isObject());
  for (const char* key : {"sources", "targets", "instances"}) {
    ASSERT_TRUE(node->get(key) != nullptr && node->get(key)->isArray()) << key;
  }
  const auto& targets = node->get("targets")->asArray();
  ASSERT_EQ(targets.size(), 8u);
  for (const char* key : {"targetId", "kind", "z", "health", "lastError", "generation", "framesPainted", "framesHeld",
                          "framesLate", "framesDropped", "restartCount"}) {
    EXPECT_TRUE(targets[0].get(key) != nullptr) << key;
  }
  EXPECT_EQ(targets[0].getString("targetId"), std::string("program-1"));
  EXPECT_EQ(targets[4].getString("kind"), std::string("preview"));
}

TEST(MediaCoreOgraf, CommandsReplyAtOnceWithActionSeq) {
  const NoHostExe noHost;
  OgrafFolder folder;
  MediaCore core(corevideo::modules::createStubModules());
  const auto added = core.ografCommand("ograf-source-add", Json(Json::Object{{"path", Json(folder.root.string())}}));
  ASSERT_TRUE(added.get("ok")->asBool()) << added.stringify();
  const auto loaded = core.ografCommand(
      "ograf-load", Json(Json::Object{{"target", Json("program-3")}, {"graphicId", Json("io.test.mc")}}));
  EXPECT_TRUE(loaded.get("ok")->asBool()) << loaded.stringify();
  EXPECT_EQ(loaded.getNumber("statusCode"), 202.0);
  EXPECT_GT(loaded.getNumber("actionSeq"), 0.0);
  EXPECT_EQ(loaded.getString("instanceId").rfind("og-", 0), 0u);
  const auto unknown = core.ografCommand(
      "ograf-load", Json(Json::Object{{"target", Json("program-3")}, {"graphicId", Json("io.test.none")}}));
  EXPECT_FALSE(unknown.get("ok")->asBool());
  EXPECT_EQ(unknown.getNumber("statusCode"), 404.0);
  EXPECT_EQ(unknown.getString("statusMessage"), std::string("unknown graphic io.test.none"));
  const auto badTarget = core.ografCommand("ograf-clear", Json(Json::Object{{"target", Json("program-9")}}));
  EXPECT_EQ(badTarget.getNumber("statusCode"), 404.0);
  const Json snapshot = core.applyCommand(Json::Object{{"type", "browser-remove"}, {"browserId", "browser:none"}});
  const auto& sources = snapshot.get("ograf")->get("sources")->asArray();
  ASSERT_EQ(sources.size(), 1u);
  EXPECT_EQ(sources[0].get("packages")->asArray().size(), 1u);
  // OGraf targets never appear as browser sources.
  for (const auto& row : snapshot.get("browserSources")->asArray())
    EXPECT_EQ(row.getString("id").rfind("ograf:", 0), std::string::npos);
}

TEST(MediaCoreOgraf, ActionResultEventCarriesSeq) {
  const NoHostExe noHost;
  MediaCore core(corevideo::modules::createStubModules());
  ASSERT_TRUE(core.ografForTest() != nullptr);
  corevideo::ograf::ActionOutcome outcome;
  outcome.seq = 42;
  outcome.method = "playAction";
  outcome.statusCode = 200;
  outcome.currentStep = 1;
  core.ografForTest()->onActionResult("og-1", outcome);
  const auto events = core.drainOgrafEvents();
  ASSERT_EQ(events.size(), 1u);
  EXPECT_EQ(events[0].getString("type"), std::string("ograf-action-result"));
  EXPECT_EQ(events[0].getString("instanceId"), std::string("og-1"));
  EXPECT_EQ(events[0].getNumber("seq"), 42.0);
  EXPECT_EQ(events[0].getString("method"), std::string("playAction"));
  EXPECT_EQ(events[0].getNumber("statusCode"), 200.0);
  EXPECT_EQ(events[0].getNumber("currentStep"), 1.0);
  EXPECT_TRUE(core.drainOgrafEvents().empty());
}

TEST(MediaCoreOgraf, TheNineRequestsAreInTheRequestManifest) {
  const auto& types = corevideo::core::kCoreRequestTypes;
  for (const char* name : {"ograf-source-add", "ograf-source-remove", "ograf-load", "ograf-play", "ograf-stop",
                           "ograf-update", "ograf-custom", "ograf-dispose", "ograf-clear"}) {
    EXPECT_TRUE(std::find(types.begin(), types.end(), std::string_view(name)) != types.end()) << name;
  }
}

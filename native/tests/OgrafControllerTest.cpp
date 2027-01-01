// OGraf lane 2 Task 5: the core's OGraf controller against a fake target host
// (no processes): paired Preview/Program loads, queueing, timeouts, the
// instance cap, memory refusals and crash recovery.

#ifdef COREVIDEO_USE_SYSTEM_GTEST
#include <gtest/gtest.h>
#else
#include "gtest/gtest.h"
#endif

#include "ograf/OgrafController.h"

#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace ograf = corevideo::ograf;
using corevideo::core::SystemMemoryLevel;
using corevideo::rpc::Json;

struct FakeHost : ograf::IOgrafTargetHost {
  std::vector<std::string> starts, stops;
  std::vector<std::pair<std::string, std::string>> sent;  // target, json
  bool failStart = false;
  bool start(const std::string& target, int width, int height, std::string& error) override {
    if (failStart) {
      error = "spawn failed";
      return false;
    }
    starts.push_back(target + " " + std::to_string(width) + "x" + std::to_string(height));
    return true;
  }
  void stop(const std::string& target) override { stops.push_back(target); }
  bool send(const std::string& target, const std::string& json) override {
    sent.emplace_back(target, json);
    return true;
  }
  // The frames sent to `target` whose op is `op` (and, for actions, whose method is `method`).
  std::vector<Json> frames(const std::string& target, const std::string& op, const std::string& method = "") const {
    std::vector<Json> out;
    for (const auto& [t, json] : sent) {
      if (t != target) continue;
      auto parsed = Json::parse(json);
      if (!parsed || parsed->getString("op") != op) continue;
      if (!method.empty() && parsed->getString("method") != method) continue;
      out.push_back(*parsed);
    }
    return out;
  }
  // "op:method:instanceId" for every frame to `target`, in order.
  std::vector<std::string> trace(const std::string& target) const {
    std::vector<std::string> out;
    for (const auto& [t, json] : sent) {
      if (t != target) continue;
      auto parsed = Json::parse(json);
      out.push_back(parsed->getString("op") + ":" + parsed->getString("method") + ":" + parsed->getString("instanceId"));
    }
    return out;
  }
};

struct Rig {
  fs::path root;
  FakeHost host;
  int64_t now = 1'000'000;
  SystemMemoryLevel memory = SystemMemoryLevel::Ok;
  std::shared_ptr<ograf::OgrafCatalog> catalog;
  std::unique_ptr<ograf::OgrafController> controller;
  std::vector<std::pair<std::string, ograf::ActionOutcome>> outcomes;

  Rig() {
    std::random_device device;
    root = fs::temp_directory_path() / ("cvp-ograf-ctl-" + std::to_string(device()) + std::to_string(device()));
    writePackage("steps", R"(,"stepCount":3,"customActions":[{"id":"highlight","name":"Highlight","schema":{"type":"object","properties":{"on":{"type":"boolean"}}}}],"schema":{"type":"object","properties":{"name":{"type":"string"}}})");
    catalog = std::make_shared<ograf::OgrafCatalog>(root / "cache", false);
    controller = std::make_unique<ograf::OgrafController>(
        catalog, host, [this] { return now; },
        [this](uint64_t& freeMb) {
          freeMb = memory == SystemMemoryLevel::Ok ? 20000 : 3000;
          return memory;
        });
    controller->onActionResult = [this](const std::string& id, const ograf::ActionOutcome& outcome) {
      outcomes.emplace_back(id, outcome);
    };
  }
  ~Rig() {
    controller.reset();
    std::error_code ec;
    fs::remove_all(root, ec);
  }
  void writePackage(const std::string& name, const std::string& extra) {
    const fs::path folder = root / "src" / name;
    fs::create_directories(folder);
    std::ofstream(folder / (name + ".ograf.json"))
        << R"({"$schema":"https://ograf.ebu.io/v1/specification/json-schemas/graphics/schema.json","id":"io.test.)"
        << name << R"(","name":")" << name << R"(","main":"graphic.mjs","supportsRealTime":true,"supportsNonRealTime":false)"
        << extra << "}";
    std::ofstream(folder / "graphic.mjs") << "export default class extends HTMLElement {}";
  }
  void addSource() { ASSERT_TRUE(controller->addSource((root / "src").string()).ok); }
  void ready(const std::string& target) { controller->onChannelMessage(target, R"({"op":"ready"})"); }
  void answer(const std::string& target, uint64_t seq, const std::string& instanceId, int code,
              const std::string& message = "", std::optional<int> step = std::nullopt) {
    Json::Object result{{"op", Json("result")}, {"seq", Json(static_cast<double>(seq))},
                        {"instanceId", Json(instanceId)}, {"statusCode", Json(code)}};
    if (!message.empty()) result["statusMessage"] = Json(message);
    if (step) result["currentStep"] = Json(*step);
    controller->onChannelMessage(target, Json(result).stringify());
  }
  // Answers the newest frame of `op`/`method` sent to target with `code`.
  uint64_t answerLast(const std::string& target, const std::string& op, const std::string& method, int code,
                      const std::string& message = "", std::optional<int> step = std::nullopt) {
    const auto frames = host.frames(target, op, method);
    if (frames.empty()) return 0;
    const auto seq = static_cast<uint64_t>(frames.back().getNumber("seq"));
    answer(target, seq, frames.back().getString("instanceId"), code, message, step);
    return seq;
  }
  const ograf::ActionOutcome* outcomeFor(const std::string& instanceId, const std::string& method) const {
    for (auto it = outcomes.rbegin(); it != outcomes.rend(); ++it)
      if (it->first == instanceId && it->second.method == method) return &it->second;
    return nullptr;
  }
  Json instanceNode(const std::string& instanceId) const {
    const auto node = controller->snapshotNode();
    for (const auto& instance : node.get("instances")->asArray())
      if (instance.getString("instanceId") == instanceId) return instance;
    return Json();
  }
  // A Program instance loaded and playing at `step` on program-1.
  std::string onAir(int step) {
    addSource();
    ready("program-1");
    const auto loaded = controller->load("program-1", "io.test.steps", Json(Json::Object{{"name", Json("A")}}), "", "og-air");
    EXPECT_TRUE(loaded.ok) << loaded.statusMessage;
    answerLast("program-1", "load", "", 200);
    controller->play("og-air", step, std::nullopt, false);
    answerLast("program-1", "action", "playAction", 200, "", step);
    return "og-air";
  }
};

}  // namespace

TEST(OgrafController, LoadWaitsForReadyThenSendsLoad) {
  Rig rig;
  rig.addSource();
  const auto result = rig.controller->load("program-2", "io.test.steps", Json(Json::Object{}), "", "og-1");
  ASSERT_TRUE(result.ok) << result.statusMessage;
  EXPECT_EQ(result.statusCode, 202);
  EXPECT_NE(result.actionSeq, 0u);
  EXPECT_EQ(rig.host.starts.back(), std::string("program-2 1920x1080"));
  EXPECT_TRUE(rig.host.frames("program-2", "load").empty());
  rig.ready("program-2");
  const auto loads = rig.host.frames("program-2", "load");
  ASSERT_EQ(loads.size(), 1u);
  EXPECT_EQ(loads[0].getString("instanceId"), std::string("og-1"));
  EXPECT_EQ(loads[0].getString("moduleUrl").rfind("/r/", 0), 0u);
  EXPECT_TRUE(loads[0].get("hidden")->asBool());
  EXPECT_EQ(loads[0].get("renderCharacteristics")->get("resolution")->getNumber("width"), 1920.0);

  // No ready within 15 s: 503.
  rig.controller->load("program-3", "io.test.steps", Json(Json::Object{}), "", "og-2");
  rig.now += ograf::kOgrafReadyWaitMs + 1;
  rig.controller->tick(rig.now);
  const auto* outcome = rig.outcomeFor("og-2", "load");
  ASSERT_TRUE(outcome != nullptr);
  EXPECT_EQ(outcome->statusCode, 503);
  EXPECT_EQ(outcome->statusMessage, std::string("renderer did not start"));
  EXPECT_EQ(rig.instanceNode("og-2").getString("state"), std::string("error"));
}

TEST(OgrafController, FirstSourceWarmsProgram1AndPreview1) {
  Rig rig;
  EXPECT_TRUE(rig.host.starts.empty());
  rig.addSource();
  ASSERT_EQ(rig.host.starts.size(), 2u);
  EXPECT_EQ(rig.host.starts[0], std::string("program-1 1920x1080"));
  EXPECT_EQ(rig.host.starts[1], std::string("preview-1 1920x1080"));
  rig.writePackage("other", "");
  EXPECT_FALSE(rig.controller->addSource((rig.root / "src" / "other").string()).ok == false);
  EXPECT_EQ(rig.host.starts.size(), 2u);
}

TEST(OgrafController, PreviewLoadPairsProgramAndShowsOnlyWhenBothResolve) {
  Rig rig;
  rig.addSource();
  const auto result = rig.controller->load("preview-2", "io.test.steps", Json(Json::Object{}), "", "og-p");
  ASSERT_TRUE(result.ok) << result.statusMessage;
  rig.ready("preview-2");
  rig.ready("program-2");
  EXPECT_FALSE(result.pairedInstanceId.empty());
  const auto programLoads = rig.host.frames("program-2", "load");
  ASSERT_EQ(programLoads.size(), 1u);
  EXPECT_EQ(programLoads[0].getString("instanceId"), result.pairedInstanceId);
  EXPECT_TRUE(programLoads[0].get("hidden")->asBool());
  rig.answerLast("preview-2", "load", "", 200);
  EXPECT_TRUE(rig.host.frames("preview-2", "show").empty());
  EXPECT_EQ(rig.outcomeFor("og-p", "load"), nullptr);
  rig.answerLast("program-2", "load", "", 200);
  ASSERT_EQ(rig.host.frames("preview-2", "show").size(), 1u);
  ASSERT_TRUE(rig.outcomeFor("og-p", "load") != nullptr);
  EXPECT_EQ(rig.outcomeFor("og-p", "load")->statusCode, 200);
  EXPECT_TRUE(rig.host.frames("program-2", "show").empty());  // Program stays hidden until played
  EXPECT_EQ(rig.instanceNode("og-p").getString("pairedInstanceId"), result.pairedInstanceId);
}

TEST(OgrafController, CueRefusedWhenProgramTargetCannotLoad) {
  Rig rig;
  rig.addSource();
  rig.ready("preview-1");
  rig.ready("program-1");
  const auto result = rig.controller->load("preview-1", "io.test.steps", Json(Json::Object{}), "", "og-p");
  ASSERT_TRUE(result.ok);
  rig.answerLast("preview-1", "load", "", 200);
  rig.answerLast("program-1", "load", "", 550, "no fonts");
  const auto* outcome = rig.outcomeFor("og-p", "load");
  ASSERT_TRUE(outcome != nullptr);
  EXPECT_EQ(outcome->statusCode, 503);
  EXPECT_EQ(outcome->statusMessage, std::string("Program could not load io.test.steps: no fonts"));
  EXPECT_TRUE(rig.host.frames("preview-1", "show").empty());
  ASSERT_EQ(rig.host.frames("preview-1", "dispose").size(), 1u);
}

TEST(OgrafController, CueRefusedWhenMemoryIsLow) {
  Rig rig;
  rig.addSource();  // warms program-1 / preview-1
  rig.memory = SystemMemoryLevel::Low;
  const auto refused = rig.controller->load("program-3", "io.test.steps", Json(Json::Object{}), "", "og-m");
  EXPECT_FALSE(refused.ok);
  EXPECT_EQ(refused.statusCode, 503);
  EXPECT_EQ(refused.statusMessage, std::string("memory low: 3000 MB free"));
  rig.memory = SystemMemoryLevel::Critical;
  EXPECT_EQ(rig.controller->load("preview-3", "io.test.steps", Json(Json::Object{}), "", "og-n").statusCode, 503);
  // A target whose host already runs needs no new memory.
  rig.ready("program-1");
  EXPECT_TRUE(rig.controller->load("program-1", "io.test.steps", Json(Json::Object{}), "", "og-o").ok);
}

TEST(OgrafController, FirstPlayShowsProgramInstance) {
  Rig rig;
  rig.addSource();
  rig.ready("program-1");
  rig.controller->load("program-1", "io.test.steps", Json(Json::Object{}), "", "og-1");
  rig.answerLast("program-1", "load", "", 200);
  const auto played = rig.controller->play("og-1", std::nullopt, std::nullopt, false);
  ASSERT_TRUE(played.ok) << played.statusMessage;
  const auto trace = rig.host.trace("program-1");
  ASSERT_GE(trace.size(), 3u);
  EXPECT_EQ(trace[trace.size() - 2], std::string("show::og-1"));
  EXPECT_EQ(trace.back(), std::string("action:playAction:og-1"));
  rig.controller->play("og-1", std::nullopt, 1, false);
  EXPECT_EQ(rig.host.frames("program-1", "show").size(), 1u);
}

TEST(OgrafController, InvalidUpdateIsRefusedAndGraphicNeverCalled) {
  Rig rig;
  rig.addSource();
  rig.ready("program-1");
  const auto badLoad = rig.controller->load("program-1", "io.test.steps", Json(Json::Object{{"name", Json(3)}}), "", "og-x");
  EXPECT_EQ(badLoad.statusCode, 400);
  EXPECT_EQ(badLoad.statusMessage, std::string("/name expected string"));
  rig.controller->load("program-1", "io.test.steps", Json(Json::Object{}), "", "og-1");
  rig.answerLast("program-1", "load", "", 200);
  const size_t before = rig.host.sent.size();
  const auto result = rig.controller->update("og-1", Json(Json::Object{{"name", Json(true)}}), false);
  EXPECT_FALSE(result.ok);
  EXPECT_EQ(result.statusCode, 400);
  EXPECT_EQ(result.statusMessage, std::string("/name expected string"));
  EXPECT_EQ(rig.host.sent.size(), before);
  EXPECT_EQ(rig.controller->update("og-missing", Json(Json::Object{}), false).statusCode, 404);
}

TEST(OgrafController, CustomActionMustBeInManifest) {
  Rig rig;
  rig.addSource();
  rig.ready("program-1");
  rig.controller->load("program-1", "io.test.steps", Json(Json::Object{}), "", "og-1");
  rig.answerLast("program-1", "load", "", 200);
  const auto unknown = rig.controller->custom("og-1", "sparkle", Json(Json::Object{}), false);
  EXPECT_EQ(unknown.statusCode, 404);
  EXPECT_EQ(unknown.statusMessage, std::string("unknown custom action sparkle"));
  const auto bad = rig.controller->custom("og-1", "highlight", Json(Json::Object{{"on", Json("yes")}}), false);
  EXPECT_EQ(bad.statusCode, 400);
  const auto ok = rig.controller->custom("og-1", "highlight", Json(Json::Object{{"on", Json(true)}}), true);
  ASSERT_TRUE(ok.ok) << ok.statusMessage;
  const auto frames = rig.host.frames("program-1", "action", "customAction");
  ASSERT_EQ(frames.size(), 1u);
  EXPECT_EQ(frames[0].get("params")->getString("id"), std::string("highlight"));
  EXPECT_TRUE(frames[0].get("params")->get("skipAnimation")->asBool());
}

TEST(OgrafController, ActionsDuringLoadAreQueuedInOrder) {
  Rig rig;
  rig.addSource();
  rig.controller->load("program-2", "io.test.steps", Json(Json::Object{}), "", "og-1");
  rig.controller->play("og-1", std::nullopt, std::nullopt, false);
  rig.controller->update("og-1", Json(Json::Object{{"name", Json("B")}}), false);
  rig.controller->stop("og-1", false);
  EXPECT_TRUE(rig.host.trace("program-2").empty());
  rig.ready("program-2");
  const auto trace = rig.host.trace("program-2");
  const std::vector<std::string> expected = {"load::og-1", "show::og-1", "action:playAction:og-1",
                                             "action:updateAction:og-1", "action:stopAction:og-1"};
  EXPECT_TRUE(trace == expected);
}

TEST(OgrafController, LoadTimeoutDisposesWith504) {
  Rig rig;
  rig.addSource();
  rig.ready("program-1");
  rig.controller->load("program-1", "io.test.steps", Json(Json::Object{}), "", "og-slow");
  // The harness answers its own 10 s timeout as 504 and unmounts.
  rig.answerLast("program-1", "load", "", 504, "load did not resolve within 10000 ms");
  const auto* outcome = rig.outcomeFor("og-slow", "load");
  ASSERT_TRUE(outcome != nullptr);
  EXPECT_EQ(outcome->statusCode, 504);
  EXPECT_TRUE(rig.instanceNode("og-slow").isNull());  // disposed: gone from the snapshot
  // And when nothing answers at all, the core's backstop reports 504 and disposes.
  rig.controller->load("program-1", "io.test.steps", Json(Json::Object{}), "", "og-silent");
  rig.now += ograf::kOgrafLoadTimeoutMs + ograf::kOgrafBackstopMarginMs + 1;
  rig.controller->tick(rig.now);
  ASSERT_TRUE(rig.outcomeFor("og-silent", "load") != nullptr);
  EXPECT_EQ(rig.outcomeFor("og-silent", "load")->statusCode, 504);
  EXPECT_TRUE(rig.instanceNode("og-silent").isNull());
  EXPECT_FALSE(rig.host.frames("program-1", "dispose").empty());
}

TEST(OgrafController, InstanceCapRefuses) {
  Rig rig;
  rig.addSource();
  rig.ready("program-1");
  for (int i = 0; i < ograf::kOgrafMaxInstancesPerTarget; ++i)
    ASSERT_TRUE(rig.controller->load("program-1", "io.test.steps", Json(Json::Object{}), "", "og-" + std::to_string(i)).ok);
  const auto full = rig.controller->load("program-1", "io.test.steps", Json(Json::Object{}), "", "og-17");
  EXPECT_EQ(full.statusCode, 503);
  EXPECT_EQ(full.statusMessage, std::string("target program-1 is full (16)"));
  EXPECT_EQ(rig.controller->load("program-9", "io.test.steps", Json(Json::Object{}), "", "og-t").statusCode, 404);
  EXPECT_EQ(rig.controller->load("program-1", "io.test.none", Json(Json::Object{}), "", "og-u").statusCode, 404);
  EXPECT_EQ(rig.controller->load("program-1", "io.test.steps", Json(Json::Object{}), "", "og-0").statusCode, 409);
}

TEST(OgrafController, HostCrashRecoversOnAirInstanceAtItsStepWithoutEntrance) {
  Rig rig;
  const auto id = rig.onAir(2);
  rig.controller->onHostGeneration("program-1", 1);  // the first start: not a recovery
  EXPECT_EQ(rig.instanceNode(id).getString("state"), std::string("playing"));
  rig.host.sent.clear();
  rig.controller->onHostGeneration("program-1", 2);  // a respawn
  EXPECT_EQ(rig.instanceNode(id).getString("state"), std::string("recovering"));
  EXPECT_EQ(rig.instanceNode(id).getNumber("recoveries"), 1.0);
  rig.ready("program-1");
  const auto loads = rig.host.frames("program-1", "load");
  ASSERT_EQ(loads.size(), 1u);
  EXPECT_EQ(loads[0].get("data")->getString("name"), std::string("A"));
  EXPECT_TRUE(loads[0].get("hidden")->asBool());
  EXPECT_TRUE(rig.host.frames("program-1", "show").empty());
  rig.answerLast("program-1", "load", "", 200);
  const auto plays = rig.host.frames("program-1", "action", "playAction");
  ASSERT_EQ(plays.size(), 1u);
  EXPECT_EQ(plays[0].get("params")->getNumber("goto"), 2.0);
  EXPECT_TRUE(plays[0].get("params")->get("skipAnimation")->asBool());
  EXPECT_TRUE(rig.host.frames("program-1", "show").empty());
  rig.answerLast("program-1", "action", "playAction", 200, "", 2);
  EXPECT_EQ(rig.host.frames("program-1", "show").size(), 1u);
  EXPECT_EQ(rig.instanceNode(id).getString("state"), std::string("playing"));
  EXPECT_EQ(rig.instanceNode(id).getNumber("currentStep"), 2.0);
}

TEST(OgrafController, RecoveryFailureLeavesInstanceInErrorWithReason) {
  Rig rig;
  const auto id = rig.onAir(1);
  rig.controller->onHostGeneration("program-1", 1);
  rig.controller->onHostGeneration("program-1", 2);
  rig.ready("program-1");
  rig.answerLast("program-1", "load", "", 550, "fetch failed");
  const auto node = rig.instanceNode(id);
  EXPECT_EQ(node.getString("state"), std::string("error"));
  EXPECT_EQ(node.getString("error"), std::string("recovery failed: fetch failed"));
  EXPECT_TRUE(rig.host.frames("program-1", "show").size() == 1u);  // only the original show
}

TEST(OgrafController, HostGaveUpPutsItsInstancesInError) {
  Rig rig;
  const auto id = rig.onAir(0);
  rig.controller->onHostGaveUp("program-1", "renderer host gave up after 5 restarts");
  const auto node = rig.instanceNode(id);
  EXPECT_EQ(node.getString("state"), std::string("error"));
  EXPECT_EQ(node.getString("error"), std::string("renderer host gave up after 5 restarts"));
  EXPECT_EQ(rig.controller->play(id, std::nullopt, 1, false).statusCode, 503);
}

TEST(OgrafController, CanvasChangeRecoversInstancesAtTheirStep) {
  Rig rig;
  const auto id = rig.onAir(1);
  rig.controller->onHostGeneration("program-1", 1);
  rig.host.starts.clear();
  rig.controller->onCanvasSize(3840, 2160, 60.0);
  ASSERT_FALSE(rig.host.starts.empty());
  EXPECT_EQ(rig.host.starts[0], std::string("program-1 3840x2160"));
  rig.controller->onHostGeneration("program-1", 2);
  rig.ready("program-1");
  const auto loads = rig.host.frames("program-1", "load");
  ASSERT_FALSE(loads.empty());
  EXPECT_EQ(loads.back().get("renderCharacteristics")->get("resolution")->getNumber("width"), 3840.0);
  rig.answerLast("program-1", "load", "", 200);
  const auto plays = rig.host.frames("program-1", "action", "playAction");
  EXPECT_EQ(plays.back().get("params")->getNumber("goto"), 1.0);
  EXPECT_TRUE(plays.back().get("params")->get("skipAnimation")->asBool());
  EXPECT_EQ(rig.instanceNode(id).getNumber("recoveries"), 1.0);
  EXPECT_TRUE(rig.instanceNode(id).getString("error").empty());
}

TEST(OgrafController, HostLostMidActionIs500) {
  Rig rig;
  const auto id = rig.onAir(0);
  rig.controller->onHostGeneration("program-1", 1);
  rig.controller->update(id, Json(Json::Object{{"name", Json("C")}}), false);
  rig.controller->onHostGeneration("program-1", 2);
  const auto* outcome = rig.outcomeFor(id, "updateAction");
  ASSERT_TRUE(outcome != nullptr);
  EXPECT_EQ(outcome->statusCode, 500);
  EXPECT_EQ(outcome->statusMessage, std::string("renderer lost mid-action"));
}

#pragma once
// Template registry remove()/admit() try-lock the registry mutex and refuse
// with a busy reason while the package worker publishes (each pack it loads,
// each thumbnail it renders). The product keeps that contract because the
// shell retries (1.3.0 coordinator ruling 2026-12-02, see docs/BACKLOG.md). Tests that call remove/install once
// retry the same way the shell does (GraphicsTemplateInstall in
// GraphicsPlayoutService.cs): at most 3 tries, waiting 300 ms then 700 ms, and
// only on a busy refusal. Any other result returns at once.

#include "graphics/GraphicsInstances.h"
#include "graphics/GraphicsTemplateRegistry.h"
#include "rpc/Json.h"

#include <chrono>
#include <functional>
#include <string>
#include <thread>

namespace graphicsTest {

inline bool registryBusy(const std::string& reason) {
  return reason == "template-library-busy" || reason == "template-import-busy";
}

// attempt() makes one try; reasonOf(result) names its refusal ("" = accepted).
template <class Attempt, class ReasonOf>
auto retryRegistryBusy(Attempt attempt, ReasonOf reasonOf) {
  static constexpr std::chrono::milliseconds kWaits[] = {std::chrono::milliseconds(300), std::chrono::milliseconds(700)};
  auto result = attempt();
  for (const auto wait : kWaits) {
    if (!registryBusy(reasonOf(result))) break;
    std::this_thread::sleep_for(wait);
    result = attempt();
  }
  return result;
}

// GraphicsTemplateRegistry::remove, retried only on template-library-busy.
inline std::string removeRetryingBusy(corevideo::graphics::GraphicsTemplateRegistry& registry, const std::string& templateId, int templateVersion) {
  return retryRegistryBusy([&] { return registry.remove(templateId, templateVersion); }, [](const std::string& reason) { return reason; });
}

// One graphics-template-install / graphics-template-remove through GraphicsInstances.
// makeRequest() runs per try so each try carries a fresh requestId: a refused
// request id is remembered and replayed, so re-sending it would replay "busy".
inline bool applyRetryingBusy(corevideo::graphics::GraphicsInstances& state, const std::function<corevideo::rpc::Json()>& makeRequest) {
  return retryRegistryBusy([&] { return state.apply(makeRequest()); }, [&](bool accepted) {
    return accepted ? std::string() : state.snapshot().get("lastResult")->getString("reason");
  });
}

}  // namespace graphicsTest

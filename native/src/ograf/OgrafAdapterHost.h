#pragma once

// OGraf lane 2 Task 5: the production IOgrafTargetHost, over the browser host
// adapter's OGraf targets (modules/BrowserSourceHostAdapter.h).

#include "modules/BrowserSourceHostAdapter.h"
#include "ograf/OgrafController.h"

#include <filesystem>
#include <string>

namespace corevideo::ograf {

class OgrafAdapterHost final : public IOgrafTargetHost {
 public:
  OgrafAdapterHost(modules::BrowserSourceHostAdapter& adapter, std::filesystem::path cacheRoot)
      : adapter_(adapter), cacheRoot_(std::move(cacheRoot)) {}
  bool start(const std::string& targetId, int width, int height, std::string& error) override {
    const auto cache = cacheRoot_.u8string();
    return !adapter_.addOgrafTarget(targetId, width, height, std::string(cache.begin(), cache.end()), error).empty();
  }
  void stop(const std::string& targetId) override { adapter_.removeOgrafTarget(targetId); }
  bool send(const std::string& targetId, const std::string& json) override { return adapter_.sendOgraf(targetId, json); }

 private:
  modules::BrowserSourceHostAdapter& adapter_;
  std::filesystem::path cacheRoot_;
};

}  // namespace corevideo::ograf

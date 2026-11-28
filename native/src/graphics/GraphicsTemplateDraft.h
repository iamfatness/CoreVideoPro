#pragma once
#include "graphics/GraphicsTemplate.h"
#include <condition_variable>
#include <atomic>
#include <deque>
#include <mutex>
#include <thread>

namespace corevideo::graphics {
// One coalescing private authoring compiler. Scratch revisions never enter the
// immutable installed catalog. New asset bytes use the same verified package loader as installs.
class GraphicsTemplateDraft {
 public:
  // compileMs: wall time of this revision's hash check, parse, asset reuse and
  // layout on the compiler thread (Designer timing; diagnostics only).
  struct Publication { std::string key,error; std::shared_ptr<const GraphicsTemplate> definition; rpc::Json layout; double compileMs=0; };
  GraphicsTemplateDraft()=default;
  ~GraphicsTemplateDraft();
  bool submit(std::string manifest,const std::string& expectedHash,std::shared_ptr<const GraphicsTemplate> parent,std::string& key,rpc::Json fields = {},rpc::Json brand = {},std::string packageRoot = {}, bool* busy = nullptr);
  // The same compile for a document the core already holds parsed (a Designer
  // delta applied to its held base): `canonical` is document.stringify() and
  // `canonicalHash` its sha256 in hex, the compile's identity.
  bool submitDocument(rpc::Json document,std::string canonical,const std::string& canonicalHash,std::shared_ptr<const GraphicsTemplate> parent,std::string& key,rpc::Json fields = {},rpc::Json brand = {},std::string packageRoot = {}, bool* busy = nullptr);
  std::shared_ptr<const Publication> poll() const { return std::atomic_load(&publication_); }
 private:
  friend struct GraphicsTemplateDraftTestAccess;
  struct Request { std::string manifest,expectedHash,key,packageRoot; std::shared_ptr<const GraphicsTemplate> parent; rpc::Json fields,brand;
    std::shared_ptr<const rpc::Json> document; std::string canonical; };
  void run();
  std::mutex mutex_; std::condition_variable wake_; std::thread worker_;
  std::shared_ptr<const Request> pending_; std::string wanted_; bool stopping_=false;
  std::shared_ptr<const Publication> publication_;
};
// Returns a cached immutable resolved input once its exact private revision is
// validated. A pending/invalid revision never falls back to a different graphic.
std::shared_ptr<const GraphicsTemplateInput> resolveGraphicsTemplateInput(const std::shared_ptr<const GraphicsTemplateInput>&,std::string& reason);
}

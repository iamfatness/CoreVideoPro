#include "core/MediaCore.h"
#include "graphics/GraphicsPack.h"
#include "core/ComApartmentLifetime.h"
#include "core/BoundedAsyncLog.h"
#include "core/DeliveryTrace.h"
#include "core/MainRunLoopHost.h"
#include "modules/Interfaces.h"
#include "modules/VirtualCameraPublisher.h"
#include "rpc/JsonRpcServer.h"

#include "core/BuildPolicy.h"
#if defined(__APPLE__)
#include "modules/HelperSignature.h"
#include "modules/PosixExecutableLocator.h"
#endif

#include <cstring>
#include <iostream>

int main(int argc, char** argv) {
  // What this core was built as (shipped | developer, minimum macOS, version): answered before
  // anything else exists, then exit. The bundle and release scripts require "policy=shipped".
  if (argc == 2 && std::strcmp(argv[1], corevideo::core::kPrintPolicyArgument) == 0) {
    std::cout << corevideo::core::buildPolicyLine() << "\n";
    return 0;
  }

  // macOS virtual camera: this executable is also its own sink helper and
  // device probe (modules/VcamSinkHelper.h). Decided before anything else is
  // created; false on every other platform and for every ordinary launch.
  int processModeExit = 0;
  if (corevideo::modules::runVirtualCameraProcessMode(argc, argv, &processModeExit)) return processModeExit;
#if defined(__APPLE__)
  {
    // After the process-mode decision: a sink-helper/probe process never starts it. A shipped core verifies its helpers' signatures (HelperSignature.h); warm the cache on a
    // background thread now so the spawn-time check is a stat, not a verification.
    namespace px = corevideo::modules::posix_exec;
    const auto env = [](const char* name) { return px::acceptHelperEnvironmentPath(std::getenv(name)); };
    const auto ffmpegDir = env("COREVIDEO_FFMPEG_BIN_DIR");
    corevideo::modules::helper_signature::prewarm({
        // (not the engine: an app bundle is verified on every start, never cached)
        {env("COREVIDEO_PLUGIN_HOST_PATH"), "corevideo-plugin-host"},
        {env("COREVIDEO_CHILD_GUARD_PATH"), "corevideo-child-guard"},
        {ffmpegDir.empty() ? std::string() : ffmpegDir + "/ffmpeg", "ffmpeg"},
    });
  }
#endif
  corevideo::modules::enableVirtualCameraSinkHelper();
  // Declare before MediaCore: COM must outlive both its workers and resources.
  corevideo::core::ComApartmentLifetime com;
  if (!com.initialized()) {
    std::cerr << "Failed to initialize the native media COM apartment.\n";
    return 1;
  }
  // Allocate/start diagnostic delivery before creating any media workers.
  (void)corevideo::core::nativeLogStats();
  auto deliveryTrace = corevideo::core::startDeliveryTraceFromEnvironment();
  // The live server runs the audio/output worker, so it needs the encoder wrapped
  // in AsyncEncoderSink (non-blocking submit + drop-to-latest). Tests construct
  // MediaCore with createDefaultModules and keep the synchronous encoder.
  //
  // macOS: the stdin loop runs on a worker while the main thread services the
  // main run loop. CoreMediaIO applies camera arrivals there, so a camera
  // extension that (re)starts after launch is otherwise never seen
  // (CAMERA_EXTENSION_NOT_FOUND forever; core/MainRunLoopHost.h). Elsewhere the
  // body runs inline on this thread, unchanged.
  corevideo::core::runWithMainRunLoop([] {
    corevideo::core::MediaCore mediaCore(corevideo::modules::createLiveServerModules());
    // Built-in style packs (graphics styles slice 11): linted and published on
    // the template worker, never blocking startup.
    mediaCore.loadBuiltInGraphicsPacks(corevideo::graphics::graphicsPacksDirectory());
    corevideo::rpc::JsonRpcServer server(mediaCore);
    server.run(std::cin, std::cout);
    return 0;
  });
  // Capture finalization follows media teardown. A failed explicit export must
  // remain visible to the owned QA caller even if an older file looks complete.
  return deliveryTrace && !deliveryTrace->close() ? 1 : 0;
}

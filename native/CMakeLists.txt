cmake_minimum_required(VERSION 3.20)

# The minimum macOS of every binary this project builds (media core, plugin
# host, child guard, Zoom engine, tests): the one number in
# scripts/macos-min-version.sh, which scripts/tests/test-macos-min-version.sh
# pins this line to and scripts/check-macos-minos.sh reads back out of each
# built Mach-O. Without it the target defaults to the SDK (26.5 measured on the
# installed 1.0.0), so every native binary refused to load below the newest
# macOS while the app claimed an older one. It must be set before project().
# CMAKE_HOST_APPLE, not APPLE: CMake documents APPLE as set by project() (4.4
# happens to define it earlier; nothing here relies on that). A CACHE
# value, so a -DCMAKE_OSX_DEPLOYMENT_TARGET on the command line still wins.
# Windows and Linux hosts never enter this block.
if(CMAKE_HOST_APPLE)
  set(CMAKE_OSX_DEPLOYMENT_TARGET "14.2" CACHE STRING "Minimum macOS (scripts/macos-min-version.sh)")
endif()

project(CoreVideoNativeMediaCore LANGUAGES CXX)

if(WIN32)
  set(multicam_xsl "${CMAKE_CURRENT_SOURCE_DIR}/resources/iso-multicam.xsl")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${multicam_xsl}")
  file(READ "${multicam_xsl}" CVP_MULTICAM_XSL)
  configure_file(src/modules/RecordingMulticamTimeline.h.in generated/RecordingMulticamTimeline.h @ONLY)
endif()

# Keep the owner-supplied RGBA PNG byte-for-byte and embed it in the core.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/OH_New_Framer.png")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/assets/OH_New_Framer.png" WEBCAM_FRAMER_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," WEBCAM_FRAMER_BYTES "${WEBCAM_FRAMER_HEX}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/WebcamFramerAsset.h"
  "#pragma once\nstatic constexpr unsigned char webcamFramerPng[] = {${WEBCAM_FRAMER_BYTES}};\n")

# OGraf lane 2: the vendored OGraf v1 JSON Schemas (third_party/ograf), embedded
# for src/ograf/OgrafSchema.cpp.
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/CoreVideoEmbed.cmake")
file(GLOB_RECURSE COREVIDEO_OGRAF_SCHEMA_FILES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/ograf/v1/json-schemas/*.json")
cvp_embed_files(OUT "${CMAKE_CURRENT_BINARY_DIR}/generated/OgrafSchemaFiles.generated.h"
  NAMESPACE corevideo::ograf::generated_schema ARRAY kOgrafSchemaFiles
  BASE "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/ograf/v1/json-schemas"
  FILES ${COREVIDEO_OGRAF_SCHEMA_FILES})

set(VOLT_LOGO "${CMAKE_CURRENT_SOURCE_DIR}/../native-shell/CoreVideoPro.WinUI/Assets/StoreLogo.png")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${VOLT_LOGO}")
file(READ "${VOLT_LOGO}" VOLT_LOGO_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," VOLT_LOGO_BYTES "${VOLT_LOGO_HEX}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/VoltLogoAsset.h"
  "#pragma once\nstatic constexpr unsigned char voltLogoPng[] = {${VOLT_LOGO_BYTES}};\n")

if(WIN32)
  add_library(corevideo-monitor-presenter SHARED monitor-presenter/MonitorPresenter.cpp)
  target_compile_features(corevideo-monitor-presenter PRIVATE cxx_std_20)
  target_compile_definitions(corevideo-monitor-presenter PRIVATE COREVIDEO_MONITOR_EXPORTS=1 WINVER=0x0A00 _WIN32_WINNT=0x0A00)
  target_link_libraries(corevideo-monitor-presenter PRIVATE d3d11 dxgi ole32)
  set_target_properties(corevideo-monitor-presenter PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_BINARY_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO ${CMAKE_BINARY_DIR})
  add_executable(corevideo-vcam-publication-qa EXCLUDE_FROM_ALL ../tools/camera-publication-qa.cpp)
  target_compile_features(corevideo-vcam-publication-qa PRIVATE cxx_std_20)
  target_compile_definitions(corevideo-vcam-publication-qa PRIVATE
    COREVIDEO_VCAM_ISOLATED_PUBLICATION_QA=1 WINVER=0x0A00 _WIN32_WINNT=0x0A00)
  target_include_directories(corevideo-vcam-publication-qa PRIVATE src)
  target_link_libraries(corevideo-vcam-publication-qa PRIVATE mfplat mf mfsensorgroup ole32)
  set_target_properties(corevideo-vcam-publication-qa PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR})
  add_executable(corevideo-vcam-receiver ../tools/virtualcam-receiver.cpp)
  target_compile_features(corevideo-vcam-receiver PRIVATE cxx_std_20)
  target_include_directories(corevideo-vcam-receiver PRIVATE src)
  target_link_libraries(corevideo-vcam-receiver PRIVATE mfplat mfreadwrite mfuuid mf ole32 avrt)
  set_target_properties(corevideo-vcam-receiver PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR})
  add_executable(corevideo-shared-camera-receiver EXCLUDE_FROM_ALL ../tools/shared-camera-receiver.cpp)
  target_compile_features(corevideo-shared-camera-receiver PRIVATE cxx_std_20)
  target_include_directories(corevideo-shared-camera-receiver PRIVATE src)
  target_link_libraries(corevideo-shared-camera-receiver PRIVATE windowsapp ole32)
  set_target_properties(corevideo-shared-camera-receiver PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR})
  # #652: independent endpoint loopback timestamps for the live A/V clap rig.
  add_executable(corevideo-loopback-rec ../tools/audio/loopback-rec.cpp)
  target_link_libraries(corevideo-loopback-rec PRIVATE ole32 uuid)
  set_target_properties(corevideo-loopback-rec PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
    RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR})
endif()

# A single-config generator (Ninja/Makefiles) with no CMAKE_BUILD_TYPE compiles
# at -O0. This is a REAL-TIME media core: unoptimized, a 10x1080p show ran the
# render tick at 27ms/25fps instead of 3.9ms/57fps, because things like
# destroying a 3MB frame buffer degrade to a per-byte loop. Every macOS configure
# site (scripts/run-mac-shell.sh, CI) omitted the flag, so the whole port was
# measured and shipped unoptimized. Default it here so no caller can forget;
# an explicit -DCMAKE_BUILD_TYPE=Debug still wins.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type (default: Release)" FORCE)
  message(STATUS "CMAKE_BUILD_TYPE not set â€” defaulting to Release (-O3).")
endif()

option(COREVIDEO_STUB "Build portable stub media-core modules" ON)
# The shipped (signed, released) macOS core. Set ONLY by scripts/release-macos.sh. Under it a core runs
# helpers only from its own bundle and loads libndi only from a root-locked install
# (src/modules/ShippedBuildPolicy.h). OFF: developer, CI and Windows builds are unchanged.
option(COREVIDEO_SHIPPED_BUILD "Shipped macOS core: trust only bundle helpers and root-locked libraries" OFF)
if(COREVIDEO_SHIPPED_BUILD)
  add_compile_definitions(COREVIDEO_SHIPPED_BUILD=1)
endif()
# The product version the core reports (core/BuildPolicy.h): package.json unless the release passes its own.
if(NOT COREVIDEO_PRODUCT_VERSION)
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../package.json" COREVIDEO_PACKAGE_JSON)
  string(JSON COREVIDEO_PRODUCT_VERSION GET "${COREVIDEO_PACKAGE_JSON}" version)
endif()
add_compile_definitions(COREVIDEO_PRODUCT_VERSION="${COREVIDEO_PRODUCT_VERSION}")
option(COREVIDEO_ENABLE_DEV_ADAPTERS "Build SDK/GPU/hardware adapters that require a dev machine" OFF)
option(COREVIDEO_WITH_ZOOM "Build the Zoom Meeting SDK capture adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS and a local Windows SDK root." OFF)
option(COREVIDEO_WITH_D3D11 "Build the Windows D3D11 GPU compositor adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_METAL "Build the macOS Metal GPU compositor adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_AVF_ENCODER "Build the macOS AVFoundation/VideoToolbox recording encoder. Requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_AVF_MEDIA_DECODER "Build the macOS AVFoundation media clip decoder. Requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_COREAUDIO "Build the macOS CoreAudio monitor-output and capture-audio adapters. Requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_AVF_CAPTURE "Build the macOS AVFoundation camera capture adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_SCK "Build the macOS ScreenCaptureKit screen/window capture adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_MF_ENCODER "Build the Windows Media Foundation hardware encoder adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_WASAPI_MONITOR "Build the Windows WASAPI audio monitor output adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_WASAPI_CAPTURE "Build the Windows WASAPI audio capture adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_RTMP_OUTPUT "Build the RTMP output sender adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS and a libavformat runtime on the dev machine." OFF)
option(COREVIDEO_WITH_SRT_OUTPUT "Build the SRT output sender adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS and Haivision libsrt on the dev machine." OFF)
option(COREVIDEO_WITH_NDI_OUTPUT "Build the NDI output sender adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS and a libNDI runtime on the dev machine (runtime-probed)." OFF)
option(COREVIDEO_WITH_NDI_INGEST "Build the Windows NDI receive capture adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS and a runtime-probed libNDI." OFF)
option(COREVIDEO_WITH_SRT_INGEST "Build the SRT ingest capture adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS and staged FFmpeg with SRT support." OFF)
option(COREVIDEO_WITH_RTMP_INGEST "Build the RTMP listener capture adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS and staged FFmpeg." OFF)
option(COREVIDEO_WITH_DECKLINK "Build the Blackmagic DeckLink capture-device adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS and a dev-machine runtime." OFF)
option(COREVIDEO_WITH_AJA "Build the AJA NTV2 capture-device adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS and a dev-machine runtime." OFF)
option(COREVIDEO_WITH_UVC "Build the native UVC (Media Foundation) capture-device adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_WGC "Build the Windows.Graphics.Capture screen-capture adapter. Requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_VIRTUALCAM "Build the Windows 11 Media Foundation virtual-camera publisher. Requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_MAC_VIRTUALCAM "Build the macOS CoreMediaIO virtual-camera backend (feeds the CoreVideo Pro Camera extension's sink stream). Apple only; requires COREVIDEO_ENABLE_DEV_ADAPTERS." OFF)
option(COREVIDEO_WITH_WEBRTC "Build the WHIP/WebRTC remote video publisher (pinned Mbed TLS + libdatachannel + libopus sources, fetched with SHA-256). OFF builds an honest stub that refuses with webrtc-unavailable." OFF)
option(COREVIDEO_WITH_BROWSER_HOST "Build corevideo-browser-host.exe (browser-source host, docs/capture-sources-spec.md Phase BR). Windows x64: CEF off-screen with a Program-clocked frame ring and the Chromium sandbox (pinned CEF via native/cmake/CoreVideoCef.cmake, fetched with SHA-256; runtime and bootstrap staged beside the host DLL). macOS: WKWebView." OFF)
option(COREVIDEO_BUILD_ZOOM_ENGINE "Build the vendored standalone Zoom capture engine helper. Requires COREVIDEO_ENABLE_DEV_ADAPTERS and a local Zoom Meeting SDK." OFF)
set(COREVIDEO_ZOOM_SDK_ROOT "" CACHE PATH "Root of the extracted Zoom Windows Meeting SDK architecture folder, for example zoom-sdk-windows-7.0.5.39292/x64")
set(ZOOM_SDK_DIR "" CACHE PATH "Path to the vendored Zoom capture engine SDK root (contains include/ or h/, plus lib/)")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})
foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${config} ${CMAKE_BINARY_DIR})
endforeach()

# Emit debug symbols (PDBs) even in Release so production crash dumps are
# diagnosable. Without this a shipping core has NO symbols and a dump reads only as
# raw module+offset (exactly what bit the 2026-07-10 startup crash). /Zi generates the
# PDB, /DEBUG keeps it, and /OPT:REF + /OPT:ICF claw back the code-size/perf cost that
# /DEBUG otherwise disables, so the binary stays as lean as a plain Release. Directory
# scope => applies to every target defined below (core, exe, virtualcam, zoom-engine).
if(MSVC)
  add_compile_options($<$<CONFIG:Release>:/Zi>)
  add_link_options($<$<CONFIG:Release>:/DEBUG>)
  add_link_options($<$<CONFIG:Release>:/OPT:REF>)
  add_link_options($<$<CONFIG:Release>:/OPT:ICF>)
endif()

add_library(corevideo_native
  src/core/BoundedAsyncLog.cpp
  src/core/DeliveryTrace.cpp
  src/core/ProgramBufferSchedule.cpp
  src/core/LockHoldGuardrail.cpp
  src/graphics/GraphicsInstances.cpp
  src/graphics/GraphicsInstancesSceneTies.cpp
  src/graphics/GraphicsInstancesTileNames.cpp
  src/graphics/GraphicsInstanceThumbnails.cpp
  src/graphics/GraphicsTemplate.cpp
  src/graphics/GraphicsTemplateRegistry.cpp
  src/graphics/GraphicsPack.cpp
  src/graphics/GraphicsFontsDirectWrite.cpp
  src/graphics/GraphicsAssets.cpp
  src/graphics/GraphicsCuratedTemplates.cpp
  src/graphics/GraphicsTemplateDraft.cpp
  src/graphics/GraphicsMotion.cpp
  src/graphics/GraphicsMotionStyle.cpp
  src/graphics/GraphicsThumbnail.cpp
  src/graphics/GraphicsAutomation.cpp
  src/graphics/GraphicsClock.cpp
  src/core/MediaCore.cpp
  src/core/GuardedLayoutTake.cpp
  src/core/MediaCoreMonitors.cpp
  src/core/CoreStateCapture.cpp
  src/core/ComApartmentLifetime.cpp
  src/core/SourceRegistry.cpp
  src/core/SourceBus.cpp
  src/core/SourceVideoIngress.cpp
  src/modules/AsyncEncoderSink.cpp
  src/modules/RecordingQueuePolicy.cpp
  src/modules/AsyncOutputSender.cpp
  src/modules/AsyncAudioMonitorOutput.cpp
  src/modules/OutputDestinationSupervisor.cpp
  src/modules/BrowserSourceHostAdapter.cpp
  src/ograf/OgrafSchema.cpp
  src/ograf/OgrafCatalog.cpp
  src/ograf/OgrafController.cpp
  src/ograf/OgrafCorePipe.cpp
  src/ograf/OgrafMediaTranscode.cpp
  src/compositor/CompositorOverlayRaster.cpp
  src/compositor/OutputWatermark.cpp
  src/modules/IsoOutputWatermark.cpp
  src/compositor/D3D11BackdropBlur.cpp
  src/modules/D3D11CompositorAdapter.cpp
  src/modules/D3DSharedTextureImport.cpp
  src/modules/BrowserFrameRingReader.cpp
  src/modules/AsyncMftLifecycle.cpp
  src/modules/EncoderCapacityProbe.cpp
  src/modules/MediaFoundationGpuVideoEncoder.cpp
  src/modules/SharedGpuVideoEncoder.cpp
  src/modules/MultiviewSrtOutput.cpp
  src/modules/MultiviewEncodeHub.cpp
  src/modules/WhipPublisher.cpp
  src/modules/RemoteAudioTap.cpp
  src/modules/WhipHttpClient.cpp
  src/modules/HardwareCaptureDeviceAdapters.cpp
  src/modules/MediaFoundationEncoderAdapter.cpp
  src/modules/MediaClipDecoder.cpp
  src/modules/Mp4EditList.cpp
  src/modules/MediaAudioProxyCache.cpp
  src/modules/MediaFoundationMediaFrameSourceAdapter.cpp
  src/modules/MediaGpuVideoFrames.cpp
  src/modules/NdiOutputSenderAdapter.cpp
  src/modules/NdiReceiveCaptureAdapter.cpp
  src/modules/OverlayTileRaster.cpp
  src/modules/ProgramAacEncoder.cpp
  src/modules/ProgramFramePreview.cpp
  src/modules/RealZoomCaptureSource.cpp
  src/modules/RtmpOutputSenderAdapter.cpp
  src/modules/SrtIngestCaptureAdapter.cpp
  src/modules/SrtOutputSenderAdapter.cpp
  src/modules/StillMediaFrameCache.cpp
  src/modules/StubRecordingEncoder.cpp
  src/modules/ModuleComposition.cpp
  src/modules/StubModules.cpp
  src/modules/UvcCaptureDeviceAdapter.cpp
  src/modules/WgcScreenCaptureAdapter.cpp
  src/modules/VirtualCameraPublisher.cpp
  src/modules/AsyncVirtualCameraPublisher.cpp
  src/modules/SinkVirtualCameraPublisher.cpp
  src/modules/HelperVirtualCameraPublisher.cpp
  src/modules/GpuWebcamFramer.cpp
  src/modules/UvcCaptureSupport.cpp
  src/modules/WasapiAudioCaptureSourceAdapter.cpp
  src/modules/CoreAudioCaptureSourceAdapter.cpp
  src/modules/CoreAudioMonitorOutputAdapter.cpp
  src/modules/WasapiMonitorOutputAdapter.cpp
  src/modules/AudioReturnDeviceOutput.cpp
  src/modules/WasapiReturnEndpoint.cpp
  src/modules/WinUiCaptureDeviceAdapter.cpp
  src/modules/ShmCapturePreparation.cpp
  src/modules/CpuSourcePreparation.cpp
  src/modules/ZoomEngineClient.cpp
  src/modules/ZoomCommsRelay.cpp
  src/modules/ZoomEngineProcess.cpp
  src/modules/HelperSignature.cpp
  src/modules/ZoomEngineRuntime.cpp
  src/modules/ZoomFeedController.cpp
  src/modules/ZoomFeedOutbound.cpp
  src/modules/ZoomEngineState.cpp
  src/modules/ZoomMeetingSdkAdapter.cpp
  src/rpc/Json.cpp
  src/rpc/JsonRpcServer.cpp
  src/zoom/I420Convert.cpp
  src/zoom/ShmFrameReader.cpp
)

# The Metal compositor is ObjC++ and only compiles on Apple toolchains; other
# platforms link the null factory in StubModules.cpp. The file itself is gated
# (COREVIDEO_WITH_METAL) so the plain stub build compiles it to the null
# factory too.
if(APPLE)
  target_sources(corevideo_native PRIVATE
    src/compositor/MetalCompositorAdapter.mm
    src/compositor/MetalBackdropBlur.mm
    src/compositor/CoreTextOverlayRaster.mm
    src/compositor/MetalPixelBufferTextures.mm
    src/compositor/MetalGradePreview.mm
    src/compositor/MetalProgramBuffer.mm
    src/modules/AVFoundationEncoderAdapter.mm
    src/modules/AVFoundationMediaDecoderAdapter.mm
    src/modules/AvfCaptureDeviceAdapter.mm
    src/modules/SckScreenCaptureAdapter.mm)
  set_source_files_properties(
    src/compositor/MetalCompositorAdapter.mm
    src/compositor/MetalBackdropBlur.mm
    src/compositor/CoreTextOverlayRaster.mm
    src/compositor/MetalPixelBufferTextures.mm
    src/compositor/MetalGradePreview.mm
    src/compositor/MetalProgramBuffer.mm
    src/modules/AVFoundationEncoderAdapter.mm
    src/modules/AVFoundationMediaDecoderAdapter.mm
    src/modules/AvfCaptureDeviceAdapter.mm
    src/modules/SckScreenCaptureAdapter.mm
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  # Core Text font resolution + measurement for native graphics (plain C++).
  target_sources(corevideo_native PRIVATE src/graphics/GraphicsTextCoreText.cpp)
  # Program-buffer delivery waiter: time-constraint policy + mach_wait_until (plain C++).
  target_sources(corevideo_native PRIVATE src/core/MachDeliveryWaiter.cpp)
  # Bundled graphics fonts (Selawik for Segoe UI; native/resources/graphics-fonts/
  # SOURCE.md) ride beside every macOS build's executables in GraphicsFonts/,
  # exactly where the .app keeps them beside the core
  # (Contents/Resources/GraphicsFonts, scripts/make-macos-shell-bundle.sh).
  file(GLOB COREVIDEO_GRAPHICS_FONT_FILES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/graphics-fonts/*.ttf"
    "${CMAKE_CURRENT_SOURCE_DIR}/resources/graphics-fonts/OFL.txt")
  file(COPY ${COREVIDEO_GRAPHICS_FONT_FILES} DESTINATION "${CMAKE_BINARY_DIR}/GraphicsFonts")
  # StillMediaFrameCache decodes stills via ImageIO on Apple (WIC analogue);
  # it compiles on every config, so the frameworks link unconditionally here.
  target_link_libraries(corevideo_native PUBLIC
    "-framework ImageIO" "-framework CoreGraphics" "-framework CoreFoundation"
    "-framework CoreText")
endif()

target_include_directories(corevideo_native PUBLIC src)

# MediaCore.cpp is the core's largest translation unit; with the fast meters
# (#1475) its template instantiations pass MSVC's default 2^16 COFF section
# limit (C1128). /bigobj raises the limit for that one file only.
if(MSVC)
  set_source_files_properties(src/core/MediaCore.cpp PROPERTIES COMPILE_OPTIONS "/bigobj")
endif()

# Built-in graphics style packs (graphics styles 6.2, docs/reference/graphics-packs.md)
# ride beside every build's executables in packs/, where the core looks for them
# (GraphicsPack.cpp graphicsPacksDirectory) and where the Windows install and the
# .app keep them. Copied at configure; CONFIGURE_DEPENDS re-runs it on a change.
file(GLOB_RECURSE COREVIDEO_GRAPHICS_PACK_FILES CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/resources/graphics-packs/*")
if(COREVIDEO_GRAPHICS_PACK_FILES)
  file(REMOVE_RECURSE "${CMAKE_BINARY_DIR}/packs")
  file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/resources/graphics-packs/" DESTINATION "${CMAKE_BINARY_DIR}/packs")
endif()
# Phase 4 O5: ProgramAacEncoder.cpp (built in every configuration) uses
# AudioToolbox on Apple for the shared stream AAC.
if(APPLE)
  target_link_libraries(corevideo_native PUBLIC "-framework AudioToolbox" "-framework CoreFoundation")
  # HelperSignature.cpp: a shipped core verifies each helper's code signature (Security.framework).
  target_link_libraries(corevideo_native PUBLIC "-framework Security")
endif()
target_include_directories(corevideo_native PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
# The snapshot's browserSources[].engine names the pinned CEF ("cef <version>",
# OGraf lane 1 Task 6). Read from the one pin line in cmake/CoreVideoCef.cmake
# (CI reads the same line) without fetching CEF, so the core needs no CEF build.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CoreVideoCef.cmake" _cvp_cef_pin_line
  REGEX "^set[(]COREVIDEO_CEF_VERSION \"[^\"]+\"[)]")
string(REGEX REPLACE "^set[(]COREVIDEO_CEF_VERSION \"([^\"]+)\"[)].*" "\\1" _cvp_cef_pin "${_cvp_cef_pin_line}")
if(NOT _cvp_cef_pin OR _cvp_cef_pin STREQUAL _cvp_cef_pin_line)
  message(FATAL_ERROR "Could not read the CEF pin from cmake/CoreVideoCef.cmake")
endif()
target_compile_definitions(corevideo_native PRIVATE COREVIDEO_CEF_VERSION_STRING="${_cvp_cef_pin}")
unset(_cvp_cef_pin_line)
unset(_cvp_cef_pin)
target_include_directories(corevideo_native PRIVATE zoom-engine/shared)
target_include_directories(corevideo_native PUBLIC plugin-host)
target_compile_definitions(corevideo_native
  PUBLIC
    COREVIDEO_STUB=$<BOOL:${COREVIDEO_STUB}>
    COREVIDEO_WITH_ZOOM=$<BOOL:${COREVIDEO_WITH_ZOOM}>
    COREVIDEO_WITH_D3D11=$<BOOL:${COREVIDEO_WITH_D3D11}>
    COREVIDEO_WITH_METAL=$<BOOL:${COREVIDEO_WITH_METAL}>
    COREVIDEO_WITH_AVF_ENCODER=$<BOOL:${COREVIDEO_WITH_AVF_ENCODER}>
    COREVIDEO_WITH_AVF_MEDIA_DECODER=$<BOOL:${COREVIDEO_WITH_AVF_MEDIA_DECODER}>
    COREVIDEO_WITH_COREAUDIO=$<BOOL:${COREVIDEO_WITH_COREAUDIO}>
    COREVIDEO_WITH_AVF_CAPTURE=$<BOOL:${COREVIDEO_WITH_AVF_CAPTURE}>
    COREVIDEO_WITH_SCK=$<BOOL:${COREVIDEO_WITH_SCK}>
    COREVIDEO_WITH_MF_ENCODER=$<BOOL:${COREVIDEO_WITH_MF_ENCODER}>
    COREVIDEO_WITH_WASAPI_MONITOR=$<BOOL:${COREVIDEO_WITH_WASAPI_MONITOR}>
    COREVIDEO_WITH_WASAPI_CAPTURE=$<BOOL:${COREVIDEO_WITH_WASAPI_CAPTURE}>
    COREVIDEO_WITH_RTMP_OUTPUT=$<BOOL:${COREVIDEO_WITH_RTMP_OUTPUT}>
    COREVIDEO_WITH_SRT_OUTPUT=$<BOOL:${COREVIDEO_WITH_SRT_OUTPUT}>
    COREVIDEO_WITH_NDI_OUTPUT=$<BOOL:${COREVIDEO_WITH_NDI_OUTPUT}>
    COREVIDEO_WITH_NDI_INGEST=$<BOOL:${COREVIDEO_WITH_NDI_INGEST}>
    COREVIDEO_WITH_SRT_INGEST=$<BOOL:${COREVIDEO_WITH_SRT_INGEST}>
    COREVIDEO_WITH_RTMP_INGEST=$<BOOL:${COREVIDEO_WITH_RTMP_INGEST}>
    COREVIDEO_WITH_DECKLINK=$<BOOL:${COREVIDEO_WITH_DECKLINK}>
    COREVIDEO_WITH_AJA=$<BOOL:${COREVIDEO_WITH_AJA}>
    COREVIDEO_WITH_UVC=$<BOOL:${COREVIDEO_WITH_UVC}>
    COREVIDEO_WITH_WGC=$<BOOL:${COREVIDEO_WITH_WGC}>
    COREVIDEO_WITH_VIRTUALCAM=$<BOOL:${COREVIDEO_WITH_VIRTUALCAM}>
    COREVIDEO_WITH_MAC_VIRTUALCAM=$<BOOL:${COREVIDEO_WITH_MAC_VIRTUALCAM}>
)

if(COREVIDEO_ENABLE_DEV_ADAPTERS)
  target_sources(corevideo_native PRIVATE src/modules/PlatformAdapters.cpp)
  target_compile_definitions(corevideo_native PUBLIC COREVIDEO_ENABLE_DEV_ADAPTERS=1)
endif()

if(COREVIDEO_WITH_D3D11)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_D3D11 requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT WIN32)
    message(FATAL_ERROR "COREVIDEO_WITH_D3D11 currently supports the Windows D3D11 adapter only.")
  endif()

  # d2d1/dwrite raster real overlay text into a GPU texture; windowscodecs (WIC)
  # decodes overlay images; ole32 provides CoInitializeEx for the WIC factory.
  target_link_libraries(corevideo_native PUBLIC d3d11 dxgi d3dcompiler d2d1 dwrite windowscodecs ole32)

  # Fixed webcam shader: compile once at build time, preserving the runtime
  # shader's cs_5_0/O3 settings. Cold HLSL compilation must not delay camera
  # framing every time its isolated preparation worker starts.
  get_filename_component(corevideo_sdk_tools "${CMAKE_RC_COMPILER}" DIRECTORY)
  # A CXX-only VS configure can run without RC or a developer-shell SDK env.
  # Resolve an installed SDK tool explicitly on clean hosted Windows runners.
  file(GLOB corevideo_sdk_fxc_candidates
    "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/*/x64/fxc.exe"
    "$ENV{ProgramFiles}/Windows Kits/10/bin/*/x64/fxc.exe")
  list(SORT corevideo_sdk_fxc_candidates COMPARE NATURAL ORDER DESCENDING)
  set(corevideo_sdk_fxc_paths "${corevideo_sdk_tools}")
  foreach(corevideo_fxc_candidate IN LISTS corevideo_sdk_fxc_candidates)
    get_filename_component(corevideo_fxc_directory "${corevideo_fxc_candidate}" DIRECTORY)
    list(APPEND corevideo_sdk_fxc_paths "${corevideo_fxc_directory}")
  endforeach()
  find_program(COREVIDEO_FXC NAMES fxc.exe HINTS
    ${corevideo_sdk_fxc_paths}
    "$ENV{WindowsSdkVerBinPath}/x64"
    "$ENV{WindowsSdkDir}/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64"
    REQUIRED)
  set(webcam_shader_header "${CMAKE_CURRENT_BINARY_DIR}/generated/WebcamFramerShader.h")
  add_custom_command(OUTPUT "${webcam_shader_header}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated"
    COMMAND "${COREVIDEO_FXC}" /nologo /T cs_5_0 /E main /O3
      /Vn webcamFramerShaderBytecode /Fh "${webcam_shader_header}"
      "${CMAKE_CURRENT_SOURCE_DIR}/shaders/WebcamFramer.hlsl"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/WebcamFramer.hlsl"
    COMMENT "Compile the fixed webcam framer shader"
    VERBATIM)
  target_sources(corevideo_native PRIVATE "${webcam_shader_header}")
endif()

if(COREVIDEO_WITH_METAL)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_METAL requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT APPLE)
    message(FATAL_ERROR "COREVIDEO_WITH_METAL supports the macOS Metal adapter only.")
  endif()
  target_link_libraries(corevideo_native PUBLIC
    "-framework Metal" "-framework Foundation" "-framework IOSurface" "-framework CoreVideo")
endif()

if(COREVIDEO_WITH_AVF_ENCODER)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_AVF_ENCODER requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT APPLE)
    message(FATAL_ERROR "COREVIDEO_WITH_AVF_ENCODER supports the macOS adapter only.")
  endif()
  # Accelerate: vImage scales a Program frame whose size differs from the
  # writer's (scale, never crop — O2).
  target_link_libraries(corevideo_native PUBLIC
    "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo" "-framework Accelerate")
endif()

if(COREVIDEO_WITH_AVF_MEDIA_DECODER)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_AVF_MEDIA_DECODER requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT APPLE)
    message(FATAL_ERROR "COREVIDEO_WITH_AVF_MEDIA_DECODER supports the macOS adapter only.")
  endif()
  target_link_libraries(corevideo_native PUBLIC
    "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo" "-framework VideoToolbox"
    "-framework CoreImage")
endif()

if(COREVIDEO_WITH_COREAUDIO)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_COREAUDIO requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT APPLE)
    message(FATAL_ERROR "COREVIDEO_WITH_COREAUDIO supports the macOS adapters only.")
  endif()
  target_link_libraries(corevideo_native PUBLIC
    "-framework CoreAudio" "-framework AudioUnit" "-framework AudioToolbox" "-framework CoreFoundation")
endif()

if(COREVIDEO_WITH_AVF_CAPTURE)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_AVF_CAPTURE requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT APPLE)
    message(FATAL_ERROR "COREVIDEO_WITH_AVF_CAPTURE supports the macOS adapter only.")
  endif()
  target_link_libraries(corevideo_native PUBLIC
    "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo")
endif()

if(COREVIDEO_WITH_SCK)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_SCK requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT APPLE)
    message(FATAL_ERROR "COREVIDEO_WITH_SCK supports the macOS adapter only.")
  endif()
  target_link_libraries(corevideo_native PUBLIC
    "-framework ScreenCaptureKit" "-framework CoreMedia" "-framework CoreVideo")
endif()

# winmm provides timeBeginPeriod() â€” raise the system timer resolution to 1ms so the
# render loop's sub-frame sleep is accurate (default ~15.6ms granularity caps fps ~40).
# windowscodecs + ole32 back the still-media WIC decoder (StillMediaFrameCache.cpp),
# which is _WIN32-gated rather than option-gated so stills work in every Windows build.
if(WIN32)
  # The RPC audio worker uses MMCSS even in the stub configuration.
  # ProgramAacEncoder is compiled in the Windows stub too, where its focused
  # native test exercises the real OS AAC MFT without enabling media adapters.
  # mfreadwrite backs MfVideoColourTagsTest (sink writer + source reader round trip, #1452).
  target_link_libraries(corevideo_native PUBLIC winmm windowscodecs ole32 avrt mfplat mf mfreadwrite mfuuid wmcodecdspuuid)
endif()

if(COREVIDEO_WITH_MF_ENCODER)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_MF_ENCODER requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT WIN32)
    message(FATAL_ERROR "COREVIDEO_WITH_MF_ENCODER currently supports the Windows Media Foundation adapter only.")
  endif()

  # ISO conformance uses a D3D11 compute filter even without the compositor.
  target_link_libraries(corevideo_native PUBLIC mfplat mf mfreadwrite mfuuid wmcodecdspuuid ole32 windowsapp windowscodecs dxgi d3d11 d3dcompiler)
endif()

if(COREVIDEO_WITH_UVC)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_UVC requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT WIN32)
    message(FATAL_ERROR "COREVIDEO_WITH_UVC currently supports the Windows Media Foundation adapter only.")
  endif()

  # mf provides MFEnumDeviceSources/MFCreateDeviceSource; mfreadwrite the source
  # reader; mfplat/mfuuid the core MF runtime + GUIDs; ole32 COM init.
  target_link_libraries(corevideo_native PUBLIC mfplat mf mfreadwrite mfuuid wmcodecdspuuid ole32)
endif()

# macOS virtual camera (roadmap M9.2, docs/virtual-camera-macos-spec.md). The
# portable publisher (SinkVirtualCameraPublisher.cpp) builds everywhere; only the
# CoreMediaIO transport is Apple-gated here. Non-Apple configures refuse it.
if(COREVIDEO_WITH_MAC_VIRTUALCAM)
  if(NOT APPLE)
    message(FATAL_ERROR "COREVIDEO_WITH_MAC_VIRTUALCAM supports macOS only.")
  endif()
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_MAC_VIRTUALCAM requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  target_sources(corevideo_native PRIVATE src/modules/CmioVirtualCameraSink.mm src/modules/VcamSinkHelper.cpp)
  set_source_files_properties(src/modules/CmioVirtualCameraSink.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(corevideo_native PUBLIC
    "-framework CoreMediaIO" "-framework CoreMedia" "-framework CoreVideo" "-framework IOSurface")
  # OH Framer on macOS (Task 9): a Metal port of shaders/WebcamFramer.hlsl,
  # compiled at runtime from shaders/WebcamFramer.metal embedded as a string.
  # GpuWebcamFramer.cpp stays in the list and compiles to nothing here.
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/WebcamFramer.metal")
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/shaders/WebcamFramer.metal" WEBCAM_FRAMER_MSL)
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/WebcamFramerMetalSource.h"
    "#pragma once\ninline constexpr char kWebcamFramerMetalSource[] = R\"MSL(${WEBCAM_FRAMER_MSL})MSL\";\n")
  target_sources(corevideo_native PRIVATE
    src/modules/GpuWebcamFramerMetal.mm src/modules/WebcamFramerAppleDecode.mm)
  set_source_files_properties(src/modules/GpuWebcamFramerMetal.mm src/modules/WebcamFramerAppleDecode.mm
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(corevideo_native PUBLIC "-framework Metal" "-framework Foundation")
endif()

if(COREVIDEO_WITH_VIRTUALCAM)
  if(NOT WIN32)
    message(FATAL_ERROR "COREVIDEO_WITH_VIRTUALCAM supports Windows only.")
  endif()
  # MFCreateVirtualCamera + MF runtime.
  target_link_libraries(corevideo_native PUBLIC mfplat mf mfsensorgroup ole32)

  # V2b: the user-mode COM DLL the Frame Server loads (IMFMediaSource over the
  # shared-memory slot). No kernel driver, no signing. Registered via regsvr32.
  add_library(corevideo-virtualcam SHARED
      virtualcam-dll/dllmain.cpp
      virtualcam-dll/Guids.cpp
      virtualcam-dll/MediaSource.cpp
      virtualcam-dll/MediaStream.cpp)
  target_compile_features(corevideo-virtualcam PRIVATE cxx_std_17)
  # Win11 target: unlock the MF Frame Server camera attributes
  # (MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES etc. are gated on NTDDI >= RS2).
  target_compile_definitions(corevideo-virtualcam PRIVATE
      WINVER=0x0A00 _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A00000C)
  target_include_directories(corevideo-virtualcam PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/src
      ${CMAKE_CURRENT_SOURCE_DIR}/virtualcam-dll)
  target_link_libraries(corevideo-virtualcam PRIVATE
      mfplat mf mfuuid mfsensorgroup ole32 oleaut32 ksuser strmiids uuid)
  set_target_properties(corevideo-virtualcam PROPERTIES
      LINK_FLAGS "/DEF:\"${CMAKE_CURRENT_SOURCE_DIR}/virtualcam-dll/exports.def\"")
  # Explicit diagnostic identity retained for comparison with older builds.
  # Production now also recovers bounded publication races by default.
  add_library(corevideo-virtualcam-retry-qa SHARED EXCLUDE_FROM_ALL
      virtualcam-dll/dllmain.cpp virtualcam-dll/Guids.cpp
      virtualcam-dll/MediaSource.cpp virtualcam-dll/MediaStream.cpp)
  target_compile_features(corevideo-virtualcam-retry-qa PRIVATE cxx_std_17)
  target_compile_definitions(corevideo-virtualcam-retry-qa PRIVATE
      WINVER=0x0A00 _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A00000C
      COREVIDEO_CAMERA_READ_RETRY_QA=1)
  target_include_directories(corevideo-virtualcam-retry-qa PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/virtualcam-dll)
  target_link_libraries(corevideo-virtualcam-retry-qa PRIVATE
      mfplat mf mfuuid mfsensorgroup ole32 oleaut32 ksuser strmiids uuid)
  set_target_properties(corevideo-virtualcam-retry-qa PROPERTIES
      LINK_FLAGS "/DEF:\"${CMAKE_CURRENT_SOURCE_DIR}/virtualcam-dll/exports.def\"")
  foreach(mode IN ITEMS off on)
    set(qa_target corevideo-virtualcam-publication-qa-${mode})
    add_library(${qa_target} SHARED EXCLUDE_FROM_ALL
      virtualcam-dll/dllmain.cpp virtualcam-dll/Guids.cpp
      virtualcam-dll/MediaSource.cpp virtualcam-dll/MediaStream.cpp)
    target_compile_features(${qa_target} PRIVATE cxx_std_17)
    target_compile_definitions(${qa_target} PRIVATE
      WINVER=0x0A00 _WIN32_WINNT=0x0A00 NTDDI_VERSION=0x0A00000C
      COREVIDEO_VCAM_ISOLATED_PUBLICATION_QA=1)
    if(mode STREQUAL "on")
      target_compile_definitions(${qa_target} PRIVATE COREVIDEO_CAMERA_READ_RETRY_QA=1)
    else()
      target_compile_definitions(${qa_target} PRIVATE COREVIDEO_CAMERA_READ_RETRY_OFF_QA=1)
    endif()
    target_include_directories(${qa_target} PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/virtualcam-dll)
    target_link_libraries(${qa_target} PRIVATE
      mfplat mf mfuuid mfsensorgroup ole32 oleaut32 ksuser strmiids uuid)
    set_target_properties(${qa_target} PROPERTIES
      LINK_FLAGS "/DEF:\"${CMAKE_CURRENT_SOURCE_DIR}/virtualcam-dll/exports.def\"")
  endforeach()
endif()

# ---------------------------------------------------------------------------
# corevideo-browser-host — one render process per browser source.
# Windows: CEF off-screen, Program-clocked frame ring (OGraf lane 1, #1571;
# browser-host/main.cpp, browser-host/cef/, docs/reference/browser-sources.md).
# macOS: WKWebView rendered offscreen, published into the BGRA seqlock segment
# (src/modules/BrowserSourceShm.h) the core maps.
# ---------------------------------------------------------------------------
if(COREVIDEO_WITH_BROWSER_HOST AND APPLE)
  add_executable(corevideo-browser-host browser-host/main-macos.mm)
  target_include_directories(corevideo-browser-host PRIVATE src)
  set_target_properties(corevideo-browser-host PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  target_compile_options(corevideo-browser-host PRIVATE -fobjc-arc)
  target_link_libraries(corevideo-browser-host PRIVATE
    "-framework Cocoa" "-framework WebKit" "-framework CoreGraphics")
endif()

if(COREVIDEO_WITH_BROWSER_HOST AND NOT APPLE)
  if(NOT WIN32)
    message(FATAL_ERROR "COREVIDEO_WITH_BROWSER_HOST supports Windows and macOS only.")
  endif()
  if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "COREVIDEO_WITH_BROWSER_HOST requires an x64 build (the pinned CEF distribution is windows64).")
  endif()
  # The Chromium sandbox is on (spec §8.1). CEF sandboxes Windows apps only
  # through its bootstrap layout: corevideo-browser-host.exe is CEF's console
  # bootstrap (bootstrapc.exe, renamed; console so stdin/stderr stay the
  # control pipe and the log) and our code is corevideo-browser-host.dll, which
  # the bootstrap loads by name and enters through RunConsoleMain. OFF builds a
  # plain exe with the sandbox off, for debugging only.
  option(COREVIDEO_BROWSER_HOST_SANDBOX "Windows browser host: CEF bootstrap layout with the Chromium sandbox on" ON)
  include(cmake/CoreVideoCef.cmake)
  set(cvp_browser_host_sources
    browser-host/main.cpp
    browser-host/cef/CefHostApp.cpp
    browser-host/cef/ControlPipe.cpp
    browser-host/cef/FrameRingWriter.cpp
    browser-host/cef/OgrafChannel.cpp
    browser-host/cef/OgrafScheme.cpp
    browser-host/cef/OsrClient.cpp)
  if(COREVIDEO_BROWSER_HOST_SANDBOX)
    add_library(corevideo-browser-host SHARED ${cvp_browser_host_sources})
    target_compile_definitions(corevideo-browser-host PRIVATE COREVIDEO_BROWSER_HOST_BOOTSTRAP)
  else()
    add_executable(corevideo-browser-host ${cvp_browser_host_sources})
  endif()
  set_target_properties(corevideo-browser-host PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
  target_include_directories(corevideo-browser-host PRIVATE src browser-host "${CMAKE_CURRENT_BINARY_DIR}/generated")
  target_compile_definitions(corevideo-browser-host PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  # OGraf lane 2 Task 4: the harness page the host serves to OGraf targets.
  cvp_embed_files(OUT "${CMAKE_CURRENT_BINARY_DIR}/generated/OgrafHarnessAssets.generated.h"
    NAMESPACE corevideo::browserhost::generated_harness ARRAY kOgrafHarnessAssets
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/browser-host/ograf"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/browser-host/ograf/harness.html"
          "${CMAKE_CURRENT_SOURCE_DIR}/browser-host/ograf/harness.mjs")
  target_link_libraries(corevideo-browser-host PRIVATE cvp_cef d3d11 dxgi user32 shell32)
  if(CMAKE_VERSION VERSION_LESS 3.26)
    set(cvp_cef_copy copy_directory)
    set(cvp_cef_copy_file copy)
  else()
    set(cvp_cef_copy copy_directory_if_different)
    set(cvp_cef_copy_file copy_if_different)
  endif()
  # The CEF runtime (en-US locale only) beside the exe on every build.
  add_custom_command(TARGET corevideo-browser-host POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E ${cvp_cef_copy} "${COREVIDEO_CEF_RUNTIME_DIR}" "$<TARGET_FILE_DIR:corevideo-browser-host>"
    COMMENT "Staging the CEF ${COREVIDEO_CEF_VERSION} runtime beside corevideo-browser-host"
    VERBATIM)
  if(COREVIDEO_BROWSER_HOST_SANDBOX)
    add_custom_command(TARGET corevideo-browser-host POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E ${cvp_cef_copy_file} "${COREVIDEO_CEF_BOOTSTRAP_EXE}" "$<TARGET_FILE_DIR:corevideo-browser-host>/corevideo-browser-host.exe"
      COMMENT "CEF console bootstrap -> corevideo-browser-host.exe (loads corevideo-browser-host.dll)"
      VERBATIM)
  endif()
endif()

if(COREVIDEO_WITH_WGC)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_WGC requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT WIN32)
    message(FATAL_ERROR "COREVIDEO_WITH_WGC supports Windows only.")
  endif()
  # C++/WinRT consumption of Windows.Graphics.Capture + D3D11 interop.
  target_link_libraries(corevideo_native PUBLIC windowsapp d3d11 dxgi)
endif()

if(COREVIDEO_WITH_WASAPI_MONITOR)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_WASAPI_MONITOR requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT WIN32)
    message(FATAL_ERROR "COREVIDEO_WITH_WASAPI_MONITOR currently supports the Windows WASAPI adapter only.")
  endif()

  # avrt = MMCSS (AvSetMmThreadCharacteristics) for the monitor render thread.
  target_link_libraries(corevideo_native PUBLIC ole32 avrt)
endif()

if(COREVIDEO_WITH_WASAPI_CAPTURE)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_WASAPI_CAPTURE requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT WIN32)
    message(FATAL_ERROR "COREVIDEO_WITH_WASAPI_CAPTURE currently supports the Windows WASAPI adapter only.")
  endif()

  target_link_libraries(corevideo_native PUBLIC ole32)
endif()

if(COREVIDEO_WITH_RTMP_OUTPUT)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_RTMP_OUTPUT requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(UNIX AND NOT APPLE)
    target_link_libraries(corevideo_native PUBLIC dl)
  endif()
  # Phase 4 O4a: the VideoToolbox GPU-direct encoder behind GpuVideoEncoder
  # (the macOS twin of MediaFoundationGpuVideoEncoder).
  if(APPLE AND NOT COREVIDEO_STUB)
    target_sources(corevideo_native PRIVATE src/modules/VideoToolboxGpuVideoEncoder.mm)
    set_source_files_properties(src/modules/VideoToolboxGpuVideoEncoder.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_compile_definitions(corevideo_native PUBLIC COREVIDEO_HAS_VT_GPU_ENCODER=1)
    target_link_libraries(corevideo_native PUBLIC
      "-framework VideoToolbox" "-framework CoreMedia" "-framework CoreVideo" "-framework IOSurface"
      "-framework Foundation")
  endif()
endif()

if(COREVIDEO_WITH_NDI_OUTPUT)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_NDI_OUTPUT requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  # The adapter runtime-probes the libNDI shared library (Processing.NDI.Lib on
  # Windows, libndi on POSIX) via LoadLibrary/dlopen, so there is no link-time
  # dependency on the NDI SDK. Only the POSIX dynamic-loader is needed.
  if(UNIX AND NOT APPLE)
    target_link_libraries(corevideo_native PUBLIC dl)
  endif()
endif()
if(COREVIDEO_WITH_NDI_INGEST AND NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
  message(FATAL_ERROR "COREVIDEO_WITH_NDI_INGEST requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
endif()

if(COREVIDEO_WITH_SRT_OUTPUT OR COREVIDEO_WITH_SRT_INGEST OR COREVIDEO_WITH_RTMP_INGEST)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "SRT and RTMP ingest adapters require COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
endif()
if(COREVIDEO_WITH_SRT_OUTPUT)
  find_package(SRT CONFIG QUIET)
  if(TARGET SRT::srt)
    target_link_libraries(corevideo_native PUBLIC SRT::srt)
    target_compile_definitions(corevideo_native PUBLIC COREVIDEO_HAS_LIBSRT=1)
  else()
    message(WARNING "SRT output adapter enabled but SRT::srt was not found. Building runtime-probe scaffold only; set CMAKE_PREFIX_PATH or use vcpkg/conan to provide Haivision libsrt.")
    target_compile_definitions(corevideo_native PUBLIC COREVIDEO_HAS_LIBSRT=0)
  endif()
  if(UNIX AND NOT APPLE)
    target_link_libraries(corevideo_native PUBLIC dl)
  endif()
  if(WIN32)
    target_link_libraries(corevideo_native PUBLIC ws2_32)
  endif()
else()
  target_compile_definitions(corevideo_native PUBLIC COREVIDEO_HAS_LIBSRT=0)
endif()

# CVP Remote video: WHIP/WebRTC publisher (docs/reference/remote-video-whip.md).
set(COREVIDEO_HAS_WEBRTC 0)
if(COREVIDEO_WITH_WEBRTC)
  include(cmake/CoreVideoWebRtc.cmake)
endif()
if(COREVIDEO_HAS_WEBRTC)
  target_link_libraries(corevideo_native PUBLIC LibDataChannel::LibDataChannelStatic opus)
  target_compile_definitions(corevideo_native PUBLIC COREVIDEO_HAS_WEBRTC=1)
else()
  target_compile_definitions(corevideo_native PUBLIC COREVIDEO_HAS_WEBRTC=0)
endif()
if(WIN32)
  target_link_libraries(corevideo_native PUBLIC winhttp ws2_32)
endif()

if(COREVIDEO_WITH_DECKLINK)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_DECKLINK requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(WIN32)
    target_link_libraries(corevideo_native PUBLIC ole32 oleaut32)
  endif()
  if(UNIX AND NOT APPLE)
    target_link_libraries(corevideo_native PUBLIC dl)
  endif()
endif()

if(COREVIDEO_WITH_AJA)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_AJA requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(UNIX AND NOT APPLE)
    target_link_libraries(corevideo_native PUBLIC dl)
  endif()
endif()

if(COREVIDEO_WITH_ZOOM)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_WITH_ZOOM requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT WIN32)
    message(FATAL_ERROR "COREVIDEO_WITH_ZOOM currently supports the Windows Meeting SDK adapter only.")
  endif()
  if(NOT COREVIDEO_ZOOM_SDK_ROOT)
    message(FATAL_ERROR "COREVIDEO_WITH_ZOOM requires -DCOREVIDEO_ZOOM_SDK_ROOT=<zoom-sdk-windows-*/x64>.")
  endif()

  set(COREVIDEO_ZOOM_SDK_INCLUDE_DIR "${COREVIDEO_ZOOM_SDK_ROOT}/h")
  set(COREVIDEO_ZOOM_SDK_LIBRARY "${COREVIDEO_ZOOM_SDK_ROOT}/lib/sdk.lib")
  set(COREVIDEO_ZOOM_SDK_RUNTIME "${COREVIDEO_ZOOM_SDK_ROOT}/bin/sdk.dll")

  foreach(required_path
      "${COREVIDEO_ZOOM_SDK_INCLUDE_DIR}/zoom_sdk.h"
      "${COREVIDEO_ZOOM_SDK_INCLUDE_DIR}/meeting_service_interface.h"
      "${COREVIDEO_ZOOM_SDK_INCLUDE_DIR}/rawdata/zoom_rawdata_api.h"
      "${COREVIDEO_ZOOM_SDK_INCLUDE_DIR}/rawdata/rawdata_renderer_interface.h"
      "${COREVIDEO_ZOOM_SDK_INCLUDE_DIR}/rawdata/rawdata_audio_helper_interface.h"
      "${COREVIDEO_ZOOM_SDK_LIBRARY}"
      "${COREVIDEO_ZOOM_SDK_RUNTIME}")
    if(NOT EXISTS "${required_path}")
      message(FATAL_ERROR "COREVIDEO_WITH_ZOOM missing required Zoom SDK file: ${required_path}")
    endif()
  endforeach()

  target_include_directories(corevideo_native PRIVATE "${COREVIDEO_ZOOM_SDK_INCLUDE_DIR}")
  target_link_libraries(corevideo_native PRIVATE "${COREVIDEO_ZOOM_SDK_LIBRARY}")
  if(MSVC)
    target_link_options(corevideo_native PUBLIC "/DELAYLOAD:sdk.dll")
    target_link_libraries(corevideo_native PUBLIC delayimp)
  endif()
  target_compile_definitions(corevideo_native PUBLIC COREVIDEO_ZOOM_SDK_ROOT="${COREVIDEO_ZOOM_SDK_ROOT}")
endif()

add_executable(corevideo-native src/main.cpp)
target_link_libraries(corevideo-native PRIVATE corevideo_native)

# POSIX child lifetime (mac streaming Phase 2, P1): every ffmpeg child runs
# under this guard, which kills it when the core's lifeline pipe closes, even
# on SIGKILL of the core (modules/PosixChildProcess.h). Ships beside the core;
# building the core always builds it.
if(NOT WIN32)
  # HelperSignature.cpp: PosixChildProcess.h verifies a shipped core's helpers before spawning them.
  add_executable(corevideo-child-guard child-guard/main.cpp src/modules/HelperSignature.cpp)
  if(APPLE)
    target_link_libraries(corevideo-child-guard PRIVATE "-framework Security" "-framework CoreFoundation")
  endif()
  target_include_directories(corevideo-child-guard PRIVATE src)
  add_dependencies(corevideo-native corevideo-child-guard)
endif()

# macOS virtual camera e2e feeder (roadmap M9.2, Task 7): feeds red NV12
# through SinkVirtualCameraPublisher + the real CMIO sink. Built on demand by
# scripts/macos-vcam-e2e.sh, never by default, never shipped.
if(APPLE AND COREVIDEO_WITH_MAC_VIRTUALCAM)
  add_executable(corevideo-vcam-feed EXCLUDE_FROM_ALL tools/mac-vcam-feed.mm)
  target_link_libraries(corevideo-vcam-feed PRIVATE corevideo_native "-framework Foundation")
  set_source_files_properties(tools/mac-vcam-feed.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  # Transport measurement for the sink helper process (never shipped): the
  # production core side and helper loop across a real process boundary.
  add_executable(corevideo-vcam-helper-bench EXCLUDE_FROM_ALL tools/mac-vcam-helper-bench.mm)
  target_link_libraries(corevideo-vcam-helper-bench PRIVATE corevideo_native "-framework Foundation")
  set_source_files_properties(tools/mac-vcam-helper-bench.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
endif()

if(WIN32)
  add_executable(corevideo-webcam-framer-qa EXCLUDE_FROM_ALL ../tools/webcam-framer-worker-qa.cpp)
  target_link_libraries(corevideo-webcam-framer-qa PRIVATE corevideo_native)
  add_executable(corevideo-monitor-evidence-qa EXCLUDE_FROM_ALL ../tools/monitor-evidence-qa.cpp)
  target_link_libraries(corevideo-monitor-evidence-qa PRIVATE corevideo_native)
endif()

# ---------------------------------------------------------------------------
# Synthetic (fake) Zoom capture engine â€” NO Zoom SDK dependency.
# Speaks the exact same named-pipe + shared-memory protocol as
# corevideo-zoom-engine, but fabricates a multi-participant meeting so the
# multi-participant crash/freeze scenario can be reproduced and validated
# without a real Zoom call. Built unconditionally (pure Win32/POSIX), so both
# `npm run build:native-dev` and the portable stub build produce it.
# Point the core at it with COREVIDEO_ZOOM_ENGINE_PATH=<...>/corevideo-zoom-engine-fake.
# ---------------------------------------------------------------------------
# corevideo-plugin-host - out-of-process VST3 host (docs/vst-host-spec.md).
# P1: --scan discovery only; pure std::filesystem, NO VST3 SDK dependency, so
# it builds in every configuration (stub, CI, full).
add_executable(corevideo-plugin-host plugin-host/plugin-host.cpp)
set_target_properties(corevideo-plugin-host PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)

# Comms (Zoom talkback), ported from ZComms into zoom-engine/engine/comms (see
# its PORTED.md; shared verbatim with CoreVideo Edge). The SDK-free core --
# talkback channel ladder, eligibility, duck planner, pacer, the orchestration
# in comms_core -- is shared by the real engine, the fake engine and the tests,
# so all three run the same laws.
set(COREVIDEO_COMMS_DIR zoom-engine/engine/comms)
add_library(corevideo_comms_core STATIC
  ${COREVIDEO_COMMS_DIR}/comms_core.cpp
  ${COREVIDEO_COMMS_DIR}/mic_guard.cpp
  ${COREVIDEO_COMMS_DIR}/talkback_sdk.cpp
  ${COREVIDEO_COMMS_DIR}/talkback_channels.cpp
  ${COREVIDEO_COMMS_DIR}/reach.cpp
  ${COREVIDEO_COMMS_DIR}/room_plan.cpp
  ${COREVIDEO_COMMS_DIR}/duck_plan.cpp
  ${COREVIDEO_COMMS_DIR}/signal_gate.cpp
  ${COREVIDEO_COMMS_DIR}/tx_pacer.cpp
  ${COREVIDEO_COMMS_DIR}/frame_ring.cpp
  ${COREVIDEO_COMMS_DIR}/frame_accumulator.cpp
  ${COREVIDEO_COMMS_DIR}/envelope.cpp
  ${COREVIDEO_COMMS_DIR}/limiter.cpp
)
target_include_directories(corevideo_comms_core PUBLIC ${COREVIDEO_COMMS_DIR})
set_target_properties(corevideo_comms_core PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(corevideo_comms_core PUBLIC Threads::Threads)
endif()

# The Zoom feed's send path (#1538 phase 2, engine/feed/): SDK-free, shared by
# the real engine, the fake engine and the tests (pacer, A/V aligner, runner).
add_library(corevideo_feed_core STATIC
  zoom-engine/engine/feed/feed_pacer.cpp
  zoom-engine/engine/feed/feed_runner.cpp
)
target_include_directories(corevideo_feed_core PUBLIC zoom-engine/engine/feed zoom-engine/shared)
set_target_properties(corevideo_feed_core PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(corevideo_feed_core PUBLIC Threads::Threads)
  if(UNIX AND NOT APPLE)
    target_link_libraries(corevideo_feed_core PUBLIC rt)
  endif()
endif()

add_executable(corevideo-zoom-engine-fake zoom-engine/fake/fake-engine.cpp zoom-engine/fake/fake-comms.cpp)
target_include_directories(corevideo-zoom-engine-fake PRIVATE
  zoom-engine/shared
  zoom-engine/engine
)
target_link_libraries(corevideo-zoom-engine-fake PRIVATE corevideo_comms_core corevideo_feed_core)
if(WIN32)
  # IPC (named pipes) + SHM (file mappings) use only kernel32 (linked by default).
elseif(UNIX AND NOT APPLE)
  find_package(Threads REQUIRED)
  target_link_libraries(corevideo-zoom-engine-fake PRIVATE Threads::Threads rt)
else()
  find_package(Threads REQUIRED)
  target_link_libraries(corevideo-zoom-engine-fake PRIVATE Threads::Threads)
endif()

# ---------------------------------------------------------------------------
# Vendored standalone Zoom capture engine.
# Built only on a dev machine that has the Zoom Meeting SDK; excluded from the
# default in-container stub build so `-DCOREVIDEO_STUB=ON` stays green.
# See native/zoom-engine/README.md for provenance and sync instructions.
# ---------------------------------------------------------------------------
if(COREVIDEO_BUILD_ZOOM_ENGINE)
  if(NOT COREVIDEO_ENABLE_DEV_ADAPTERS)
    message(FATAL_ERROR "COREVIDEO_BUILD_ZOOM_ENGINE requires COREVIDEO_ENABLE_DEV_ADAPTERS=ON.")
  endif()
  if(NOT ZOOM_SDK_DIR)
    message(FATAL_ERROR "COREVIDEO_BUILD_ZOOM_ENGINE requires -DZOOM_SDK_DIR=<path to Zoom SDK>")
  endif()
  if(APPLE)
    # The macOS SDK is ZoomSDK.framework (headers live inside the framework);
    # ZOOM_SDK_DIR is the directory CONTAINING the framework (-F search path).
    if(NOT EXISTS "${ZOOM_SDK_DIR}/ZoomSDK.framework")
      message(FATAL_ERROR "COREVIDEO_BUILD_ZOOM_ENGINE expected ZoomSDK.framework under ZOOM_SDK_DIR=${ZOOM_SDK_DIR}")
    endif()
  elseif(EXISTS "${ZOOM_SDK_DIR}/include")
    set(COREVIDEO_ZOOM_ENGINE_INCLUDE_DIR "${ZOOM_SDK_DIR}/include")
  elseif(EXISTS "${ZOOM_SDK_DIR}/h")
    set(COREVIDEO_ZOOM_ENGINE_INCLUDE_DIR "${ZOOM_SDK_DIR}/h")
  else()
    message(FATAL_ERROR "COREVIDEO_BUILD_ZOOM_ENGINE expected include/ or h/ under ZOOM_SDK_DIR=${ZOOM_SDK_DIR}")
  endif()

  # The Comms mic chain (miniaudio: WASAPI capture + sidetone on Windows,
  # the CoreAudio backend on macOS). Real engine only. The MA_NO_* macros
  # change miniaudio's struct layouts, so they are PUBLIC: every translation
  # unit that sees miniaudio.h must see the same.
  add_library(corevideo_comms_audio STATIC
    ${COREVIDEO_COMMS_DIR}/devices.cpp
    ${COREVIDEO_COMMS_DIR}/engine.cpp
    ${COREVIDEO_COMMS_DIR}/miniaudio_impl.cpp
  )
  target_include_directories(corevideo_comms_audio PUBLIC ${COREVIDEO_COMMS_DIR} zoom-engine/third_party/miniaudio)
  target_compile_definitions(corevideo_comms_audio PUBLIC MA_NO_DECODING MA_NO_ENCODING MA_NO_GENERATION MA_NO_ENGINE MA_NO_NODE_GRAPH)
  target_link_libraries(corevideo_comms_audio PUBLIC corevideo_comms_core)
  if(APPLE)
    # miniaudio's CoreAudio backend, as ZComms CMakeLists.txt links it for its
    # macOS CI. Without these the link fails on AudioUnit /
    # AudioObjectGetPropertyData symbols rather than at compile time.
    target_link_libraries(corevideo_comms_audio PUBLIC
      "-framework CoreAudio"
      "-framework AudioToolbox"
      "-framework CoreFoundation")
  endif()

  if(APPLE)
    # The macOS Meeting SDK is a pure Objective-C framework (no C++ surface),
    # so the engine is the self-contained ObjC++ rewrite in main-macos.mm â€”
    # the Windows sources cannot compile against it. Re-forked from the
    # CoreVideo OBS plugin's mac port; see the header of main-macos.mm.
    add_executable(corevideo-zoom-engine
      zoom-engine/engine/main-macos.mm
      zoom-engine/engine/engine-comms-macos.mm
      ${COREVIDEO_COMMS_DIR}/talkback_sdk_mac.mm
    )
    # The ported adapter and the comms glue refuse to compile without ARC
    # (each has its own #error); main-macos.mm is MRC-era ObjC++ and keeps its
    # flags.
    set_source_files_properties(${COREVIDEO_COMMS_DIR}/talkback_sdk_mac.mm
      zoom-engine/engine/engine-comms-macos.mm
      PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(corevideo-zoom-engine PRIVATE corevideo_comms_audio)
    target_include_directories(corevideo-zoom-engine PRIVATE
      zoom-engine/engine
      zoom-engine/shared
    )
    # -F must be on BOTH the compile line (so `#import <ZoomSDK/ZoomSDK.h>`
    # resolves via the framework's Headers dir) and the link line.
    target_compile_options(corevideo-zoom-engine PRIVATE "-F${ZOOM_SDK_DIR}")
    target_link_libraries(corevideo-zoom-engine PRIVATE
      "-F${ZOOM_SDK_DIR}"
      "-framework ZoomSDK"
      "-framework Foundation"
      # The engine hosts an NSApplication: the Zoom macOS SDK is an AppKit
      # client, so a bare NSRunLoop cannot service its delegate callbacks.
      "-framework AppKit"
      # Comms: the microphone permission check before the mic chain opens
      # (a denied grant is digital silence on macOS, not an error).
      "-framework AVFoundation"
    )
    # BUILD_RPATH is required, not optional: the framework is linked through
    # raw -F/-framework flags, so CMake infers no build-tree rpath â€” without
    # this the binary has ZERO LC_RPATH entries and dyld aborts at launch.
    # INSTALL_RPATH targets the shipped bundle layout: the SDK loads its
    # runtime bundles through the MAIN bundle's Contents/Frameworks, so the
    # engine must run as <App>.app/Contents/MacOS/<engine> with the SDK there
    # (without that, sdkAuth fails synchronously with no delegate callback).
    set_target_properties(corevideo-zoom-engine PROPERTIES
      BUILD_WITH_INSTALL_RPATH OFF
      BUILD_RPATH "${ZOOM_SDK_DIR}"
      INSTALL_RPATH "@executable_path/../Frameworks"
    )
  else()
    add_executable(corevideo-zoom-engine
      zoom-engine/engine/main.cpp
      zoom-engine/engine/engine-video.cpp
      zoom-engine/engine/engine-audio.cpp
      zoom-engine/engine/engine-share.cpp
      zoom-engine/engine/engine-comms.cpp
      zoom-engine/engine/engine-feed.cpp
      ${COREVIDEO_COMMS_DIR}/talkback_sdk_win.cpp
    )
    target_link_libraries(corevideo-zoom-engine PRIVATE corevideo_comms_audio corevideo_feed_core)
    # The ported comms headers call std::min/std::max after <windows.h>; Edge
    # builds with NOMINMAX globally. Scoped to the comms translation units so
    # the rest of the engine compiles exactly as before.
    set_source_files_properties(
      zoom-engine/engine/engine-comms.cpp ${COREVIDEO_COMMS_DIR}/talkback_sdk_win.cpp
      PROPERTIES COMPILE_DEFINITIONS NOMINMAX)
    target_compile_definitions(corevideo_comms_audio PRIVATE NOMINMAX)
    target_include_directories(corevideo-zoom-engine PRIVATE
      zoom-engine/engine
      zoom-engine/shared
      "${COREVIDEO_ZOOM_ENGINE_INCLUDE_DIR}"
      "${COREVIDEO_ZOOM_ENGINE_INCLUDE_DIR}/rawdata"
      "${COREVIDEO_ZOOM_ENGINE_INCLUDE_DIR}/meeting_service_components"
    )
    if(WIN32)
      file(GLOB ZOOM_SDK_LIBRARY "${ZOOM_SDK_DIR}/lib/*.lib")
      target_link_libraries(corevideo-zoom-engine PRIVATE
        ws2_32 crypt32 winhttp shlwapi ${ZOOM_SDK_LIBRARY})
      if(EXISTS "${ZOOM_SDK_DIR}/bin")
        add_custom_command(TARGET corevideo-zoom-engine POST_BUILD
          COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${ZOOM_SDK_DIR}/bin"
            "$<TARGET_FILE_DIR:corevideo-zoom-engine>")
      endif()
    else()
      target_link_libraries(corevideo-zoom-engine PRIVATE
        "${ZOOM_SDK_DIR}/lib/libsdk.so" rt)
    endif()
  endif()
endif()

include(CTest)
if(BUILD_TESTING)
  # Isolated portable/disabled-GPU contract, without linking the GPU core.
  add_executable(corevideo-framer-stub-tests EXCLUDE_FROM_ALL
    tests/TestMain.cpp tests/GpuWebcamFramerTest.cpp tests/AsyncVirtualCameraPublisherTest.cpp
    src/modules/GpuWebcamFramer.cpp src/modules/AsyncVirtualCameraPublisher.cpp
    src/modules/VirtualCameraPublisher.cpp)
  target_include_directories(corevideo-framer-stub-tests PRIVATE src tests)
  target_compile_definitions(corevideo-framer-stub-tests PRIVATE
    COREVIDEO_WITH_D3D11=0 COREVIDEO_WITH_VIRTUALCAM=0 COREVIDEO_STUB=1)
  if(WIN32)
    target_link_libraries(corevideo-framer-stub-tests PRIVATE ole32)
  endif()
  find_package(GTest QUIET)

  if(WIN32)
    add_executable(corevideo-stubborn-ffmpeg tests/StubbornFfmpegChild.cpp)
  endif()

  add_executable(corevideo-native-tests
    tests/TestMain.cpp
    tests/GraphicsPreparationCacheTest.cpp
    tests/ColourSampleTest.cpp
    tests/GraphicsInstancesTest.cpp tests/GraphicsInstancesMotionStyleTest.cpp tests/GraphicsSlotsTest.cpp tests/GraphicsSceneTiesTest.cpp tests/GraphicsTileNamesTest.cpp tests/GraphicsAutomationTest.cpp tests/GraphicsInstanceThumbnailsTest.cpp
    tests/GraphicsTemplateTest.cpp
    tests/GraphicsStylePrimitivesTest.cpp
    tests/GraphicsPackTest.cpp tests/GraphicsPackFontsD3D11Test.cpp tests/GraphicsBuiltInPacksTest.cpp
    tests/GraphicsStylePacksTest.cpp
    tests/GraphicsRasterParity.cpp tests/GraphicsRasterParityTest.cpp
    tests/OverlayRasterFrontHalfTest.cpp
    tests/GraphicsMotionTest.cpp
    tests/GraphicsMotionStyleTest.cpp
    tests/FocusBlurTest.cpp
    tests/GraphicsDesignSeedsTest.cpp
    tests/GraphicsEditorShapesTest.cpp
    tests/GraphicsKeyPixelsTest.cpp
    tests/GraphicsRpcPixelTest.cpp
    tests/DeliveryTraceTest.cpp
    tests/RenderWorkDistributionTest.cpp
    tests/AsyncEncoderSinkTest.cpp
    tests/EncoderSessionReadPolicyTest.cpp
    tests/RecordingTrackWorkerTest.cpp
    tests/ProgramRecordingTailTest.cpp
    tests/EncoderCapacityCacheTest.cpp
    tests/AsyncOutputSenderTest.cpp
    tests/IsolatedOutputSenderTest.cpp
    tests/OutputDestinationSupervisorTest.cpp
    tests/FfmpegChildRetirementTest.cpp
    tests/AudioDspTest.cpp
    tests/GpuVideoEncoderPolicyTest.cpp
    tests/MultiviewOutputPolicyTest.cpp
    tests/MultiviewSrtSpikeTest.cpp
    tests/WhipPublisherTest.cpp
    tests/WhipLiveHarnessTest.cpp
    tests/SharedGpuVideoEncoderTest.cpp
    tests/H264CbrFillerTest.cpp
    tests/EncoderCapacityProbePolicyTest.cpp
    tests/StreamStartAdmissionTest.cpp
    tests/EncodedPictureWatchTest.cpp
    tests/BrowserHostExitMessageTest.cpp
    tests/BrowserPaintLivenessTest.cpp
    tests/ProgramBufferDepthTest.cpp
    tests/ProgramCaptureReadinessTest.cpp
    tests/MediaSoftwareDecodeSizeTest.cpp
    tests/BrowserMissedFramesTest.cpp
    tests/IsoFrameConformTest.cpp
    tests/IsoVideoIngressTest.cpp
    tests/UvcIsoArrivalQueueTest.cpp
    tests/UvcAsyncReadTest.cpp
    tests/BrowserSourceTest.cpp
    tests/BrowserFrameRingTest.cpp
    tests/BrowserRingAdapterTest.cpp
    tests/OgrafSchemaTest.cpp
    tests/OgrafCatalogTest.cpp
    tests/OgrafFramingTest.cpp
    tests/OgrafSchemeTest.cpp
    tests/OgrafControllerTest.cpp
    tests/OgrafCorePipeTest.cpp
    tests/OgrafLayersTest.cpp
    tests/MediaCoreOgrafTest.cpp
    tests/OgrafMediaTranscodeTest.cpp
    tests/AudioMasteringTest.cpp
    tests/AudioPflMeterTest.cpp
    tests/AudioReturnBusTest.cpp
    tests/AudioReturnToneTest.cpp
    tests/AudioReturnClockingTest.cpp
    tests/AudioReturnOutputCoreTest.cpp
    tests/VirtualCameraFrameTest.cpp
    tests/Bt709LimitedTest.cpp
    tests/OutputWatermarkTest.cpp
    tests/IsoOutputWatermarkTest.cpp
    tests/VirtualCameraDeliveryEvidenceTest.cpp
    tests/DeliveryCounterPatternTest.cpp
    tests/CaptureLivenessPolicyTest.cpp
    tests/CaptureFrameWorkerTest.cpp
    tests/CaptureSessionLifecycleTest.cpp
    tests/D3DCaptureCpuBranchTest.cpp
    tests/VirtualCamRegistrationTest.cpp
    tests/AsyncVirtualCameraPublisherTest.cpp
    tests/SinkVirtualCameraPublisherTest.cpp
    tests/VcamHelperRespawnPolicyTest.cpp
    tests/VcamHelperTransportTest.cpp
    tests/HelperVirtualCameraPublisherTest.cpp
    tests/MainRunLoopHostTest.cpp
    tests/OwnVirtualCameraTest.cpp
    tests/GpuWebcamFramerTest.cpp
    tests/VirtualCameraSlateTest.cpp
    tests/VirtualCameraComposeTest.cpp
    tests/MasteringReferenceTest.cpp
    tests/ImageResizeTest.cpp
    tests/VirtualCameraShmRoundtripTest.cpp
    tests/MediaFoundationGpuVideoEncoderTest.cpp
    tests/AsyncMftLifecycleTest.cpp
    tests/MfVideoColourTagsTest.cpp
    tests/StreamBackpressureRateProbeTest.cpp
    tests/WgcScreenCaptureTest.cpp
    tests/CaptureDeviceLifecycleTest.cpp
    tests/CaptureDeviceLifecycleTest.cpp
    tests/CaptureIngestTest.cpp
    tests/ShmCapturePreparationTest.cpp
    tests/I420SourcePreparationTest.cpp
    tests/ProgramFramePreviewHealthTest.cpp
    tests/SourceBusCaptureLossTest.cpp
    tests/SourceBusTest.cpp
    tests/BarsToneSourceTest.cpp
    tests/SourceAudioIngressTest.cpp
    tests/ZoomRangeExcursionProbeTest.cpp
    tests/I420ContentRangeTrackerTest.cpp
    tests/I420EvenFrameTest.cpp
    tests/MediaTransportPolicyTest.cpp
    tests/CompositorFramingTest.cpp
    tests/FramingGlideTest.cpp
    tests/ContractParityTest.cpp
    tests/RouteSourcePolicyTest.cpp
    tests/ScreenShareHoldTest.cpp
    tests/SpeakerFloorTest.cpp
    tests/SourceRegistryTest.cpp
    tests/SourceRegistryComposedTest.cpp
    tests/EmptyRouteBlankTest.cpp
    tests/AudioBedDrawsNothingTest.cpp
    tests/OutputLifecyclePolicyTest.cpp
    tests/MonitorShedPolicyTest.cpp
    tests/ProgramPublishCoalescingTest.cpp
    tests/AvSyncClapProbeTest.cpp
    tests/MonitorLatencyPolicyTest.cpp
    tests/BitstreamQueueOverflowTest.cpp
    tests/StreamBackpressurePolicyTest.cpp
    tests/MuxInputRatePolicyTest.cpp
    tests/RenderedSceneAttributionTest.cpp
    tests/RenderTimingWindowTest.cpp
    tests/ProgramSourceAdmissionLogTest.cpp
    tests/OperatorAlertsCoreTest.cpp
    tests/ProgramPixelContinuityTest.cpp
    tests/SourceContinuityLedgerTest.cpp
    tests/MonitorRenderFaultInjectionTest.cpp
    tests/MonitorRenderWorkerTest.cpp
    tests/GradePreviewTest.cpp
    tests/ProgramBlackoutTest.cpp
    tests/AdvancedGradeTest.cpp
    tests/SourceGradeIdentityTest.cpp
    tests/IsolatedMonitorPixelTest.cpp
    tests/D3D11CompositorTest.cpp
    tests/D3D11BackdropBlurTest.cpp
    tests/D3D11OutputWatermarkTest.cpp
    tests/D3D11OutputWatermarkHardwareCaptureTest.cpp
    tests/GraphicsBackdropTest.cpp
    tests/FitBlurTest.cpp
    tests/FocusBlurTest.cpp
    tests/D3D11GraphicsReferenceTest.cpp
    tests/D2DCurveFlatteningTest.cpp
    tests/DirectorTest.cpp
    tests/EngineIpcShmNameTest.cpp
    tests/EngineCommandTest.cpp
    tests/MetalCompositorTest.cpp
    tests/MetalGraphicsBoundsTest.cpp
    tests/MetalTilesPixelTest.cpp
    tests/GraphicsFontResolverTest.cpp
    tests/GraphicsTextMeasureTest.cpp
    tests/MetalSourceGradePixelTest.cpp
    tests/MetalGradeLutPixelTest.cpp
    tests/MetalGradePreviewTest.cpp
    tests/AvfEncoderRecordingTest.cpp
    tests/CoreAudioAdapterTest.cpp
    tests/MacCaptureSupportTest.cpp
    tests/AvfCaptureArrivalTest.cpp
    tests/MacCaptureLivenessTest.cpp
    tests/SubscriptionEvidenceLinesTest.cpp
    tests/RenderedPreviewSourcesTest.cpp
    tests/RenderedPlacementTest.cpp
    tests/SourceSheetPlanTest.cpp
    tests/GraphicsKeyPreviewTest.cpp
    tests/AvfProgramTailTest.cpp
    tests/EncoderRecordingSessionTest.cpp
    tests/JsonRpcServerTest.cpp
    tests/LockHoldGuardrailTest.cpp
    tests/BoundedAsyncLogTest.cpp
    tests/VcamLogQueueTest.cpp
    tests/LumaRangeProbeTest.cpp
    tests/MediaFrameSourceCompatibilityTest.cpp
    tests/MediaPlaybackTimelineTest.cpp
    tests/MediaClipDecoderTest.cpp
    tests/Mp4EditListTest.cpp
    tests/MediaAudioProxyCacheTest.cpp
    tests/MultiviewLayoutTest.cpp
    tests/AnchoredFrameDeadlineTrackerTest.cpp
    tests/ProgramAudioDelayTest.cpp
    tests/GuestAvSyncTest.cpp
    tests/ProgramPlayoutTimelineTest.cpp
    tests/ProgramBufferScheduleTest.cpp
    tests/ProgramDeliveryClockTest.cpp
    tests/TilesDecorationTest.cpp
    tests/D3DProgramBufferTest.cpp
    tests/D3DDecoupledExportTest.cpp
    tests/D3DSharedTextureImportTest.cpp
    tests/MediaCoreCommandTest.cpp
    tests/RenderEngineMutexChurnQaTest.cpp
    tests/MediaCoreBatchSnapshotTest.cpp
    tests/PublishedObservationStoreTest.cpp
    tests/ResourceEventLaneTest.cpp
    tests/AsyncAudioMonitorOutputTest.cpp
    tests/ImmutableJsonCaptureTest.cpp
    tests/ProgramBufferIntegrationTest.cpp
    tests/OverlayTileRasterTest.cpp
    tests/PluginHostRespawnPolicyTest.cpp
    tests/NdiPixelConvertTest.cpp
    tests/NdiReceiveFramePolicyTest.cpp
    tests/NdiReceiveCaptureIntegrationTest.cpp
    tests/NdiSourceNameTest.cpp
    tests/NdiRuntimeCandidatesTest.cpp
    tests/NdiOutputSenderTest.cpp
    tests/RtmpCompatibilityTest.cpp
    tests/EncoderPolicyTest.cpp
    tests/IsoEncoderPlacementTest.cpp
    tests/IsoEncoderAdmissionTest.cpp
    tests/RtmpFfmpegArgsTest.cpp
    tests/HlsTlsPolicyTest.cpp
    tests/ProgramAacEncoderTest.cpp
    tests/ProgramStreamClockTest.cpp
    tests/StreamAudioAlignmentPolicyTest.cpp
    tests/SrtFfmpegArgsTest.cpp
    tests/FfmpegSenderDiagnosticsTest.cpp
    tests/MediaFrameReadStepTest.cpp
    tests/FrameAllocationTest.cpp
    tests/SystemMemoryPolicyTest.cpp
    tests/RealZoomCaptureSourceTest.cpp
    tests/StillMediaFrameCacheTest.cpp
    tests/TilesLayoutTest.cpp
    tests/TilesAnimatorTest.cpp
    tests/SmartMoveTest.cpp
    tests/TilesLayerTest.cpp
    tests/TilesMembershipTest.cpp
    tests/TilesWallSourceTest.cpp
    tests/TilesNameLineTest.cpp
    tests/TilesRenderPlanTest.cpp
    tests/UvcCaptureSupportTest.cpp
    tests/PeriodicDeviceDiscoveryTest.cpp
    tests/VstHostAbiTest.cpp
    tests/VstLatencyCompensationTest.cpp
    tests/ZoomFrameReaderTest.cpp
    tests/ZoomEngineClientTest.cpp
    tests/I420RangeExpandTest.cpp
    tests/ZoomEngineProcessTest.cpp
    tests/EngineShareLifecycleTest.cpp
    zoom-engine/engine/engine-share.cpp
    tests/ZoomEngineRuntimeTest.cpp
    tests/ZoomFeedRuntimeTest.cpp
    tests/ZoomFeedPacerTest.cpp
    tests/ZoomFeedAvAlignTest.cpp
    tests/FakeFeedLoopbackTest.cpp
    tests/ZoomFeedEngineOptionsTest.cpp
    tests/ZoomFeedOutboundTest.cpp
    tests/ZoomFeedToneTest.cpp
    tests/ZoomEngineStateTest.cpp
  )
  target_link_libraries(corevideo-native-tests PRIVATE corevideo_native corevideo_comms_core corevideo_feed_core)
  if(APPLE AND COREVIDEO_WITH_RTMP_OUTPUT AND NOT COREVIDEO_STUB)
    # Phase 4 O4a: VideoToolbox encoder round trips (encode, then decode with VTDecompressionSession).
    target_sources(corevideo-native-tests PRIVATE tests/VideoToolboxGpuVideoEncoderTest.mm)
    set_source_files_properties(tests/VideoToolboxGpuVideoEncoderTest.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  endif()
  if(COREVIDEO_WITH_AVF_ENCODER AND NOT COREVIDEO_STUB)  # frameworks are only linked in the non-stub config
    # AVAssetReader decode helper for the Mac ISO recording pixel tests.
    target_sources(corevideo-native-tests PRIVATE tests/AvfMp4Decode.mm tests/AvfRecorderSessionReleaseTest.mm)
    set_source_files_properties(tests/AvfMp4Decode.mm tests/AvfRecorderSessionReleaseTest.mm
      PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  endif()
  if(COREVIDEO_WITH_METAL AND NOT COREVIDEO_STUB)
    # CoreTextOverlayRaster full-resolution pixel tests (ObjC++: they read the
    # prepared MTLTexture back). This file also replaces global operator new
    # with a malloc pass-through that counts only on a thread that arms it.
    target_sources(corevideo-native-tests PRIVATE tests/MetalOverlayRasterTest.mm)
    set_source_files_properties(tests/MetalOverlayRasterTest.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    # MetalProgramBuffer (macOS Program buffer S3): real-device slots, GPU-completion
    # readiness and scheduled delivery (ObjC++: the API takes id<MTLDevice>).
    target_sources(corevideo-native-tests PRIVATE tests/MetalProgramBufferTest.mm)
    set_source_files_properties(tests/MetalProgramBufferTest.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    # The Metal compositor wired to it behind COREVIDEO_MAC_PROGRAM_BUFFER=1 (S3, part 2).
    target_sources(corevideo-native-tests PRIVATE tests/MetalProgramBufferAdapterTest.mm)
    set_source_files_properties(tests/MetalProgramBufferAdapterTest.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    # Stage 2 adapter tests (QA Program counter, then the per-output work).
    target_sources(corevideo-native-tests PRIVATE tests/MetalProgramBufferOutputsTest.mm)
    set_source_files_properties(tests/MetalProgramBufferOutputsTest.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    # Overlay raster contract (spec 7.1): the shared OverlayRasterContractCases.h on Metal.
    target_sources(corevideo-native-tests PRIVATE tests/MetalOverlayRasterContractTest.mm)
    set_source_files_properties(tests/MetalOverlayRasterContractTest.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    # Graphics raster parity (spec 7.3, G4): the verbatim-sample PNG container,
    # Mac goldens and the judgement against the Windows reference.
    target_sources(corevideo-native-tests PRIVATE tests/GraphicsParityImageApple.mm tests/MetalGraphicsParityTest.mm)
    set_source_files_properties(tests/GraphicsParityImageApple.mm tests/MetalGraphicsParityTest.mm
      PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    # P9 true backdrop blur: the Metal pass against the shared CPU reference.
    target_sources(corevideo-native-tests PRIVATE tests/MetalBackdropBlurTest.mm)
    set_source_files_properties(tests/MetalBackdropBlurTest.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    # Zero-copy IOSurface media frames into the Metal compositor (N4).
    # Task 9b source upload ring: the ownership rule (pure) and the Metal ring.
    target_sources(corevideo-native-tests PRIVATE tests/SourceUploadRingTest.cpp tests/MetalSourceRingTest.cpp)
    target_sources(corevideo-native-tests PRIVATE tests/MetalZeroCopyTest.mm tests/MetalEncoderExportTest.mm)
    set_source_files_properties(tests/MetalZeroCopyTest.mm tests/MetalEncoderExportTest.mm
      PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  endif()
  if(COREVIDEO_WITH_AVF_MEDIA_DECODER AND NOT COREVIDEO_STUB)
    # Real AVFoundation decode against fixtures written at test time.
    target_sources(corevideo-native-tests PRIVATE tests/AvfMediaFixtures.mm tests/AvfMediaDecoderTest.cpp
      tests/AvfMediaPixelTest.cpp)
    set_source_files_properties(tests/AvfMediaFixtures.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(corevideo-native-tests PRIVATE "-framework ImageIO" "-framework UniformTypeIdentifiers")
  endif()
  # Comms: core relay, engine comms core/protocol, and ZComms' own tests for
  # the ported pieces (tests/comms/test_util.h maps ZC_CHECK onto the shim).
  target_sources(corevideo-native-tests PRIVATE
    tests/CommsRelayTest.cpp tests/CommsCoreTest.cpp tests/CommsProtocolTest.cpp tests/MicGuardTest.cpp
    tests/EngineCommsPolicyTest.cpp tests/MainQueueTalkbackSdkTest.cpp tests/EngineLineRouteTest.cpp
    tests/EngineQuitPlanTest.cpp
    tests/comms/ZCommsPortedTest.cpp tests/comms/test_talkback_channels.cpp tests/comms/test_talkback_eligibility.cpp
    tests/comms/test_room_plan.cpp tests/comms/test_reach.cpp tests/comms/test_duck_plan.cpp
    tests/comms/test_envelope.cpp tests/comms/test_limiter.cpp tests/comms/test_frame_accumulator.cpp
    tests/comms/test_sample_ring.cpp tests/comms/test_frame_ring.cpp tests/comms/test_signal_gate.cpp)
  if(WIN32)
    target_sources(corevideo-native-tests PRIVATE tests/NativeMonitorPresenterTest.cpp)
    target_include_directories(corevideo-native-tests PRIVATE monitor-presenter)
    target_link_libraries(corevideo-native-tests PRIVATE corevideo-monitor-presenter d3d11 dxgi user32)
  endif()
  if(WIN32 AND COREVIDEO_WITH_VIRTUALCAM)
    target_compile_definitions(corevideo-native-tests PRIVATE
      COREVIDEO_VCAM_DLL_PATH="$<TARGET_FILE:corevideo-virtualcam>")
    add_dependencies(corevideo-native-tests corevideo-virtualcam)
  endif()
  if(WIN32)
    target_compile_definitions(corevideo-native-tests PRIVATE
      COREVIDEO_STUBBORN_FFMPEG_PATH="$<TARGET_FILE:corevideo-stubborn-ffmpeg>")
    add_dependencies(corevideo-native-tests corevideo-stubborn-ffmpeg)
  endif()
  target_compile_definitions(corevideo-native-tests PRIVATE
    COREVIDEO_REPO_ROOT="${CMAKE_SOURCE_DIR}/.."
    COREVIDEO_STUB=$<BOOL:${COREVIDEO_STUB}>
    COREVIDEO_WITH_ZOOM=$<BOOL:${COREVIDEO_WITH_ZOOM}>
    COREVIDEO_WITH_D3D11=$<BOOL:${COREVIDEO_WITH_D3D11}>
    COREVIDEO_WITH_METAL=$<BOOL:${COREVIDEO_WITH_METAL}>
    COREVIDEO_WITH_AVF_ENCODER=$<BOOL:${COREVIDEO_WITH_AVF_ENCODER}>
    COREVIDEO_WITH_AVF_MEDIA_DECODER=$<BOOL:${COREVIDEO_WITH_AVF_MEDIA_DECODER}>
    COREVIDEO_WITH_COREAUDIO=$<BOOL:${COREVIDEO_WITH_COREAUDIO}>
    COREVIDEO_WITH_AVF_CAPTURE=$<BOOL:${COREVIDEO_WITH_AVF_CAPTURE}>
    COREVIDEO_WITH_SCK=$<BOOL:${COREVIDEO_WITH_SCK}>
    COREVIDEO_WITH_MF_ENCODER=$<BOOL:${COREVIDEO_WITH_MF_ENCODER}>
    COREVIDEO_WITH_WASAPI_MONITOR=$<BOOL:${COREVIDEO_WITH_WASAPI_MONITOR}>
    COREVIDEO_WITH_WASAPI_CAPTURE=$<BOOL:${COREVIDEO_WITH_WASAPI_CAPTURE}>
    COREVIDEO_WITH_RTMP_OUTPUT=$<BOOL:${COREVIDEO_WITH_RTMP_OUTPUT}>
    COREVIDEO_WITH_SRT_OUTPUT=$<BOOL:${COREVIDEO_WITH_SRT_OUTPUT}>
    COREVIDEO_WITH_NDI_OUTPUT=$<BOOL:${COREVIDEO_WITH_NDI_OUTPUT}>
    COREVIDEO_WITH_NDI_INGEST=$<BOOL:${COREVIDEO_WITH_NDI_INGEST}>
    COREVIDEO_WITH_SRT_INGEST=$<BOOL:${COREVIDEO_WITH_SRT_INGEST}>
    COREVIDEO_WITH_RTMP_INGEST=$<BOOL:${COREVIDEO_WITH_RTMP_INGEST}>
    COREVIDEO_WITH_DECKLINK=$<BOOL:${COREVIDEO_WITH_DECKLINK}>
    COREVIDEO_WITH_AJA=$<BOOL:${COREVIDEO_WITH_AJA}>
    COREVIDEO_WITH_UVC=$<BOOL:${COREVIDEO_WITH_UVC}>
    COREVIDEO_WITH_MAC_VIRTUALCAM=$<BOOL:${COREVIDEO_WITH_MAC_VIRTUALCAM}>)
  target_include_directories(corevideo-native-tests PRIVATE tests/share-sdk zoom-engine/engine zoom-engine/shared plugin-host virtualcam-dll browser-host)
  # POSIX-only ffmpeg discovery (modules/PosixExecutableLocator.h); Windows
  # resolves ffmpeg on its own unchanged path, so the test is not built there.
  if(NOT WIN32)
    target_sources(corevideo-native-tests PRIVATE tests/PosixExecutableLocatorTest.cpp tests/ShippedBuildPolicyTest.cpp tests/ChildDescriptorTest.cpp tests/BuildPolicyTest.cpp)
    # P1: the real guard plus a probe child / stand-in core (never shipped).
    if(APPLE)
      target_sources(corevideo-native-tests PRIVATE tests/HelperSignatureTest.cpp)
      # The explicit signature requirement is available only in this test guard.
      add_executable(corevideo-child-guard-test child-guard/main.cpp src/modules/HelperSignature.cpp)
      target_include_directories(corevideo-child-guard-test PRIVATE src)
      target_compile_definitions(corevideo-child-guard-test PRIVATE COREVIDEO_GUARD_TEST_REQUIREMENT=1)
      target_link_libraries(corevideo-child-guard-test PRIVATE "-framework Security" "-framework CoreFoundation")
      target_compile_definitions(corevideo-native-tests PRIVATE
        COREVIDEO_CHILD_GUARD_TEST_PATH="$<TARGET_FILE:corevideo-child-guard-test>")
      add_dependencies(corevideo-native-tests corevideo-child-guard-test)
    endif()
    add_executable(corevideo-posix-child-probe tests/PosixChildProbe.cpp src/modules/HelperSignature.cpp)
    if(APPLE)
      target_link_libraries(corevideo-posix-child-probe PRIVATE "-framework Security" "-framework CoreFoundation")
    endif()
    target_include_directories(corevideo-posix-child-probe PRIVATE src)
    target_sources(corevideo-native-tests PRIVATE tests/PosixChildProcessTest.cpp tests/PosixEncoderProbeTest.cpp
      tests/BitstreamQueuePosixTest.cpp)
    target_compile_definitions(corevideo-native-tests PRIVATE
      COREVIDEO_CHILD_GUARD_PATH="$<TARGET_FILE:corevideo-child-guard>"
      COREVIDEO_POSIX_CHILD_PROBE_PATH="$<TARGET_FILE:corevideo-posix-child-probe>"
      COREVIDEO_NATIVE_CORE_PATH="$<TARGET_FILE:corevideo-native>"
      COREVIDEO_EXPECTED_MINOS="${CMAKE_OSX_DEPLOYMENT_TARGET}")
    add_dependencies(corevideo-native-tests corevideo-child-guard corevideo-posix-child-probe corevideo-native)
  endif()
  # The sink helper's process half exists only in the macOS virtual-camera build.
  if(APPLE AND COREVIDEO_WITH_MAC_VIRTUALCAM)
    target_sources(corevideo-native-tests PRIVATE tests/VcamSinkHelperTest.cpp)
    # The wiring tests run the built core in its two process modes.
    target_compile_definitions(corevideo-native-tests PRIVATE
      COREVIDEO_NATIVE_CORE_PATH="$<TARGET_FILE:corevideo-native>")
    add_dependencies(corevideo-native-tests corevideo-native)
  endif()
  if(GTest_FOUND)
    target_compile_definitions(corevideo-native-tests PRIVATE COREVIDEO_USE_SYSTEM_GTEST=1)
    target_link_libraries(corevideo-native-tests PRIVATE GTest::gtest)
  else()
    target_include_directories(corevideo-native-tests PRIVATE tests)
  endif()
  # Opt-in iteration target for the graphics vertical slice. The full native
  # target remains the CI gate; share its exact compile contract and fixtures.
  add_executable(corevideo-graphics-tests EXCLUDE_FROM_ALL
    tests/TestMain.cpp tests/GraphicsPreparationCacheTest.cpp
    tests/GraphicsInstancesTest.cpp tests/GraphicsInstancesMotionStyleTest.cpp tests/GraphicsSlotsTest.cpp tests/GraphicsSceneTiesTest.cpp tests/GraphicsTileNamesTest.cpp tests/GraphicsAutomationTest.cpp tests/GraphicsRpcPixelTest.cpp tests/GraphicsInstanceThumbnailsTest.cpp
    tests/GraphicsTemplateTest.cpp
    tests/GraphicsStylePrimitivesTest.cpp
    tests/GraphicsPackTest.cpp tests/GraphicsBuiltInPacksTest.cpp
    tests/GraphicsStylePacksTest.cpp
    tests/GraphicsMotionTest.cpp
    tests/GraphicsMotionStyleTest.cpp
    tests/GraphicsDesignSeedsTest.cpp
    tests/GraphicsEditorShapesTest.cpp
    tests/GradePreviewTest.cpp tests/IsolatedMonitorPixelTest.cpp
    tests/D3D11CompositorTest.cpp tests/OverlayTileRasterTest.cpp tests/ContractParityTest.cpp)
  target_link_libraries(corevideo-graphics-tests PRIVATE corevideo_native)
  target_compile_definitions(corevideo-graphics-tests PRIVATE
    $<TARGET_PROPERTY:corevideo-native-tests,COMPILE_DEFINITIONS>)
  target_include_directories(corevideo-graphics-tests PRIVATE
    $<TARGET_PROPERTY:corevideo-native-tests,INCLUDE_DIRECTORIES>)
  if(GTest_FOUND)
    target_link_libraries(corevideo-graphics-tests PRIVATE GTest::gtest)
  endif()
  if(WIN32)
    # PluginHostTransport launches this companion executable from beside the
    # test binary. Keep it protocol-compatible whenever the test target is
    # rebuilt instead of silently exercising an older host left on disk.
    add_dependencies(corevideo-native-tests corevideo-plugin-host)
    add_test(NAME corevideo-native-tests COMMAND "${CMAKE_BINARY_DIR}/corevideo-native-tests.exe")
  elseif(APPLE)
    # Every Apple configuration (stub included: AvfCaptureArrival compiles there too,
    # AvfProgramTail only under the AVF encoder; names not compiled in a
    # configuration simply match nothing) splits the wall-clock cases the same way.
    # The Mac realtime AVF recordings (~36 s of wall-clock capture/encode) run as
    # their own ctest, LABELS realtime, so a busy machine can skip them with
    # `ctest -LE realtime`. Plain `ctest` still runs them (RUN_SERIAL: they are
    # timing measurements and must not share the box with the main suite).
    # Only the cases that measure wall-clock capture/encode (4-10 s each) carry the
    # label; the sub-second deterministic cases (NoIsoDemandMeansNoRetainedFrames,
    # HeldPictureKeepsItsArrivalIdentity..., StopUnderVideoBackpressure...) stay in
    # the main ctest so CI runs them.
    # VcamTapDeliversEveryRenderedFrame renders 120 frames paced at real 60 Hz and
    # asserts zero dropped camera frames: a GPU throughput claim, not logic. The
    # 4-buffer ring drops (counted, by design) once the GPU falls ~67 ms behind,
    # and the macOS CI runner's paravirtual GPU has render ticks to 123.7 ms (see
    # the mac-show-drill note in ci.yml); it failed there on #1220. The drop
    # accounting itself stays in the main ctest (VcamTapCountsASkipWhenEveryBufferIsBusy).
    # VcamTapPreparationNeverStallsTheRenderTick compares the max wall-clock cost of
    # the 2-4 ticks between camera enable and first delivery with the max of 30 idle
    # ticks plus 4 ms: a cost claim, not logic, that one VM scheduling hiccup fails
    # (7.3 ms on #1291; main 1aded61a). Its property (preparation runs once, off the
    # render thread, and no tick waits for it) stays in the main ctest, proven with
    # the preparation held by a hook (VcamTapPreparationRunsOffTheRenderThread).
    # StopLatencyStaysWithinOneWaiterCap measures real stop latency (<50 ms with a
    # 20 ms waiter cap) and failed on that runner; the stop LOGIC is proven
    # deterministically in the main ctest (StopIsBoundedByOneWaiterReturn).
    # AClipWhoseAudioOutlastsItsVideoPlaysToItsLastWindowWithoutAGapOnTheRealClock plays a
    # real AVFoundation clip on the real clock: a stalled VM can underrun a
    # window anywhere. The tail rule itself is proven deterministically in the
    # main ctest (MediaTransports.AClipWhoseAudioDecodeFallsBehindAtItsTail...).
    # ALoopSeamCostsAtMostOneExtraFramePeriodOnTheRealClock measures the worst wall gap
    # between new frames across real AVFoundation loop seams (<= 67 ms); a stalled VM
    # measured 85 ms (#1403). The loop rules are manual-clock MediaClipDecoder cases and
    # the Mac loop continuing is AvfMediaPixelTest.ALoopingVideoBackgroundKeepsChangingPastItsEnd.
    # The two RealClockDelivers... cases are the Program buffer's only end-to-end
    # runs on the production steady waiter, real clock and real GPU timing (buffer,
    # and adapter through makeProgramDeliveryWaiter()); the main ctest proves the
    # rules on a manual clock. A paravirtual GPU misses real 60 Hz deadlines.
    # The two ProgramDeliveryClock.MachWaiter... cases run the production Mach
    # waiter on the real clock (never early across 60 periods, the time-constraint
    # policy accepted; a latched wake cutting a 19 ms wait short); the
    # arithmetic, the cap and the buffer's use of the waiter are main-ctest cases.
    set(COREVIDEO_REALTIME_TEST_FILTER
      "AvfCaptureArrival.EveryCameraDeliveryReachesTheIsoRecorderOver10Seconds"
      ":AvfCaptureArrival.FastCameraIsNotDecimatedToTheTickRate"
      ":AvfCaptureArrival.IsoMp4HoldsOneFramePerCameraDeliveryOver10Seconds"
      ":AvfMediaDecoder.AClipWhoseAudioOutlastsItsVideoPlaysToItsLastWindowWithoutAGapOnTheRealClock"
      ":AvfMediaDecoder.ALoopSeamCostsAtMostOneExtraFramePeriodOnTheRealClock"
      ":AvfProgramTail.SteadyStopKeepsEveryPictureAndAlignedEnds"
      ":AvfProgramTail.VideoStalledBeforeStopHoldsTheFinalPictureToTheAudioEnd"
      ":AvfProgramTail.SubThresholdVideoSkewIsStillReconciled"
      ":AvfProgramTail.SubThresholdAudioSkewIsStillPadded"
      ":AvfProgramTail.AudioStalledBeforeStopIsPaddedWithSilenceNotCut"
      ":AvfProgramTail.IsoVideoStalledBeforeStopIsHeldToItsAudioEnd"
      ":MetalCompositor.VcamTapDeliversEveryRenderedFrame"
      ":MetalCompositor.VcamTapPreparationNeverStallsTheRenderTick"
      ":MetalProgramBuffer.StopLatencyStaysWithinOneWaiterCap"
      ":MetalProgramBuffer.RealClockDeliversOnSchedule"
      ":MetalProgramBufferAdapter.RealClockDeliversRenderedSlotsOnSchedule"
      ":ProgramDeliveryClock.MachWaiterNeverWakesEarlyAndReportsItsPolicy"
      ":ProgramDeliveryClock.MachWaiterLatchedWakeCutsTheNextWaitShort"
      # The fast meters' wall-clock checks (#1475): the real stdout rate of a live
      # JsonRpcServer and the per-tick cost budgets. Their logic runs in the main
      # ctest on a simulated clock (AudioMeterChannel.ThePumpSchedule...,
      # EveryPumpTake...) and in the board / meter cases.
      ":AudioMeterChannel.CoreWritesAudioMetersAtAtLeast25Hz"
      ":AudioMeterCost.*")
    string(CONCAT COREVIDEO_REALTIME_TEST_FILTER ${COREVIDEO_REALTIME_TEST_FILTER})
    # Mac raster goldens (G4) are their own ctest, LABELS golden: they pin
    # Core Text output on the macOS they were generated on, so CI runners on
    # another macOS build run them advisory (`-LE "realtime|golden"`), while
    # the release ctest on the owner's Mac (plain `ctest`) blocks on them.
    # Registered only where the goldens are compiled: TestMain fails a filter
    # that matches nothing, so a stub Mac build must not list this entry.
    set(COREVIDEO_GOLDEN_TEST_FILTER "GraphicsRasterGolden.*")
    add_test(NAME corevideo-native-tests COMMAND "${CMAKE_BINARY_DIR}/corevideo-native-tests"
      "--gtest_filter=-${COREVIDEO_REALTIME_TEST_FILTER}:${COREVIDEO_GOLDEN_TEST_FILTER}")
    if(COREVIDEO_WITH_METAL AND NOT COREVIDEO_STUB AND COREVIDEO_ENABLE_DEV_ADAPTERS)
      add_test(NAME corevideo-native-tests-golden
        COMMAND "${CMAKE_BINARY_DIR}/corevideo-native-tests" "--gtest_filter=${COREVIDEO_GOLDEN_TEST_FILTER}")
      set_tests_properties(corevideo-native-tests-golden PROPERTIES LABELS golden TIMEOUT 600)
    endif()
    add_test(NAME corevideo-native-tests-realtime
      COMMAND "${CMAKE_BINARY_DIR}/corevideo-native-tests"
        "--gtest_filter=${COREVIDEO_REALTIME_TEST_FILTER}")
    set_tests_properties(corevideo-native-tests-realtime PROPERTIES
      LABELS realtime RUN_SERIAL TRUE TIMEOUT 900)
  else()
    add_test(NAME corevideo-native-tests COMMAND "${CMAKE_BINARY_DIR}/corevideo-native-tests")
  endif()
  # A stalled worker/teardown must fail with its last RUN marker, rather than
  # occupying a CI runner indefinitely. Normal sanitizer runs take ~3 minutes.
  set_tests_properties(corevideo-native-tests PROPERTIES TIMEOUT 900)
  add_test(NAME corevideo-native-tests-reject-empty-filter
    COMMAND "$<TARGET_FILE:corevideo-native-tests>"
      "--gtest_filter=NoCoreVideoTestShouldMatchThisFilter.*")
  set_tests_properties(corevideo-native-tests-reject-empty-filter PROPERTIES
    WILL_FAIL TRUE TIMEOUT 30)
  if(NOT GTest_FOUND)
    add_test(NAME corevideo-native-tests-list-without-running
      COMMAND "$<TARGET_FILE:corevideo-native-tests>" --gtest_list_tests
        "--gtest_filter=ContractParity.RequestManifestMatchesTheRpcDispatcher")
    set_tests_properties(corevideo-native-tests-list-without-running PROPERTIES
      PASS_REGULAR_EXPRESSION "ContractParity\\.RequestManifestMatchesTheRpcDispatcher"
      FAIL_REGULAR_EXPRESSION "\\[ RUN" TIMEOUT 30)
    add_test(NAME corevideo-native-tests-reject-unsupported-argument
      COMMAND "$<TARGET_FILE:corevideo-native-tests>" --gtest_repeet=2
        "--gtest_filter=ContractParity.RequestManifestMatchesTheRpcDispatcher")
    set_tests_properties(corevideo-native-tests-reject-unsupported-argument PROPERTIES
      WILL_FAIL TRUE TIMEOUT 30)
  endif()
  if(COREVIDEO_WITH_ZOOM)
    set_tests_properties(corevideo-native-tests PROPERTIES ENVIRONMENT "PATH=${COREVIDEO_ZOOM_SDK_ROOT}/bin;$ENV{PATH}")
  endif()
endif()

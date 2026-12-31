# CEF (Chromium Embedded Framework) for the Windows browser host
# (docs/superpowers/specs/2026-12-24-ograf-cef-design.md §8.1, §8.8;
# docs/superpowers/plans/2026-12-24-cef-browser-host-lane1.md Task 1).
#
# Pinned BINARY dependency: the CEF Standard Distribution for Windows x64.
# 158 replaced the 150 build the off-screen spike measured
# (docs/qa/2026-12-cef-osr-spike.md) for the v1.6.1 security release (owner
# ruling 2026-12-30; docs/reference/cef-updates.md). Fetched by exact URL and
# verified by SHA-256 (the CDN's .sha256 beside the archive; index.json
# publishes only SHA-1 b6d85537648a55226a158301d9f9668d3fd027fc, which matches
# too). From 158 the Standard Distribution is .tar.bz2, not .tar.xz. Nothing in
# the distribution is modified. Bump the version only on purpose: Chromium
# security fixes ship within 14 days (spec §8.8), and a bump changes both lines
# below and the CI cache key (.github/workflows/ci.yml reads them from here).
#
# Produces:
#   cvp_cef                    INTERFACE target: CEF include dir, libcef.lib
#                              (delay-loaded, so a missing runtime is a loud
#                              host error, not a loader dialog),
#                              libcef_dll_wrapper, and the compatibility
#                              manifest CEF requires (merged into the exe).
#   COREVIDEO_CEF_VERSION      the pinned CEF version string.
#   COREVIDEO_CEF_RUNTIME_DIR  the runtime files the host needs beside it:
#                              Release/* minus the link library and the
#                              bootstrap launchers, plus Resources/* with the
#                              en-US locale only (owner ruling 2026-12-25).
#   COREVIDEO_CEF_BOOTSTRAP_EXE  the distribution's console bootstrap
#                              (Release/bootstrapc.exe). With the Chromium
#                              sandbox on, the host target copies it beside its
#                              DLL as corevideo-browser-host.exe (OGraf lane 1
#                              Task 4).
#
# The wrapper is built with the project's MSVC runtime (CMake's
# MSVC_RUNTIME_LIBRARY, /MD by default), not CEF's default /MT, so it links
# into the same image as the rest of the host.
#
# Offline builds: point FETCHCONTENT_SOURCE_DIR_CVP_CEF at an unpacked copy of
# the same archive, or COREVIDEO_CEF_ARCHIVE at the archive itself (still
# checked against the SHA-256; CI uses this with a cached download).

include(FetchContent)

set(COREVIDEO_CEF_VERSION "158.0.7+g8900448+chromium-158.0.8127.108")
set(COREVIDEO_CEF_SHA256 "8053a019ecee15f7c0bb45bdd5d9a9b2176409fec18b47ce5679181f0ef92e53")
set(COREVIDEO_CEF_URL "https://cef-builds.spotifycdn.com/cef_binary_158.0.7%2Bg8900448%2Bchromium-158.0.8127.108_windows64.tar.bz2")
set(COREVIDEO_CEF_ARCHIVE "" CACHE FILEPATH
  "Local copy of the pinned CEF Standard Distribution archive (verified against the pinned SHA-256). Empty downloads it.")

if(COREVIDEO_CEF_ARCHIVE)
  if(NOT EXISTS "${COREVIDEO_CEF_ARCHIVE}")
    message(FATAL_ERROR "COREVIDEO_CEF_ARCHIVE does not exist: ${COREVIDEO_CEF_ARCHIVE}")
  endif()
  set(_cvp_cef_url "${COREVIDEO_CEF_ARCHIVE}")
else()
  set(_cvp_cef_url "${COREVIDEO_CEF_URL}")
endif()

FetchContent_Declare(cvp_cef
  URL "${_cvp_cef_url}"
  URL_HASH SHA256=${COREVIDEO_CEF_SHA256}
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR cvp-populate-only)
FetchContent_MakeAvailable(cvp_cef)
unset(_cvp_cef_url)

set(_cvp_cef_root "${cvp_cef_SOURCE_DIR}")
file(STRINGS "${_cvp_cef_root}/include/cef_version.h" _cvp_cef_version_line
  REGEX "^#define CEF_VERSION \"")
if(NOT _cvp_cef_version_line STREQUAL "#define CEF_VERSION \"${COREVIDEO_CEF_VERSION}\"")
  message(FATAL_ERROR "CEF at ${_cvp_cef_root} is not the pinned ${COREVIDEO_CEF_VERSION} (${_cvp_cef_version_line}).")
endif()
unset(_cvp_cef_version_line)

# CEF's own cmake helpers set flags for its wrapper and, under Ninja, clear the
# global CMAKE_CXX_FLAGS. Keep all of that inside this function's scope; only
# the results leave it.
function(_cvp_cef_add_wrapper cef_root)
  set(CEF_ROOT "${cef_root}")
  # Empty = no /MT from CEF; the target's MSVC_RUNTIME_LIBRARY decides below.
  set(CEF_RUNTIME_LIBRARY_FLAG "" CACHE STRING "CEF wrapper runtime flag (empty: the project's MSVC runtime)" FORCE)
  list(APPEND CMAKE_MODULE_PATH "${cef_root}/cmake")
  find_package(CEF REQUIRED)
  # /MP would use every core regardless of the caller's build parallelism.
  list(REMOVE_ITEM CEF_COMPILER_FLAGS /MP)
  add_subdirectory("${CEF_LIBCEF_DLL_WRAPPER_PATH}" "${CMAKE_BINARY_DIR}/_deps/cvp_cef-wrapper" EXCLUDE_FROM_ALL)
  if(DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
    set(runtime "${CMAKE_MSVC_RUNTIME_LIBRARY}")
  else()
    set(runtime "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
  endif()
  set_target_properties(libcef_dll_wrapper PROPERTIES MSVC_RUNTIME_LIBRARY "${runtime}")
  # CEF builds its wrapper against a pinned API version when the sandbox is on
  # (CEF_API_VERSION=CEF_API_VERSION_LAST from 158). The host must compile the
  # CEF headers with the same value, or wrapper and host see different classes.
  set(api_defines ${CEF_COMPILER_DEFINES})
  list(FILTER api_defines INCLUDE REGEX "^CEF_API_VERSION=")
  set(_cvp_cef_api_defines ${api_defines} PARENT_SCOPE)
  set(_cvp_cef_binary_files ${CEF_BINARY_FILES} PARENT_SCOPE)
  set(_cvp_cef_resource_files ${CEF_RESOURCE_FILES} PARENT_SCOPE)
endfunction()
_cvp_cef_add_wrapper("${_cvp_cef_root}")

# Every config links the Release libcef: the host never ships a Debug Chromium.
add_library(cvp_cef INTERFACE)
target_include_directories(cvp_cef INTERFACE "${_cvp_cef_root}")
target_link_libraries(cvp_cef INTERFACE
  libcef_dll_wrapper
  "${_cvp_cef_root}/Release/libcef.lib"
  delayimp)
target_compile_definitions(cvp_cef INTERFACE ${_cvp_cef_api_defines})
unset(_cvp_cef_api_defines)
target_link_options(cvp_cef INTERFACE /DELAYLOAD:libcef.dll)
target_sources(cvp_cef INTERFACE "${_cvp_cef_root}/tests/cefsimple/win/compatibility.manifest")

# Assemble the runtime directory from scratch on every configure, so a CEF bump
# or a changed file list never leaves a stale file behind that the package would
# ship and record (scripts/package-alpha.ps1 copies this folder as is).
# Locales: en-US only.
set(COREVIDEO_CEF_RUNTIME_DIR "${CMAKE_BINARY_DIR}/cef-runtime")
file(REMOVE_RECURSE "${COREVIDEO_CEF_RUNTIME_DIR}")
foreach(name IN LISTS _cvp_cef_binary_files)
  if(NOT EXISTS "${_cvp_cef_root}/Release/${name}")
    message(FATAL_ERROR "CEF runtime file missing from the distribution: Release/${name}")
  endif()
  file(COPY "${_cvp_cef_root}/Release/${name}" DESTINATION "${COREVIDEO_CEF_RUNTIME_DIR}")
endforeach()
foreach(name IN LISTS _cvp_cef_resource_files)
  if(name STREQUAL "locales")
    continue()
  endif()
  if(NOT EXISTS "${_cvp_cef_root}/Resources/${name}")
    message(FATAL_ERROR "CEF resource file missing from the distribution: Resources/${name}")
  endif()
  file(COPY "${_cvp_cef_root}/Resources/${name}" DESTINATION "${COREVIDEO_CEF_RUNTIME_DIR}")
endforeach()
file(COPY "${_cvp_cef_root}/Resources/locales/en-US.pak" DESTINATION "${COREVIDEO_CEF_RUNTIME_DIR}/locales")
set(COREVIDEO_CEF_BOOTSTRAP_EXE "${_cvp_cef_root}/Release/bootstrapc.exe")
if(NOT EXISTS "${COREVIDEO_CEF_BOOTSTRAP_EXE}")
  message(FATAL_ERROR "CEF console bootstrap missing from the distribution: ${COREVIDEO_CEF_BOOTSTRAP_EXE}")
endif()
unset(_cvp_cef_binary_files)
unset(_cvp_cef_resource_files)
unset(_cvp_cef_root)

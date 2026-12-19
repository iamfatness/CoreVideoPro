# CVP Remote video (WHIP/WebRTC publisher, docs/reference/remote-video-whip.md).
#
# Pinned SOURCE dependencies, fetched by exact tag/commit and verified by SHA-256
# (owner-approved 2026-12-19: libdatachannel with its bundled libjuice, usrsctp,
# libsrtp and plog; libopus). Nothing here is modified: libdatachannel is
# MPL-2.0 (file-level copyleft), so its files stay byte-identical to upstream and
# CoreVideo's own media handlers live in src/modules/ instead.
#
# DTLS needs a TLS library. libdatachannel supports OpenSSL, GnuTLS or Mbed TLS;
# none of them is fetched here. COREVIDEO_MBEDTLS_ROOT names an existing Mbed TLS
# 3.x install prefix (include/mbedtls + lib/cmake/MbedTLS). Without it the
# publisher compiles as an honest stub that refuses with "webrtc-unavailable".
#
# Offline builds: point FETCHCONTENT_SOURCE_DIR_<NAME> (CVP_LIBDATACHANNEL,
# CVP_LIBJUICE, CVP_LIBSRTP, CVP_USRSCTP, CVP_PLOG, CVP_OPUS) at unpacked copies
# of the same archives.

include(FetchContent)

set(COREVIDEO_MBEDTLS_ROOT "" CACHE PATH
  "Mbed TLS 3.x install prefix for libdatachannel's DTLS (include/mbedtls, lib/cmake/MbedTLS)")

set(COREVIDEO_HAS_WEBRTC 0)
if(NOT COREVIDEO_MBEDTLS_ROOT OR NOT EXISTS "${COREVIDEO_MBEDTLS_ROOT}/lib/cmake/MbedTLS")
  message(WARNING "COREVIDEO_WITH_WEBRTC: COREVIDEO_MBEDTLS_ROOT is not an Mbed TLS 3 install "
                  "('${COREVIDEO_MBEDTLS_ROOT}'). The WHIP publisher builds as a stub that refuses "
                  "with webrtc-unavailable.")
  return()
endif()
set(MbedTLS_DIR "${COREVIDEO_MBEDTLS_ROOT}/lib/cmake/MbedTLS" CACHE PATH "" FORCE)
find_package(MbedTLS 3 CONFIG REQUIRED)

# Archive URLs at exact revisions; hashes recorded 2026-12-19.
# libdatachannel v0.24.9 (tag object 1ee5046a9fce3b15ae0e694413e53c648571b54a).
FetchContent_Declare(cvp_libdatachannel
  URL https://github.com/paullouisageneau/libdatachannel/archive/refs/tags/v0.24.9.tar.gz
  URL_HASH SHA256=8ac109b6b490942d9b4852885f6269fd4718332069acf8b5c0339d935fa7f0fe
  SOURCE_SUBDIR cvp-populate-only)
# Its submodules at the commits v0.24.9 pins (deps/*).
FetchContent_Declare(cvp_libjuice
  URL https://github.com/paullouisageneau/libjuice/archive/9924b454794e00237192c799b7d07d9c7b00af2e.tar.gz
  URL_HASH SHA256=fae77ffe265e7d0634d70b19fe4d1b19de7268a2f89b48691a49768095f00338
  SOURCE_SUBDIR cvp-populate-only)
FetchContent_Declare(cvp_libsrtp
  URL https://github.com/cisco/libsrtp/archive/24b3bf8f19b6f5ab4cd2bcceb4f4064efca86fd5.tar.gz
  URL_HASH SHA256=063478e368d7cd13d04a908d152a46f90bfa728c4b324be6d413b0b92728207c
  SOURCE_SUBDIR cvp-populate-only)
FetchContent_Declare(cvp_usrsctp
  URL https://github.com/sctplab/usrsctp/archive/6a768c4618ca2442cfda21064075f84ff94c1863.tar.gz
  URL_HASH SHA256=ffa7076ee8b93d10a7048af9a45be38bf45f3b05cecfa4334c087120898be1ed
  SOURCE_SUBDIR cvp-populate-only)
FetchContent_Declare(cvp_plog
  URL https://github.com/SergiusTheBest/plog/archive/94899e0b926ac1b0f4750bfbd495167b4a6ae9ef.tar.gz
  URL_HASH SHA256=92a08bce559b5f28aa88d3fd9071567414b9f43a83fe2a05a6dd14f1da536072
  SOURCE_SUBDIR cvp-populate-only)
# libopus v1.5.2.
FetchContent_Declare(cvp_opus
  URL https://github.com/xiph/opus/archive/refs/tags/v1.5.2.tar.gz
  URL_HASH SHA256=9480e329e989f70d69886ded470c7f8cfe6c0667cc4196d4837ac9e668fb7404
  SOURCE_SUBDIR cvp-populate-only)
FetchContent_MakeAvailable(cvp_libdatachannel cvp_libjuice cvp_libsrtp cvp_usrsctp cvp_plog cvp_opus)

# libdatachannel expects its submodules under deps/. Copy the pinned trees in
# (the archive ships empty submodule directories), once per source change.
foreach(dep libjuice libsrtp usrsctp plog)
  set(dst "${cvp_libdatachannel_SOURCE_DIR}/deps/${dep}")
  if(NOT EXISTS "${dst}/CMakeLists.txt")
    file(REMOVE_RECURSE "${dst}")
    file(COPY "${cvp_${dep}_SOURCE_DIR}/" DESTINATION "${dst}")
  endif()
endforeach()

# Static, media only, no WebSocket (no nlohmann/json), no examples/tests.
set(BUILD_SHARED_LIBS OFF)
set(NO_WEBSOCKET ON CACHE BOOL "" FORCE)
set(NO_EXAMPLES ON CACHE BOOL "" FORCE)
set(NO_TESTS ON CACHE BOOL "" FORCE)
set(USE_MBEDTLS ON CACHE BOOL "" FORCE)
set(USE_GNUTLS OFF CACHE BOOL "" FORCE)
set(USE_NICE OFF CACHE BOOL "" FORCE)
# DTLS with Mbed TLS negotiates SRTP_AES128_CM_HMAC_SHA1_80 only, which libSRTP's
# built-in crypto implements: no crypto engine for libSRTP.
set(ENABLE_MBEDTLS OFF CACHE BOOL "" FORCE)
set(ENABLE_OPENSSL OFF CACHE BOOL "" FORCE)
set(LIBSRTP_TEST_APPS OFF CACHE BOOL "" FORCE)
# Upstream warnings are upstream's: never fail CoreVideo's build on them.
set(ENABLE_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
# libdatachannel's FindMbedTLS searches CMAKE_PREFIX_PATH (module mode).
list(APPEND CMAKE_PREFIX_PATH "${COREVIDEO_MBEDTLS_ROOT}")
set(BUILD_TESTING_SAVED ${BUILD_TESTING})
set(BUILD_TESTING OFF)
# plog's CMakeLists asks for CMake 3.0, which CMake 4 refuses without this.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
add_subdirectory("${cvp_libdatachannel_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/_deps/libdatachannel-build" EXCLUDE_FROM_ALL)

set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
add_subdirectory("${cvp_opus_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/_deps/opus-build" EXCLUDE_FROM_ALL)
unset(CMAKE_POLICY_VERSION_MINIMUM)
set(BUILD_TESTING ${BUILD_TESTING_SAVED})

set(COREVIDEO_HAS_WEBRTC 1)

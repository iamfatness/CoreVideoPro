// Verifies the core<->DLL shared-memory contract in-process: write an NV12 frame
// into the slot exactly as the publisher does (seqlock), then read it back with
// the DLL's SharedFrameReader. This covers the SHM layout + seqlock discipline
// that is otherwise only exercised when the Frame Server loads the DLL for real.
#include <gtest/gtest.h>

#if defined(_WIN32)
#include <windows.h>
#include "VirtualCameraTestDirectory.h"

#include <cstdlib>  // std::getenv, _putenv_s
#include <cstring>
#include <string>
#include <vector>
#include <fstream>
#include <iterator>
#include <thread>
#include <array>
#include <latch>
#if COREVIDEO_WITH_VIRTUALCAM
#include <mfapi.h>
#include <mfidl.h>
#include <wrl/client.h>
#endif

#include "SharedFrameReader.h"  // native/virtualcam-dll (on the test include path)
#include "modules/VirtualCameraPublisher.h"
#include "modules/VirtualCameraReadRetry.h"
#include "modules/VirtualCameraShm.h"
#include "modules/VirtualCameraHistory.h"
#include "modules/VirtualCameraQaShmOnly.h"
#include "modules/VirtualCameraCorrelationMapping.h"
#include <chrono>

using corevideo::modules::VirtualCameraShmHeader;
using corevideo::modules::kVirtualCameraMagic;
using corevideo::modules::mapVirtualCameraShmView;
using corevideo::modules::openVirtualCameraShmFile;
using corevideo::modules::virtualCameraShmFilePath;
using corevideo::modules::virtualCameraShmSize;
using corevideo::virtualcam::SharedFrameReader;

namespace {

// THIS SUITE NEVER TOUCHES THE PRODUCTION SLOT. Every test below unlinks the
// slot file for isolation, and until 2026-09-20 that was the PRODUCTION path:
// running the suite while CoreVideo Pro was live unlinked the very file the
// core's publisher was writing into (FILE_SHARE_DELETE lets a delete succeed
// under an open writer). The core kept publishing into the orphaned file object
// and reported healthy, while the Frame Server reader got ERROR_FILE_NOT_FOUND
// on the path and served the standby slate - the operator's virtual camera
// showed a grey bar in Zoom until they toggled it off and on. So the whole
// process is redirected ONCE, at static-initialization time (before main, so
// before any test in this binary can run — the in-house gtest shim has no test
// environments), to a private temp directory via COREVIDEO_VCAM_SHM_DIR, which
// virtualCameraShmDir() honors. The DLL's SharedFrameReader and the real
// publisher both resolve the path through that one helper, so the redirect
// covers every writer and reader in this binary.
struct VcamShmTestIsolation {
  corevideo::test::VirtualCameraTestDirectory directory;
  std::string dir = directory.path();
  bool armed = false;

  VcamShmTestIsolation() {
    if (!directory.ready()) fail(directory.stage(), directory.error());
    const int error = _putenv_s("COREVIDEO_VCAM_SHM_DIR", dir.c_str());
    if (error != 0) fail("environment-override", static_cast<DWORD>(error));
    armed = virtualCameraShmFilePath() == dir + "\\vcam-frame.shm";
    if (!armed) fail("resolved-path", ERROR_INVALID_NAME);
  }
  [[noreturn]] void fail(const char* stage, DWORD error) const {
    std::fprintf(stderr, "[vcam-test-isolation] setup failed stage=%s code=%lu path=%s\n",
        stage, static_cast<unsigned long>(error), dir.c_str());
    std::fflush(stderr);
    // Stop before ANY test can open a slot. Never continue with a production
    // fallback when the redirect or private-directory setup failed.
    std::exit(2);
  }
  // Keep the override armed through static teardown too; it dies with this
  // process. Clearing it here would reintroduce the production fallback.
};

const VcamShmTestIsolation kVcamShmTestIsolation;

std::string productionVirtualCameraShmFilePath() {
  const char* pd = std::getenv("ProgramData");
  std::string root = (pd != nullptr && *pd != '\0') ? std::string(pd) : std::string("C:\\ProgramData");
  return root + "\\CoreVideoPro\\vcam-frame.shm";
}

// Minimal writer mirroring WindowsVirtualCameraPublisher's slot format
// (file-backed on %ProgramData%, exactly as the real publisher does it).
struct ShmWriter {
  HANDLE file = INVALID_HANDLE_VALUE;
  HANDLE mapping = nullptr;
  void* view = nullptr;
  VirtualCameraShmHeader* header = nullptr;
  bool deleteOnClose = true;
  std::unique_ptr<corevideo::modules::VirtualCameraHistoryWriter> history;

  bool retainPublications() {
    history = std::make_unique<corevideo::modules::VirtualCameraHistoryWriter>();
    return history->start(file);
  }

  bool open() {
    if (!kVcamShmTestIsolation.armed || virtualCameraShmFilePath() != kVcamShmTestIsolation.dir + "\\vcam-frame.shm") return false;
    corevideo::modules::VirtualCameraCorrelationMapping invalidateOldCorrelation;
    invalidateOldCorrelation.start(false);
    file = openVirtualCameraShmFile(/*writer=*/true);
    if (file == INVALID_HANDLE_VALUE) return false;
    view = mapVirtualCameraShmView(file, /*writer=*/true, &mapping);
    if (view == nullptr) return false;
    header = static_cast<VirtualCameraShmHeader*>(view);
    // Mirror WindowsVirtualCameraPublisher::start(): the file is REUSED across
    // runs, so re-init under the seqlock, continuing FORWARD from any prior seq
    // (never back to 0 - a reader from the prior run must see a CHANGED seq).
    header->seq = header->seq | 1u;  // odd: writing
    header->byteLen = 0;
    header->frameNumber = 0;
    header->magic = kVirtualCameraMagic;
    header->seq = (header->seq | 1u) + 1u;  // even = complete
    return true;
  }

  void write(const std::vector<std::uint8_t>& nv12, int w, int h) {
    auto* payload = static_cast<std::uint8_t*>(view) + sizeof(VirtualCameraShmHeader);
    header->seq = header->seq + 1;  // odd
    std::memcpy(payload, nv12.data(), nv12.size());
    header->width = w;
    header->height = h;
    header->byteLen = static_cast<std::uint32_t>(nv12.size());
    header->frameNumber += 1;
    if (history) history->publish(nv12.data(), w, h, header->frameNumber,
        (header->seq | 1u) + 1u, header->frameNumber, 1);
    header->seq = header->seq + 1;  // even
  }

  void closeHandles() {
    history.reset();
    if (view) UnmapViewOfFile(view);
    if (mapping) CloseHandle(mapping);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    view = nullptr;
    mapping = nullptr;
    file = INVALID_HANDLE_VALUE;
    header = nullptr;
  }

  ~ShmWriter() {
    closeHandles();
    if (deleteOnClose) {
      const auto cleanup = kVcamShmTestIsolation.directory.remove("vcam-frame.shm");
      if (!cleanup.ok) corevideo::test::VirtualCameraTestDirectory::report(cleanup);
    }
  }
};

int deniedCleanupCalls = 0;
BOOL WINAPI denyTestCleanup(LPCSTR) {
  ++deniedCleanupCalls;
  SetLastError(ERROR_ACCESS_DENIED);
  return FALSE;
}

}  // namespace

TEST(VirtualCameraShmRoundtrip, PrivateDirectoryCanDeleteBackingFilesUnderAModifyOnlyParent) {
  struct Parent {
    std::string path = kVcamShmTestIsolation.dir + "\\modify-only-parent";
    bool created = false;
    ~Parent() {
      if (created && !RemoveDirectoryA(path.c_str()))
        std::fprintf(stderr, "[vcam-test-cleanup] restricted-parent win32=%lu path=%s\n",
            static_cast<unsigned long>(GetLastError()), path.c_str());
    }
  } parent;
  // Generic read/write/execute + DELETE is Modify, without FILE_DELETE_CHILD.
  corevideo::test::VcamTestDirectorySecurity security(L"GRGWGXSD");
  ASSERT_NE(security.descriptor, nullptr) << security.error;
  SECURITY_ATTRIBUTES attributes{static_cast<DWORD>(sizeof(SECURITY_ATTRIBUTES)), security.descriptor, FALSE};
  ASSERT_TRUE(CreateDirectoryA(parent.path.c_str(), &attributes)) << GetLastError();
  parent.created = true;
  HANDLE denied = CreateFileA(parent.path.c_str(), FILE_DELETE_CHILD, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
      nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  const DWORD deniedError = denied == INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
  if (denied != INVALID_HANDLE_VALUE) CloseHandle(denied);
  ASSERT_EQ(denied, INVALID_HANDLE_VALUE) << "The regression parent unexpectedly allows delete-child.";
  ASSERT_EQ(deniedError, static_cast<DWORD>(ERROR_ACCESS_DENIED));
  {
    corevideo::test::VirtualCameraTestDirectory child(parent.path);
    ASSERT_TRUE(child.ready()) << child.stage() << ": " << child.error();
    const auto filePath = child.path() + "\\vcam-frame.shm";
    HANDLE file = openVirtualCameraShmFile(true, filePath);
    ASSERT_NE(file, INVALID_HANDLE_VALUE);
    CloseHandle(file);
    const auto cleanup = child.remove("vcam-frame.shm");
    ASSERT_TRUE(cleanup.ok) << "DeleteFileA win32=" << cleanup.error << " path=" << cleanup.path;
    EXPECT_EQ(GetFileAttributesA(filePath.c_str()), INVALID_FILE_ATTRIBUTES);
    EXPECT_EQ(GetLastError(), static_cast<DWORD>(ERROR_FILE_NOT_FOUND));
  }
  EXPECT_EQ(virtualCameraShmFilePath(), kVcamShmTestIsolation.dir + "\\vcam-frame.shm");
}

TEST(VirtualCameraShmRoundtrip, CleanupReportsTheActualWin32Failure) {
  deniedCleanupCalls = 0;
  const auto cleanup = kVcamShmTestIsolation.directory.remove("vcam-frame.shm", &denyTestCleanup);
  EXPECT_FALSE(cleanup.ok);
  EXPECT_EQ(cleanup.error, static_cast<DWORD>(ERROR_ACCESS_DENIED));
  EXPECT_EQ(cleanup.path, virtualCameraShmFilePath());
  EXPECT_EQ(deniedCleanupCalls, 1);
}

TEST(VirtualCameraShmRoundtrip, CleanupRejectsNamesOutsideThePrivateSlots) {
  deniedCleanupCalls = 0;
  const auto cleanup = kVcamShmTestIsolation.directory.remove("..\\vcam-frame.shm", &denyTestCleanup);
  EXPECT_FALSE(cleanup.ok);
  EXPECT_EQ(cleanup.error, static_cast<DWORD>(ERROR_INVALID_NAME));
  EXPECT_EQ(deniedCleanupCalls, 0);
}

TEST(VirtualCameraShmRoundtrip, FailedDirectorySetupDoesNotChangeTheProcessRedirect) {
  const auto before = virtualCameraShmFilePath();
  corevideo::test::VirtualCameraTestDirectory failed(kVcamShmTestIsolation.dir + "\\absent-parent");
  EXPECT_FALSE(failed.ready());
  EXPECT_EQ(failed.error(), static_cast<DWORD>(ERROR_PATH_NOT_FOUND));
  EXPECT_EQ(virtualCameraShmFilePath(), before);
}

TEST(VirtualCameraShmRoundtrip, PublicationPhaseCrossingRetainsTheNextPicture) {
  ShmWriter writer; ASSERT_TRUE(writer.open()); ASSERT_TRUE(writer.retainPublications());
  std::vector<uint8_t> pixels(64 * 36 * 3 / 2, 1), out;
  SharedFrameReader reader; int width = 0, height = 0;
  writer.write(pixels, 64, 36); ASSERT_TRUE(reader.readLatest(out, width, height));
  EXPECT_EQ(out[0], 1);
  // The producer crosses the consumer's phase once. Every picture was
  // published; latest-only consumption nevertheless loses picture two.
  pixels[0] = 2; writer.write(pixels, 64, 36);
  pixels[0] = 3; writer.write(pixels, 64, 36);
  ASSERT_TRUE(reader.readLatest(out, width, height)); EXPECT_EQ(out[0], 2);
  ASSERT_TRUE(reader.readLatest(out, width, height)); EXPECT_EQ(out[0], 3);
  EXPECT_EQ(reader.evidence().historyRetainedReads, 1u);
  EXPECT_EQ(reader.evidence().historyOverflows, 0u);
}

TEST(VirtualCameraShmRoundtrip, RetainedPublicationOverflowIsExplicitAndBounded) {
  ShmWriter writer; ASSERT_TRUE(writer.open()); ASSERT_TRUE(writer.retainPublications());
  std::vector<uint8_t> pixels(64 * 36 * 3 / 2, 1), out;
  SharedFrameReader reader; int width = 0, height = 0;
  writer.write(pixels, 64, 36); ASSERT_TRUE(reader.readLatest(out, width, height));
  for (int i = 2; i <= 7; ++i) { pixels[0] = i; writer.write(pixels, 64, 36); }
  ASSERT_TRUE(reader.readLatest(out, width, height)); EXPECT_EQ(out[0], 7);
  EXPECT_EQ(reader.evidence().historyOverflows, 1u);
  EXPECT_EQ(reader.evidence().historySkippedPublications, 5u);
  EXPECT_EQ(reader.evidence().unobservedProgramFrames, 5u);
  EXPECT_FALSE(reader.readLatest(out, width, height)); // No unbounded replay.
}

TEST(VirtualCameraShmRoundtrip, RetainedReaderCannotAdvanceWithoutItsPayloadCopyBudget) {
  ShmWriter writer; ASSERT_TRUE(writer.open()); ASSERT_TRUE(writer.retainPublications());
  std::vector<uint8_t> pixels(64 * 36 * 3 / 2, 1), out;
  SharedFrameReader reader; int width = 0, height = 0;
  writer.write(pixels, 64, 36); ASSERT_TRUE(reader.readLatest(out, width, height));
  pixels[0] = 2; writer.write(pixels, 64, 36); pixels[0] = 3; writer.write(pixels, 64, 36);
  unsigned budget = 0;
  EXPECT_FALSE(reader.readLatest(out, width, height, true, &budget));
  EXPECT_EQ(reader.evidence().copyBudgetExhaustions, 1u);
  EXPECT_EQ(reader.evidence().lastPublication, 1u);
  budget = 1; ASSERT_TRUE(reader.readLatest(out, width, height, true, &budget));
  EXPECT_EQ(budget, 0u); EXPECT_EQ(out[0], 2);
}

TEST(VirtualCameraShmRoundtrip, RetainedReaderFencesRestartOnTheSameBackingFile) {
  ShmWriter writer; ASSERT_TRUE(writer.open()); ASSERT_TRUE(writer.retainPublications());
  std::vector<uint8_t> pixels(64 * 36 * 3 / 2, 1), out;
  SharedFrameReader reader; int width = 0, height = 0;
  writer.write(pixels, 64, 36); ASSERT_TRUE(reader.readLatest(out, width, height));
  const auto oldEpoch = reader.evidence().lastEpochHigh;
  writer.header->seq |= 1u; writer.header->frameNumber = 0;
  ASSERT_TRUE(writer.history->start(writer.file));
  writer.header->seq = (writer.header->seq | 1u) + 1u;
  pixels[0] = 9; writer.write(pixels, 64, 36);
  ASSERT_TRUE(reader.readLatest(out, width, height)); EXPECT_EQ(out[0], 9);
  EXPECT_NE(reader.evidence().lastEpochHigh, oldEpoch);
  EXPECT_EQ(reader.evidence().programEpochChanges, 1u);
  EXPECT_EQ(reader.evidence().historyOverflows, 0u);
}

TEST(VirtualCameraShmRoundtrip, AnOlderPublisherCannotServeStaleRetainedPictures) {
  ShmWriter writer; ASSERT_TRUE(writer.open()); ASSERT_TRUE(writer.retainPublications());
  std::vector<uint8_t> pixels(64 * 36 * 3 / 2, 1), out;
  SharedFrameReader reader; int width = 0, height = 0;
  writer.write(pixels, 64, 36); ASSERT_TRUE(reader.readLatest(out, width, height));
  pixels[0] = 2; writer.write(pixels, 64, 36); pixels[0] = 3; writer.write(pixels, 64, 36);
  // Simulate an interrupted history writer, then an older publisher resuming
  // on the same legacy file without knowing that the sidecar exists.
  auto staleHistory = std::move(writer.history);
  pixels[0] = 4; writer.write(pixels, 64, 36);
  ASSERT_TRUE(reader.readLatest(out, width, height)); EXPECT_EQ(out[0], 4);
  EXPECT_EQ(reader.evidence().historyReads, 1u);
  EXPECT_FALSE(reader.evidence().programIdentityVerified);
}

TEST(VirtualCameraShmRoundtrip, AForeignPixelFileCannotAuthorizeRetainedPictures) {
  ShmWriter writer; ASSERT_TRUE(writer.open()); ASSERT_TRUE(writer.retainPublications());
  std::vector<uint8_t> pixels(64 * 36 * 3 / 2, 1), out;
  SharedFrameReader reader; int width = 0, height = 0;
  writer.write(pixels, 64, 36); ASSERT_TRUE(reader.readLatest(out, width, height));
  pixels[0] = 2; writer.write(pixels, 64, 36); pixels[0] = 3; writer.write(pixels, 64, 36);
  corevideo::modules::CameraHistoryMapping mapping; ASSERT_TRUE(mapping.open(true));
  auto* header = static_cast<corevideo::modules::CameraHistoryHeader*>(mapping.view);
  header->sequence |= 1u; MemoryBarrier(); ++header->pixelFileIdentity;
  MemoryBarrier(); header->sequence = (header->sequence | 1u) + 1u;
  ASSERT_TRUE(reader.readLatest(out, width, height)); EXPECT_EQ(out[0], 3);
  EXPECT_EQ(reader.evidence().historyReads, 1u);
  EXPECT_FALSE(reader.evidence().programIdentityVerified);
}

TEST(VirtualCameraShmRoundtrip, AnAbandonedOddHistoryCannotFreezeAnOlderPublisher) {
  ShmWriter writer; ASSERT_TRUE(writer.open()); ASSERT_TRUE(writer.retainPublications());
  std::vector<uint8_t> pixels(64 * 36 * 3 / 2, 1), out;
  SharedFrameReader reader; int width = 0, height = 0;
  writer.write(pixels, 64, 36); ASSERT_TRUE(reader.readLatest(out, width, height));
  auto staleHistory = std::move(writer.history);
  corevideo::modules::CameraHistoryMapping mapping; ASSERT_TRUE(mapping.open(true));
  static_cast<corevideo::modules::CameraHistoryHeader*>(mapping.view)->sequence |= 1u;
  pixels[0] = 2; writer.write(pixels, 64, 36);
  ASSERT_TRUE(reader.readLatest(out, width, height)); EXPECT_EQ(out[0], 2);
  EXPECT_EQ(reader.evidence().historyReads, 1u);
}

// REGRESSION (2026-09-20 incident, see VcamShmTestIsolation above): with the
// isolation environment armed, the slot path every test in this binary resolves
// - and therefore every DeleteFileA below - must live under the private test
// directory, never at the production %ProgramData% path the live app publishes
// to. Fails when virtualCameraShmDir() ignores COREVIDEO_VCAM_SHM_DIR.
TEST(VirtualCameraShmRoundtrip, TheSuiteNeverResolvesTheProductionSlotPath) {
  ASSERT_TRUE(kVcamShmTestIsolation.armed);
  ASSERT_TRUE(kVcamShmTestIsolation.directory.ready());
  const auto attributes = GetFileAttributesA(kVcamShmTestIsolation.dir.c_str());
  ASSERT_NE(attributes, INVALID_FILE_ATTRIBUTES);
  EXPECT_EQ(attributes & FILE_ATTRIBUTE_REPARSE_POINT, 0u);
  const std::string resolved = virtualCameraShmFilePath();
  EXPECT_NE(resolved, productionVirtualCameraShmFilePath())
      << "the test suite resolved the PRODUCTION vcam slot; running it would "
         "unlink the file a live CoreVideo Pro is publishing into";
  EXPECT_EQ(resolved, kVcamShmTestIsolation.dir + "\\vcam-frame.shm")
      << "COREVIDEO_VCAM_SHM_DIR is not honored by virtualCameraShmDir()";
}

TEST(VirtualCameraShmRoundtrip, ReadsBackTheFrameTheWriterPublished) {
  ShmWriter writer;
  ASSERT_TRUE(writer.open());

  const int w = 64, h = 36;
  std::vector<std::uint8_t> frame(static_cast<size_t>(w) * h * 3 / 2);
  for (size_t i = 0; i < frame.size(); ++i) {
    frame[i] = static_cast<std::uint8_t>(i * 7 + 3);  // deterministic pattern
  }
  writer.write(frame, w, h);

  SharedFrameReader reader;
  std::vector<std::uint8_t> out;
  int rw = 0, rh = 0;
  ASSERT_TRUE(reader.readLatest(out, rw, rh));
  EXPECT_EQ(reader.evidence().lastPublication, 1u);
  EXPECT_EQ(reader.evidence().lastSequence, writer.header->seq);
  EXPECT_EQ(rw, w);
  EXPECT_EQ(rh, h);
  EXPECT_EQ(out, frame);
}

TEST(VirtualCameraShmRoundtrip, EvidenceSeparatesUnchangedContentFromAnInProgressWrite) {
  using Result = corevideo::modules::VirtualCameraReadResult;
  ShmWriter writer;
  ASSERT_TRUE(writer.open());
  std::vector<std::uint8_t> frame(64 * 36 * 3 / 2, 42), out;
  writer.write(frame, 64, 36);
  SharedFrameReader reader;
  int w = 0, h = 0;
  ASSERT_TRUE(reader.readLatest(out, w, h));
  EXPECT_FALSE(reader.readLatest(out, w, h));
  EXPECT_EQ(reader.evidence().lastResult, Result::Unchanged);
  ++writer.header->seq; // odd: a write is in progress; do not invent an identity
  writer.header->frameNumber = 99;
  EXPECT_FALSE(reader.readLatest(out, w, h));
  EXPECT_EQ(reader.evidence().lastResult, Result::Contended);
  EXPECT_EQ(reader.evidence().lastPublication, 1u);
  ++writer.header->seq; // complete: the same payload now has publication 99
  ASSERT_TRUE(reader.readLatest(out, w, h));
  EXPECT_EQ(reader.evidence().lastPublication, 99u);
  EXPECT_EQ(reader.evidence().count(Result::Fresh), 2u);
  EXPECT_EQ(reader.evidence().count(Result::Unchanged), 1u);
  EXPECT_EQ(reader.evidence().count(Result::Contended), 1u);
}

TEST(VirtualCameraShmRoundtrip, EvidenceSeparatesInvalidHeaderFromUninitializedMapping) {
  using Result = corevideo::modules::VirtualCameraReadResult;
  ShmWriter writer;
  ASSERT_TRUE(writer.open());
  SharedFrameReader reader;
  std::vector<std::uint8_t> out;
  int w = 0, h = 0;
  EXPECT_FALSE(reader.readLatest(out, w, h)); // writer has not provided pixels
  EXPECT_EQ(reader.evidence().lastResult, Result::InvalidHeader);
  writer.header->magic = 0;
  EXPECT_FALSE(reader.readLatest(out, w, h));
  EXPECT_EQ(reader.evidence().lastResult, Result::Uninitialized);
  EXPECT_FALSE(reader.evidence().identityObserved);
}

TEST(VirtualCameraShmRoundtrip, PublicationWaitSharesOnePayloadCopyBudgetAcrossRetries) {
  ShmWriter writer;
  ASSERT_TRUE(writer.open());
  std::vector<std::uint8_t> pixels(64 * 36 * 3 / 2, 42), out;
  writer.write(pixels, 64, 36);
  SharedFrameReader reader;
  int w = 0, h = 0;
  unsigned budget = 2;
  ++writer.header->seq; // Header polling during a write consumes no payload budget.
  EXPECT_FALSE(reader.readLatest(out, w, h, false, &budget));
  EXPECT_EQ(budget, 2u);
  ++writer.header->seq;
  EXPECT_TRUE(reader.readLatest(out, w, h, false, &budget));
  EXPECT_EQ(budget, 1u);
  EXPECT_FALSE(reader.readLatest(out, w, h, false, &budget));
  EXPECT_EQ(budget, 1u);
  writer.write(pixels, 64, 36);
  budget = 0;
  EXPECT_FALSE(reader.readLatest(out, w, h, false, &budget));
  EXPECT_EQ(reader.evidence().lastResult, corevideo::modules::VirtualCameraReadResult::Contended);
}

TEST(VirtualCameraShmRoundtrip, OriginalDeadlineWaitRecoversActualOddMappedPublication) {
  using namespace corevideo::modules;
  ShmWriter writer;
  ASSERT_TRUE(writer.open());
  std::vector<uint8_t> pixels(1920 * 1080 * 3 / 2, 42), out;
  writer.write(pixels, 1920, 1080);
  SharedFrameReader reader;
  int w = 0, h = 0; unsigned budget = 2, retries = 0; int64_t now = 0;
  ++writer.header->seq;
  const auto read = [&](bool reopen) {
    reader.readLatest(out, w, h, reopen, &budget);
    return reader.evidence().lastResult;
  };
  // Exact same mapped write window: the immediate negative control cannot
  // obtain pixels; the bounded wait succeeds only when the writer completes.
  EXPECT_FALSE(readCameraUntilDeadline(read, [&] { return now; },
      [&](int64_t) { return false; }, false, retries, 2000));
  EXPECT_EQ(reader.evidence().writerActiveObservations, 2u);
  EXPECT_EQ(budget, 2u);
  EXPECT_TRUE(readCameraUntilDeadline(read, [&] { return now; }, [&](int64_t) {
    now += 250;
    ++writer.header->seq; // controlled publisher completes while yielding
    return true;
  }, true, retries, 2000));
  EXPECT_EQ(retries, 1u); EXPECT_EQ(budget, 1u);
  EXPECT_EQ(out, pixels); EXPECT_EQ(w, 1920); EXPECT_EQ(h, 1080);
  EXPECT_EQ(reader.evidence().changedDuringCopy, 0u);
}

#if COREVIDEO_WITH_VIRTUALCAM
// Load this build's DLL directly. No camera registration or Frame Server restart;
// both pixels and diagnostics remain in the isolated per-test-process directory.
TEST(VirtualCameraShmRoundtrip, RealDllCountsEmittedFreshHeldAndSlateSamples) {
  using Microsoft::WRL::ComPtr;
  struct Session {
    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT mf = MFStartup(MF_VERSION);
    HMODULE dll = nullptr;
    ComPtr<IMFMediaSource> source;
    ~Session() {
      if (source) { source->Shutdown(); source.Reset(); }
      if (dll) FreeLibrary(dll);
      if (SUCCEEDED(mf)) MFShutdown();
      if (SUCCEEDED(com)) CoUninitialize();
    }
  } session;
  ASSERT_TRUE(SUCCEEDED(session.mf));
  ShmWriter writer;
  ASSERT_TRUE(writer.open());
  // Leave a stopped publisher's history file for the DLL to map on its first
  // read. The first phase uses the legacy slot until history starts below.
  // Creating the file late would make that transition depend on the reader's
  // one-second retry interval for missing history files.
  {
    corevideo::modules::VirtualCameraHistoryWriter stoppedHistory;
    ASSERT_TRUE(stoppedHistory.start(writer.file));
  }
  std::vector<std::uint8_t> pixels(1920 * 1080 * 3 / 2, 42);
  writer.write(pixels, 1920, 1080);
  const auto logPath = corevideo::modules::virtualCameraShmDir() + "\\vcam-serve.log";
  const auto logOffset = [&] {
    std::ifstream before(logPath, std::ios::binary | std::ios::ate);
    return before ? static_cast<std::streamoff>(before.tellg()) : std::streamoff{0};
  }();
  session.dll = LoadLibraryA(COREVIDEO_VCAM_DLL_PATH);
  ASSERT_NE(session.dll, nullptr);
  using GetFactory = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, void**);
  const auto getFactory = reinterpret_cast<GetFactory>(GetProcAddress(session.dll, "DllGetClassObject"));
  ASSERT_NE(getFactory, nullptr);
  CLSID clsid{};
  ASSERT_TRUE(SUCCEEDED(CLSIDFromString(L"{8B4B2C9E-2C4A-4E1D-9C7A-CDEF01234567}", &clsid)));
  ComPtr<IClassFactory> factory;
  ASSERT_TRUE(SUCCEEDED(getFactory(clsid, IID_PPV_ARGS(&factory))));
  ComPtr<IMFActivate> activate;
  ASSERT_TRUE(SUCCEEDED(factory->CreateInstance(nullptr, IID_PPV_ARGS(&activate))));
  ASSERT_TRUE(SUCCEEDED(activate->ActivateObject(IID_PPV_ARGS(&session.source))));
  ComPtr<IMFPresentationDescriptor> descriptor;
  ASSERT_TRUE(SUCCEEDED(session.source->CreatePresentationDescriptor(&descriptor)));
  PROPVARIANT start{};
  ASSERT_TRUE(SUCCEEDED(session.source->Start(descriptor.Get(), nullptr, &start)));
  ComPtr<IMFMediaEvent> announcement;
  ASSERT_TRUE(SUCCEEDED(session.source->GetEvent(MF_EVENT_FLAG_NO_WAIT, &announcement)));
  PROPVARIANT value{};
  ASSERT_TRUE(SUCCEEDED(announcement->GetValue(&value)));
  ComPtr<IMFMediaStream> stream;
  const auto streamHr = value.punkVal->QueryInterface(IID_PPV_ARGS(&stream));
  PropVariantClear(&value);
  ASSERT_TRUE(SUCCEEDED(streamHr));
  // A receiver of the actual MF samples, including their pixels and PTS. A
  // queued event or a publication counter alone is not receiver evidence.
  LONGLONG lastPts = -1;
  auto receive = [&]() -> int {
    if (FAILED(stream->RequestSample(nullptr))) return -1;
    for (int eventIndex = 0; eventIndex < 3; ++eventIndex) {
      ComPtr<IMFMediaEvent> event;
      if (FAILED(stream->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event))) return -1;
      MediaEventType type{};
      if (FAILED(event->GetType(&type))) return -1;
      if (type != MEMediaSample) continue;
      PROPVARIANT payload{};
      if (FAILED(event->GetValue(&payload))) return -1;
      ComPtr<IMFSample> sample;
      const auto hr = payload.punkVal ? payload.punkVal->QueryInterface(IID_PPV_ARGS(&sample)) : E_FAIL;
      PropVariantClear(&payload);
      if (FAILED(hr)) return -1;
      LONGLONG pts = 0;
      if (FAILED(sample->GetSampleTime(&pts)) || pts <= lastPts) return -1;
      lastPts = pts;
      ComPtr<IMFMediaBuffer> buffer;
      if (FAILED(sample->ConvertToContiguousBuffer(&buffer))) return -1;
      BYTE* data = nullptr;
      DWORD length = 0;
      if (FAILED(buffer->Lock(&data, nullptr, &length))) return -1;
      const int observed = length == pixels.size() ? data[0] : -1;
      buffer->Unlock();
      return observed;
    }
    return -1;
  };
  for (int i = 0; i < 61; ++i) {
    const int observed = receive();
    ASSERT_GE(observed, 0);
    if (i <= 30) EXPECT_EQ(observed, 42);
  }
  // Delivery must not wait for diagnostic disk writes. Observe the asynchronous
  // log with a bounded wait and read sharing that cannot deny its append opens.
  const auto waitForLog = [&](const char* expected) {
    const auto deadline = GetTickCount64() + 2000;
    std::string text;
    do {
      HANDLE file = CreateFileA(logPath.c_str(), GENERIC_READ,
          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
      if (file != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER offset; offset.QuadPart = static_cast<LONGLONG>(logOffset);
        SetFilePointerEx(file, offset, nullptr, FILE_BEGIN);
        text.resize(256 * 1024); DWORD read = 0;
        if (!ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &read, nullptr)) read = 0;
        text.resize(read); CloseHandle(file);
        if (text.find(expected) != std::string::npos) break;
      }
      Sleep(5);
    } while (GetTickCount64() < deadline);
    return text;
  };
  const auto emittedLog = waitForLog("emitted=61 fresh=1 held=30 slate=30 failed=0");
  EXPECT_NE(emittedLog.find("emitted=61 fresh=1 held=30 slate=30 failed=0"), std::string::npos) << emittedLog;
  const auto emittedRecord = emittedLog.rfind("[vcam-delivery-v2]");
  ASSERT_NE(emittedRecord, std::string::npos);
  const auto emittedLine = emittedLog.substr(emittedRecord);
  EXPECT_NE(emittedLine.find("readFresh=1 unchanged="), std::string::npos);
  const auto unchanged = emittedLine.find(" unchanged=");
  ASSERT_NE(unchanged, std::string::npos);
  // Default bounded retries may observe the same publication more than once
  // per request. The exact emitted fresh/held/slate counts remain strict above.
  EXPECT_GE(std::stoull(emittedLine.substr(unchanged + 11)), 60u);
  EXPECT_NE(emittedLine.find(" contended=0 "), std::string::npos);
  EXPECT_NE(emittedLog.find("programIdentityVerified=0 receiverVerified=0"), std::string::npos);
  // Resume with a changing synthetic identity. This catches held/duplicated
  // sample contents despite successful requests and advancing event counters.
  corevideo::modules::VirtualCameraCorrelationMapping trace;
  trace.start(true, writer.file);
  for (int identity = 60; identity < 180; ++identity) {
    pixels[0] = static_cast<uint8_t>(identity);
    trace.begin();
    writer.write(pixels, 1920, 1080);
    trace.finish(writer.header->seq, writer.header->frameNumber, identity, identity * 166666LL);
    EXPECT_EQ(receive(), identity);
  }
  const auto correlationText = waitForLog("lastProgramSequence=179");
  EXPECT_NE(correlationText.find("programIdentityVerified=1 receiverVerified=0 correlatedReads=120 uncorrelatedReads=1"), std::string::npos) << correlationText;
  EXPECT_NE(correlationText.find("lastProgramSequence=179"), std::string::npos) << correlationText;
  // A correctly correlated read with the wrong negotiated dimensions is NOT
  // the frame emitted by MF. Hold the prior pixels and their prior identity.
  for (int identity = 180; identity < 239; ++identity) {
    pixels[0] = static_cast<uint8_t>(identity);
    trace.begin(); writer.write(pixels, 1920, 1080);
    trace.finish(writer.header->seq, writer.header->frameNumber, identity, identity * 166666LL);
    EXPECT_EQ(receive(), identity);
  }
  trace.begin();
  writer.write(std::vector<uint8_t>(8 * 8 * 3 / 2, 200), 8, 8);
  trace.finish(writer.header->seq, writer.header->frameNumber, 999, 999 * 166666LL);
  EXPECT_EQ(receive(), 238);
  const auto mismatchText = waitForLog("lastReadProgramSequence=999");
  const auto lastRecord = mismatchText.rfind("[vcam-delivery-v2]");
  ASSERT_NE(lastRecord, std::string::npos);
  const auto lastLine = mismatchText.substr(lastRecord);
  EXPECT_NE(lastLine.find("formatMismatch=1"), std::string::npos);
  EXPECT_NE(lastLine.find("lastProgramSequence=238"), std::string::npos);
  EXPECT_NE(lastLine.find("lastReadProgramSequence=999"), std::string::npos);

  // MF callers may queue multiple tokens. They share a stream clock and timer;
  // concurrent requests must each deliver one event with increasing PTS, and
  // shutdown must drain the request owner without closing a timer in use.
  pixels[0] = 239; writer.write(pixels, 1920, 1080);
  std::latch startRequests(1);
  std::array<HRESULT, 3> requested{E_FAIL, E_FAIL, E_FAIL};
  std::vector<std::jthread> callers;
  for (size_t i = 0; i < requested.size(); ++i) callers.emplace_back([&, i] {
    const auto com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    startRequests.wait(); requested[i] = stream->RequestSample(nullptr);
    if (SUCCEEDED(com)) CoUninitialize();
  });
  startRequests.count_down(); callers.clear();
  for (const auto hr : requested) ASSERT_TRUE(SUCCEEDED(hr));
  size_t received = 0;
  for (int i = 0; i < 6 && received < requested.size(); ++i) {
    ComPtr<IMFMediaEvent> event;
    ASSERT_TRUE(SUCCEEDED(stream->GetEvent(MF_EVENT_FLAG_NO_WAIT, &event)));
    MediaEventType type{}; ASSERT_TRUE(SUCCEEDED(event->GetType(&type)));
    if (type != MEMediaSample) continue;
    PROPVARIANT payload{}; ASSERT_TRUE(SUCCEEDED(event->GetValue(&payload)));
    ComPtr<IMFSample> sample;
    const auto hr = payload.punkVal->QueryInterface(IID_PPV_ARGS(&sample));
    PropVariantClear(&payload); ASSERT_TRUE(SUCCEEDED(hr));
    LONGLONG pts = 0; ASSERT_TRUE(SUCCEEDED(sample->GetSampleTime(&pts)));
    EXPECT_GT(pts, lastPts); lastPts = pts; ++received;
  }
  EXPECT_EQ(received, requested.size());
  // Exercise the actual compiled DLL/event stream, not just the C++ reader:
  // one producer phase crossing must deliver both original pixel identities
  // with increasing PTS. VirtualCameraRequestSchedule tests cover pacing with
  // fixed ticks because these calls can enter partway through a delivery slot.
  ASSERT_TRUE(writer.retainPublications());
  pixels[0] = 240; writer.write(pixels, 1920, 1080); EXPECT_EQ(receive(), 240);
  pixels[0] = 241; writer.write(pixels, 1920, 1080);
  pixels[0] = 242; writer.write(pixels, 1920, 1080);
  const auto retainedPixel = receive();
  EXPECT_EQ(retainedPixel, 241) << "retained pixel: " << retainedPixel;
  const auto latestPixel = receive();
  EXPECT_EQ(latestPixel, 242) << "latest pixel: " << latestPixel;
}
#endif

TEST(VirtualCameraShmRoundtrip, NoRegionMeansNoFrame) {
  // A preceding publication must not turn a failed deletion into a false
  // no-file precondition. Reproduce it within this exact test, in a fresh process.
  {
    ShmWriter stale;
    stale.deleteOnClose = false;
    ASSERT_TRUE(stale.open());
    stale.write(std::vector<std::uint8_t>(64 * 36 * 3 / 2, 0x31), 64, 36);
  }
  // With no writer mapping alive, the reader reports "no frame" (not a crash).
  const auto cleanup = kVcamShmTestIsolation.directory.remove("vcam-frame.shm");
  ASSERT_TRUE(cleanup.ok) << "no-file precondition: DeleteFileA win32=" << cleanup.error << " path=" << cleanup.path;
  ASSERT_EQ(::GetFileAttributesA(cleanup.path.c_str()), INVALID_FILE_ATTRIBUTES);
  ASSERT_EQ(GetLastError(), static_cast<DWORD>(ERROR_FILE_NOT_FOUND));
  SharedFrameReader reader;
  std::vector<std::uint8_t> out;
  int rw = 0, rh = 0;
  EXPECT_FALSE(reader.readLatest(out, rw, rh));
  EXPECT_EQ(reader.evidence().lastResult, corevideo::modules::VirtualCameraReadResult::Unavailable);
  EXPECT_FALSE(reader.evidence().identityObserved);
}

TEST(VirtualCameraShmRoundtrip, LatestWriteWins) {
  ShmWriter writer;
  ASSERT_TRUE(writer.open());
  const int w = 8, h = 8;
  std::vector<std::uint8_t> a(static_cast<size_t>(w) * h * 3 / 2, 0x11);
  std::vector<std::uint8_t> b(static_cast<size_t>(w) * h * 3 / 2, 0x22);
  writer.write(a, w, h);
  writer.write(b, w, h);  // newest

  SharedFrameReader reader;
  std::vector<std::uint8_t> out;
  int rw = 0, rh = 0;
  ASSERT_TRUE(reader.readLatest(out, rw, rh));
  EXPECT_EQ(out, b);
}

// REGRESSION (the "flashing camera"): the writer restarting must NOT orphan a
// reader that already holds the backing file. The old writer deleted+recreated
// the path on start; a Frame Server reader kept mapping the unlinked old file
// object (FILE_SHARE_DELETE), never saw another frame, and served the slate
// forever - interleaved with a fresh instance's program frames = strobing.
TEST(VirtualCameraShmRoundtrip, WriterRestartKeepsAnExistingReaderLive) {
  const int w = 8, h = 8;
  std::vector<std::uint8_t> f1(static_cast<size_t>(w) * h * 3 / 2, 0x11);
  std::vector<std::uint8_t> f2(static_cast<size_t>(w) * h * 3 / 2, 0x22);

  SharedFrameReader reader;
  std::vector<std::uint8_t> out;
  int rw = 0, rh = 0;
  {
    ShmWriter first;
    first.deleteOnClose = false;  // an app restart does not remove the slot file
    ASSERT_TRUE(first.open());
    first.write(f1, w, h);
    ASSERT_TRUE(reader.readLatest(out, rw, rh));
    EXPECT_EQ(out, f1);
  }  // "app exit": writer handles closed, file stays

  ShmWriter second;  // "app relaunch": open-or-create IN PLACE (same file object)
  ASSERT_TRUE(second.open());
  second.write(f2, w, h);

  // The ORIGINAL reader mapping (opened before the restart) must see the new
  // frame - with a delete-on-start writer this read returned stale/no frames.
  ASSERT_TRUE(reader.readLatest(out, rw, rh));
  EXPECT_EQ(out, f2);
}

// If the file object DOES get swapped underneath a reader (the exact failure
// mode the delete-on-start writer caused), the reader self-heals: after
// kReopenAfterUnchangedReads frozen requests it re-opens by path and serves the
// live file instead of degrading to the slate forever.
TEST(VirtualCameraShmRoundtrip, ReaderSelfHealsAfterTheBackingFileIsSwapped) {
  const int w = 8, h = 8;
  std::vector<std::uint8_t> f1(static_cast<size_t>(w) * h * 3 / 2, 0x11);
  std::vector<std::uint8_t> f2(static_cast<size_t>(w) * h * 3 / 2, 0x22);

  SharedFrameReader reader;
  std::vector<std::uint8_t> out;
  int rw = 0, rh = 0;
  {
    ShmWriter first;
    first.deleteOnClose = false;
    ASSERT_TRUE(first.open());
    first.write(f1, w, h);
    ASSERT_TRUE(reader.readLatest(out, rw, rh));
    EXPECT_EQ(out, f1);
    first.closeHandles();
    const auto cleanup = kVcamShmTestIsolation.directory.remove("vcam-frame.shm");
    ASSERT_TRUE(cleanup.ok) << "swap precondition: DeleteFileA win32=" << cleanup.error << " path=" << cleanup.path;
  }

  ShmWriter second;  // NEW file object at the same path
  ASSERT_TRUE(second.open());
  second.write(f2, w, h);
  second.write(f2, w, h);  // advance seq past any collision with the reader's last

  bool healed = false;
  for (std::uint32_t i = 0; i <= SharedFrameReader::kReopenAfterUnchangedReads + 5 && !healed;
       ++i) {
    healed = reader.readLatest(out, rw, rh);
  }
  ASSERT_TRUE(healed);
  EXPECT_EQ(out, f2);
}

#if defined(COREVIDEO_WITH_VIRTUALCAM) && COREVIDEO_WITH_VIRTUALCAM
// REGRESSION (G4 teardown finding): the REAL publisher's stop() must leave the
// slot file in place. Deleting it orphans Frame Server readers that hold the
// file object via FILE_SHARE_DELETE - they freeze on the unlinked file and
// interleave with the next session's fresh instance as program/slate strobing.
// start() may fail at MFCreateVirtualCamera on rigs without the registered DLL;
// the SHM slot is created before that step either way, so the assertion holds
// in both environments.
TEST(VirtualCameraPublisher, StopLeavesTheShmSlotFileInPlace) {
  auto publisher = corevideo::modules::createVirtualCameraPublisher();
  ASSERT_NE(publisher, nullptr);
  publisher->start(1920, 1080, 60);
  if (::GetFileAttributesA(virtualCameraShmFilePath().c_str()) ==
      INVALID_FILE_ATTRIBUTES) {
    // Slot could not be created (no ProgramData access on this rig) - there is
    // nothing to assert about stop() then. (This gtest has no GTEST_SKIP.)
    return;
  }
  publisher->stop();
  EXPECT_NE(::GetFileAttributesA(virtualCameraShmFilePath().c_str()),
            INVALID_FILE_ATTRIBUTES)
      << "stop() must NOT delete the vcam SHM file: readers hold it via "
         "FILE_SHARE_DELETE and delete orphans them (frozen frames / strobing)";
  const auto cleanup = kVcamShmTestIsolation.directory.remove("vcam-frame.shm");
  ASSERT_TRUE(cleanup.ok) << "publisher fixture cleanup: DeleteFileA win32=" << cleanup.error << " path=" << cleanup.path;
}
// #1572: COREVIDEO_QA_VCAM_SHM_ONLY=1 publishes the real slot (private here, the
// suite's redirect) with no registration check and no OS camera, so a latency
// harness can read Program from a development core. The slot carries the frame
// the publisher was handed, through the normal publish thread.
TEST(VirtualCameraPublisher, QaShmOnlyPublishesTheSlotWithoutAnOsCamera) {
  ASSERT_TRUE(kVcamShmTestIsolation.armed);
  const char* previous = std::getenv("COREVIDEO_QA_VCAM_SHM_ONLY");
  const std::string saved = previous ? previous : "";
  _putenv_s("COREVIDEO_QA_VCAM_SHM_ONLY", "1");
  auto publisher = corevideo::modules::createVirtualCameraPublisher();
  ASSERT_NE(publisher, nullptr);
  publisher->start(64, 36, 60);
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (publisher->status().state != "live" && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  EXPECT_EQ(publisher->status().state, "live") << publisher->status().warning;
  std::vector<std::uint8_t> nv12(64 * 36 * 3 / 2, 77);
  HANDLE file = openVirtualCameraShmFile(/*writer=*/false);
  ASSERT_NE(file, INVALID_HANDLE_VALUE);
  HANDLE mapping = nullptr;
  auto* header = static_cast<volatile VirtualCameraShmHeader*>(mapVirtualCameraShmView(file, /*writer=*/false, &mapping));
  ASSERT_NE(header, nullptr);
  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (header->frameNumber == 0 && std::chrono::steady_clock::now() < deadline) {
    publisher->publishNv12(nv12.data(), 64, 36);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(header->magic, kVirtualCameraMagic);
  EXPECT_GE(header->frameNumber, 1u);
  EXPECT_EQ(header->width, 64);
  EXPECT_EQ(header->height, 36);
  EXPECT_EQ(static_cast<const volatile std::uint8_t*>(static_cast<const volatile void*>(header))[sizeof(VirtualCameraShmHeader)], 77);
  UnmapViewOfFile(const_cast<VirtualCameraShmHeader*>(header));
  CloseHandle(mapping);
  CloseHandle(file);
  publisher->stop();
  _putenv_s("COREVIDEO_QA_VCAM_SHM_ONLY", saved.c_str());
  for (const char* name : {"vcam-frame.shm", "vcam-correlation-v1.shm", "vcam-history-v1.shm", "vcam-serve.log"}) {
    if (::GetFileAttributesA((kVcamShmTestIsolation.dir + "\\" + name).c_str()) == INVALID_FILE_ATTRIBUTES) continue;
    const auto cleanup = kVcamShmTestIsolation.directory.remove(name);
    EXPECT_TRUE(cleanup.ok) << "cleanup " << name << " win32=" << cleanup.error;
  }
}
#endif  // COREVIDEO_WITH_VIRTUALCAM

// The QA SHM-only gate refuses without a private slot folder and is off unless exactly "1".
TEST(VirtualCameraQaShmOnly, RequiresAPrivateSlotFolderAndIsOffByDefault) {
  using corevideo::modules::virtualCameraQaShmOnly;
  EXPECT_FALSE(virtualCameraQaShmOnly(nullptr, "C:\\qa").enabled);
  EXPECT_TRUE(virtualCameraQaShmOnly(nullptr, "C:\\qa").refusal.empty());
  EXPECT_FALSE(virtualCameraQaShmOnly("0", "C:\\qa").enabled);
  EXPECT_FALSE(virtualCameraQaShmOnly("true", "C:\\qa").enabled);
  EXPECT_TRUE(virtualCameraQaShmOnly("1", "C:\\qa").enabled);
  EXPECT_FALSE(virtualCameraQaShmOnly("1", nullptr).enabled);
  EXPECT_FALSE(virtualCameraQaShmOnly("1", nullptr).refusal.empty());
  EXPECT_FALSE(virtualCameraQaShmOnly("1", "").refusal.empty());
}

#endif  // _WIN32

#include "modules/RemoteAudioTap.h"

#include <chrono>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <avrt.h>
#elif defined(__APPLE__)
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <pthread/qos.h>
#else
#include <semaphore>
#endif

namespace corevideo::modules {

#if !defined(_WIN32) && !defined(__APPLE__)
using WakeSemaphore = std::counting_semaphore<1 << 20>;
#endif

AudioTapWake::AudioTapWake() {
#if defined(_WIN32)
  event_ = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);  // auto-reset: one wait consumes one latch
#elif defined(__APPLE__)
  event_ = dispatch_semaphore_create(0);
#else
  event_ = new WakeSemaphore(0);
#endif
}

AudioTapWake::~AudioTapWake() {
#if defined(_WIN32)
  if (event_) ::CloseHandle(static_cast<HANDLE>(event_));
#elif defined(__APPLE__)
  if (event_) dispatch_release(static_cast<dispatch_semaphore_t>(event_));
#else
  delete static_cast<WakeSemaphore*>(event_);
#endif
}

void AudioTapWake::notify() noexcept {
  seq_.fetch_add(1, std::memory_order_release);
#if defined(_WIN32)
  if (event_) ::SetEvent(static_cast<HANDLE>(event_));
#elif defined(__APPLE__)
  if (event_) dispatch_semaphore_signal(static_cast<dispatch_semaphore_t>(event_));
#else
  if (event_) static_cast<WakeSemaphore*>(event_)->release();
#endif
}

bool AudioTapWake::wait(int64_t timeoutNs) {
  if (!event_) return false;
#if defined(_WIN32)
  const DWORD ms = timeoutNs < 0 ? INFINITE : static_cast<DWORD>((timeoutNs + 999'999) / 1'000'000);
  return ::WaitForSingleObject(static_cast<HANDLE>(event_), ms) == WAIT_OBJECT_0;
#elif defined(__APPLE__)
  auto* sem = static_cast<dispatch_semaphore_t>(event_);
  const bool got = dispatch_semaphore_wait(sem, timeoutNs < 0 ? DISPATCH_TIME_FOREVER : dispatch_time(DISPATCH_TIME_NOW, timeoutNs)) == 0;
  if (got) while (dispatch_semaphore_wait(sem, DISPATCH_TIME_NOW) == 0) {}  // coalesce: one wake per wait
  return got;
#else
  auto* sem = static_cast<WakeSemaphore*>(event_);
  const bool got = timeoutNs < 0 ? (sem->acquire(), true) : sem->try_acquire_for(std::chrono::nanoseconds(timeoutNs));
  if (got) while (sem->try_acquire()) {}
  return got;
#endif
}

void* raiseAudioThreadPriority(bool* ok) noexcept {
#if defined(_WIN32)
  DWORD taskIndex = 0;
  HANDLE task = ::AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
  if (task) ::AvSetMmThreadPriority(task, AVRT_PRIORITY_HIGH);
  if (ok) *ok = task != nullptr;
  return task;
#elif defined(__APPLE__)
  const bool raised = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0) == 0;
  if (ok) *ok = raised;
  return nullptr;
#else
  if (ok) *ok = false;
  return nullptr;
#endif
}

void restoreAudioThreadPriority(void* token) noexcept {
#if defined(_WIN32)
  if (token) ::AvRevertMmThreadCharacteristics(static_cast<HANDLE>(token));
#else
  (void)token;
#endif
}

}  // namespace corevideo::modules

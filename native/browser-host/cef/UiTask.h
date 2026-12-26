#pragma once

// Run a lambda on the CEF UI thread (now or after a delay).

#include <functional>
#include <utility>

#include "include/cef_task.h"

namespace corevideo::browserhost {

class LambdaTask : public CefTask {
 public:
  explicit LambdaTask(std::function<void()> fn) : fn_(std::move(fn)) {}
  void Execute() override { fn_(); }

 private:
  std::function<void()> fn_;
  IMPLEMENT_REFCOUNTING(LambdaTask);
};

inline void postToUi(std::function<void()> fn) { CefPostTask(TID_UI, new LambdaTask(std::move(fn))); }

inline void postToUiDelayed(std::function<void()> fn, int delayMs) {
  CefPostDelayedTask(TID_UI, new LambdaTask(std::move(fn)), delayMs);
}

}  // namespace corevideo::browserhost

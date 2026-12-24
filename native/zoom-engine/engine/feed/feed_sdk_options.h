#pragma once

// Zoom SDK init options per engine role (#1538 phase 2, live defect 2026-12-24).
// SDK-free so the tests can prove them; docs/reference/zoom-feed.md "Two SDK
// instances".
//
// Two corevideo-zoom-engine processes (the main meeting and the feed) cannot
// both InitSDK with default options: the second gets
// SDKERR_OTHER_SDK_INSTANCE_RUNNING (14). The Windows Meeting SDK's
// InitParam.obConfigOpts.sdkPathPostfix gives a process its own SDK user data
// path. Only the feed sets one, so the main engine's existing user data path
// (its saved SDK settings and logs) never moves, and either engine can start
// first.

#include <type_traits>

namespace feed {

enum class EngineRole { Main, Feed };

inline constexpr char kFeedSdkPathPostfix[] = "cvpfeed";
inline constexpr wchar_t kFeedSdkPathPostfixW[] = L"cvpfeed";

// nullptr = the SDK default (no postfix).
inline const char *SdkPathPostfix(EngineRole role)
{
    return role == EngineRole::Feed ? kFeedSdkPathPostfix : nullptr;
}

inline const wchar_t *SdkPathPostfixW(EngineRole role)
{
    return role == EngineRole::Feed ? kFeedSdkPathPostfixW : nullptr;
}

// Sets the role's options on a ZOOMSDK::InitParam (or any struct with the same
// obConfigOpts.sdkPathPostfix member). The main role leaves the member exactly
// as the caller had it (the SDK default), never writes nullptr over it.
template <class InitParamT>
void ApplyRoleInitOptions(InitParamT &param, EngineRole role)
{
    if (role != EngineRole::Feed) return;
    using Member = std::remove_cv_t<std::remove_reference_t<decltype(param.obConfigOpts.sdkPathPostfix)>>;
    if constexpr (std::is_same_v<Member, const wchar_t *>)
        param.obConfigOpts.sdkPathPostfix = SdkPathPostfixW(role);
    else
        param.obConfigOpts.sdkPathPostfix = SdkPathPostfix(role);
}

}  // namespace feed

#pragma once

// One ISettingService for the whole engine process, created on first use after
// InitSDK and destroyed once, just before CleanUPSDK (Zoom's Windows demo holds
// its setting service the same way). Main-thread only: every caller runs on the
// thread that called InitSDK (SDK callbacks and the IPC loop).
//
// Before #1538's live defect (2026-12-24) the auth callback and the feed each
// created and destroyed their own service; the feed's audio calls on the second
// one returned SDKERR_INTERNAL_ERROR. docs/reference/zoom-feed.md
// "Original sound".

#include "engine-writer.h"  // windows.h before the SDK headers
#include <zoom_sdk.h>
#include <setting_service_interface.h>

#include <string>

namespace engine_settings {

inline ZOOMSDK::ISettingService *&slot()
{
    static ZOOMSDK::ISettingService *service = nullptr;
    return service;
}

// The process's setting service, or nullptr (the failed code is logged once
// per failed attempt as create_setting_service_failed).
inline ZOOMSDK::ISettingService *get()
{
    auto *&service = slot();
    if (service) return service;
    ZOOMSDK::ISettingService *created = nullptr;
    const ZOOMSDK::SDKError err = ZOOMSDK::CreateSettingService(&created);
    if (err != ZOOMSDK::SDKERR_SUCCESS || !created) {
        EngineIpc::write(R"({"cmd":"debug","stage":"create_setting_service_failed","code":)" +
                         std::to_string(static_cast<int>(err)) + "}");
        return nullptr;
    }
    service = created;
    return service;
}

// Before CleanUPSDK.
inline void release()
{
    auto *&service = slot();
    if (!service) return;
    ZOOMSDK::DestroySettingService(service);
    service = nullptr;
}

}  // namespace engine_settings

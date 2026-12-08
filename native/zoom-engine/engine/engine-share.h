#pragma once
#include "i420-range-expand.h"

#include "engine-ipc.h"
#include "renderer-callback-gate.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <meeting_service_interface.h>
#if __has_include(<meeting_service_components/meeting_sharing_interface.h>)
#include <meeting_service_components/meeting_sharing_interface.h>
#else
#include <meeting_sharing_interface.h>
#endif
#if __has_include(<rawdata/zoom_rawdata_api.h>)
#include <rawdata/zoom_rawdata_api.h>
#else
#include <zoom_rawdata_api.h>
#endif
#if __has_include(<rawdata/rawdata_renderer_interface.h>)
#include <rawdata/rawdata_renderer_interface.h>
#else
#include <rawdata_renderer_interface.h>
#endif
#if __has_include(<zoom_sdk_raw_data_def.h>)
#include <zoom_sdk_raw_data_def.h>
#else
#include <rawdata_def.h>
#endif

class EngineShareRosterSink {
public:
    virtual ~EngineShareRosterSink() = default;
    // share_generation: EngineShare's count of active-sharer changes (C03). The
    // sink publishes it on the roster next to is_sharing_screen.
    virtual void set_active_share_user(uint32_t user_id, uint64_t share_generation) = 0;
};

class EngineShare : public ZOOMSDK::IMeetingShareCtrlEvent,
                    public ZOOMSDK::IZoomSDKRendererDelegate {
public:
    explicit EngineShare(EngineShareRosterSink *roster_sink = nullptr);
    ~EngineShare();

    void attach(ZOOMSDK::IMeetingShareController *share_ctrl);
    void detach();
    void set_raw_media_active(bool active);
    void subscribe(const std::string &source_uuid, IpcFd e2p_fd);
    void unsubscribe(const std::string &source_uuid);
    void unsubscribe_all();
    void resubscribe_all();

    void onRendererBeDestroyed() override;
    void onRawDataFrameReceived(YUVRawDataI420 *data) override;
    void onRawDataStatusChanged(RawDataStatus status) override;

    void onSharingStatus(ZOOMSDK::ZoomSDKSharingSourceInfo shareInfo) override;
    void onFailedToStartShare() override {}
    void onLockShareStatus(bool) override {}
    void onShareContentNotification(ZOOMSDK::ZoomSDKSharingSourceInfo shareInfo) override;
    void onMultiShareSwitchToSingleShareNeedConfirm(
        ZOOMSDK::IShareSwitchMultiToSingleConfirmHandler *) override {}
    void onShareSettingTypeChangedNotification(ZOOMSDK::ShareSettingType) override {}
    void onSharedVideoEnded() override {}
    void onVideoFileSharePlayError(ZOOMSDK::ZoomSDKVideoFileSharePlayError) override {}
    void onOptimizingShareForVideoClipStatusChanged(
        ZOOMSDK::ZoomSDKSharingSourceInfo) override {}

private:
    struct ShareTarget {
        explicit ShareTarget(IpcFd e2p) : e2p_fd(e2p) {}
        IpcFd e2p_fd;
        ShmRegion shm;
        uint64_t frame_count = 0;
    };

    // subscribe() can call the delegate before it returns. Keep the latest such
    // picture until the SDK confirms the subscription, then release its memory.
    struct PendingSlide {
        uint32_t width = 0, height = 0;
        bool limited = false;
        std::vector<uint8_t> pixels;
    };
    uint32_t m_subscribing_source_id = 0;
    PendingSlide m_pending_slide;
    void publish_frame_locked(uint32_t w, uint32_t h, uint32_t source_id, bool limited,
                              const uint8_t* y, const uint8_t* u, const uint8_t* v);
    uint32_t active_share_source_id(uint32_t *user_id, std::unique_lock<std::mutex> &lock);
    void subscribe_active_share_locked(const char *reason, std::unique_lock<std::mutex> &lock);
    bool subscribe_to_locked(uint32_t share_source_id, const char *reason, std::unique_lock<std::mutex> &lock);
    void unsubscribe_renderer_locked(std::unique_lock<std::mutex> &lock);
    void reconcile_pending_share_locked(std::unique_lock<std::mutex> &lock);
    void clear_target_shm_locked();
    bool ensure_shm(ShareTarget &target,
                    const std::string &source_uuid,
                    size_t y_len);
    void set_active_share_user(uint32_t user_id);

    EngineShareRosterSink *m_roster_sink = nullptr;
    ZOOMSDK::IMeetingShareController *m_share_ctrl = nullptr;
    ZOOMSDK::IZoomSDKRenderer *m_renderer = nullptr;
    mutable std::mutex m_mtx;
    RendererCallbackGate m_callback_gate;
    bool m_pending_share_refresh = false; // guarded by m_mtx
    I420RangeNormalizer m_rangeNormalizer; // guarded by m_mtx
    uint64_t m_limitedFrames = 0;
    std::unordered_map<std::string, std::unique_ptr<ShareTarget>> m_targets;
    uint32_t m_current_share_source_id = 0;
    uint32_t m_current_share_user_id = 0;
    // C03 share generation: counts every change of m_current_share_user_id
    // (start, stop, switch, restart) for the life of the process. Guarded by
    // m_mtx like the user id; stamped on every share frame event and handed
    // to the roster sink, so the core can tell a frame of the current share
    // from a leftover of an earlier one whichever arrives first.
    uint64_t m_share_generation = 0;
    bool m_raw_media_active = false;
};

#include "engine-audio.h"
#include "engine-writer.h"
#if __has_include(<rawdata/zoom_rawdata_api.h>)
#include <rawdata/zoom_rawdata_api.h>
#else
#include <zoom_rawdata_api.h>
#endif
#include <atomic>
#include <cstring>

EngineAudio &EngineAudio::instance() { static EngineAudio inst; return inst; }

bool EngineAudio::init(IpcFd e2p_fd,
                       const std::string &source_uuid,
                       uint32_t participant_id,
                       bool isolate_audio,
                       bool audience_audio,
                       bool share_audio)
{
    // isolate wins if both are set — defensive, the plugin UI prevents this.
    if (isolate_audio) audience_audio = false;
    // #1460: a share target is fed ONLY by the share-audio callback.
    if (share_audio) {
        isolate_audio = false;
        audience_audio = false;
    }

    m_e2p_fd = e2p_fd;
    {
        std::lock_guard<std::mutex> lock(m_targets_mtx);
        auto it = m_targets.find(source_uuid);
        if (it == m_targets.end()) {
            m_targets.emplace(source_uuid,
                std::make_unique<AudioTarget>(e2p_fd, participant_id,
                                              isolate_audio, audience_audio,
                                              share_audio));
        } else if (it->second) {
            it->second->e2p_fd = e2p_fd;
            it->second->participant_id = participant_id;
            it->second->isolate_audio = isolate_audio;
            it->second->audience_audio = audience_audio;
            it->second->share_audio = share_audio;
        }
    }

    if (!m_raw_media_active) {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"audio_subscribe_deferred","source_uuid":")" +
            source_uuid + R"(","reason":"raw_media_not_ready"})");
        return true;
    }

    return subscribe_if_needed(source_uuid, "audio_subscribe");
}

bool EngineAudio::subscribe_if_needed(const std::string &source_uuid,
                                      const std::string &stage)
{
    std::lock_guard<std::mutex> subscribe_lock(m_subscribe_mtx);
    if (m_subscribed) {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"audio_target_added","source_uuid":")" +
            source_uuid + "\"}");
        return true;
    }

    ZOOMSDK::IZoomSDKAudioRawDataHelper *helper = ZOOMSDK::GetAudioRawdataHelper();
    if (!helper) {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"audio_helper_missing","source_uuid":")" +
            source_uuid + "\"}");
        return false;
    }

    ZOOMSDK::SDKError err = helper->subscribe(this);
    EngineIpc::write(
        R"({"cmd":"debug","stage":")" + stage +
        R"(","source_uuid":")" + source_uuid + R"(","code":)" +
        std::to_string(static_cast<int>(err)) + "}");
    if (err != ZOOMSDK::SDKERR_SUCCESS) return false;

    m_subscribed = true;
    return true;
}

bool EngineAudio::retry_subscribe(const std::string &reason)
{
    std::string source_uuid;
    {
        std::lock_guard<std::mutex> lock(m_targets_mtx);
        if (m_targets.empty()) return false;
        source_uuid = m_targets.begin()->first;
    }

    EngineIpc::write(
        R"({"cmd":"debug","stage":"audio_retry","source_uuid":")" +
        source_uuid + R"(","reason":")" + reason + "\"}");
    return subscribe_if_needed(source_uuid, "audio_resubscribe");
}

void EngineAudio::set_raw_media_active(bool active)
{
    std::lock_guard<std::mutex> subscribe_lock(m_subscribe_mtx);
    if (m_raw_media_active == active) return;
    m_raw_media_active = active;
    EngineIpc::write(
        R"({"cmd":"debug","stage":"audio_raw_media_state","active":)" +
        std::string(active ? "true" : "false") + "}");
}

void EngineAudio::reset_subscription(const std::string &reason)
{
    std::lock_guard<std::mutex> subscribe_lock(m_subscribe_mtx);
    if (!m_subscribed) return;

    ZOOMSDK::IZoomSDKAudioRawDataHelper *helper = ZOOMSDK::GetAudioRawdataHelper();
    if (helper) helper->unSubscribe();
    m_subscribed = false;
    EngineIpc::write(
        R"({"cmd":"debug","stage":"audio_subscription_reset","reason":")" +
        reason + "\"}");
}

void EngineAudio::shutdown()
{
    {
        std::lock_guard<std::mutex> subscribe_lock(m_subscribe_mtx);
        if (m_subscribed) {
            ZOOMSDK::IZoomSDKAudioRawDataHelper *helper =
                ZOOMSDK::GetAudioRawdataHelper();
            if (helper) helper->unSubscribe();
            m_subscribed = false;
        }
    }
    std::lock_guard<std::mutex> lock(m_targets_mtx);
    for (auto &entry : m_targets) {
        if (entry.second) shm_region_destroy(entry.second->shm);
    }
    m_targets.clear();
}

void EngineAudio::remove(const std::string &source_uuid)
{
    std::lock_guard<std::mutex> lock(m_targets_mtx);
    auto it = m_targets.find(source_uuid);
    if (it == m_targets.end()) return;
    if (it->second) shm_region_destroy(it->second->shm);
    m_targets.erase(it);
    EngineIpc::write(
        R"({"cmd":"debug","stage":"audio_target_removed","source_uuid":")" +
        source_uuid + "\"}");
}

bool EngineAudio::ensure_shm(AudioTarget &target,
                             const std::string &source_uuid,
                             uint32_t byte_len)
{
    (void)byte_len;  // ring slots are fixed-size; the region never resizes
    if (target.shm.ptr && target.shm.size >= audio_ring_region_size()) return true;

    const std::string region_name = EngineIpc::shm_prefix() + source_uuid + "_audio";
    if (!shm_region_create(target.shm, region_name, audio_ring_region_size())) return false;
    auto *hdr = static_cast<ShmAudioRingHeader *>(target.shm.ptr);
    hdr->slot_count = kAudioRingSlots;
    hdr->slot_payload = kAudioRingSlotPayload;
    hdr->write_counter = 0;
    std::atomic_thread_fence(std::memory_order_release);
    hdr->magic = kAudioRingMagic;  // magic LAST: readers ignore until layout is ready
    return true;
}

void EngineAudio::output_audio_frame(AudioTarget &target,
                                     const std::string &source_uuid,
                                     AudioRawData *data,
                                     const char *stage,
                                     uint32_t sharer_id)
{
    const uint32_t byte_len = data->GetBufferLen();
    if (byte_len == 0) return;

    if (!ensure_shm(target, source_uuid, byte_len) || !target.shm.ptr) {
        if (target.frame_count == 0) {
            EngineIpc::write(
                R"({"cmd":"debug","stage":"audio_shm_create_failed","source_uuid":")" +
                source_uuid + R"(","byte_len":)" +
                std::to_string(byte_len) + "}");
        }
        return;
    }

    // Ring write: per-slot seqlock (odd while writing) then publish the counter.
    auto *hdr = static_cast<ShmAudioRingHeader *>(target.shm.ptr);
    const uint32_t w = hdr->write_counter;
    const uint32_t copyLen = byte_len <= kAudioRingSlotPayload ? byte_len : kAudioRingSlotPayload;
    auto *slotBase = static_cast<char *>(target.shm.ptr) + sizeof(ShmAudioRingHeader) +
                     static_cast<size_t>(w % kAudioRingSlots) * audio_ring_slot_stride();
    auto *slot = reinterpret_cast<ShmAudioRingSlot *>(slotBase);
    slot->seq = 2u * w + 1u;
    std::atomic_thread_fence(std::memory_order_release);
    slot->sample_rate = static_cast<uint32_t>(data->GetSampleRate());
    slot->channels    = static_cast<uint16_t>(data->GetChannelNum());
    slot->reserved    = 0;
    slot->byte_len    = copyLen;
    std::memcpy(slotBase + sizeof(ShmAudioRingSlot), data->GetBuffer(), copyLen);
    std::atomic_thread_fence(std::memory_order_release);
    slot->seq = 2u * w + 2u;
    std::atomic_thread_fence(std::memory_order_release);
    hdr->write_counter = w + 1u;

    ++target.frame_count;
    if (target.frame_count == 1 || target.frame_count % 250 == 0) {
        EngineIpc::write(
            R"({"cmd":"debug","stage":")" + std::string(stage) +
            R"(","source_uuid":")" + source_uuid + R"(","count":)" +
            std::to_string(target.frame_count) + R"(,"sample_rate":)" +
            std::to_string(data->GetSampleRate()) + R"(,"channels":)" +
            std::to_string(data->GetChannelNum()) + R"(,"byte_len":)" +
            std::to_string(byte_len) + R"(,"participant_id":)" +
            std::to_string(target.participant_id) + "}");
    }

    // Z2b: the core drains rings on its own 50Hz poll - the pipe event is a
    // DISCOVERY beacon only. Per-packet events (100/s/stream) saturated the
    // pipe and stalled producers; one per second keeps discovery + liveness.
    // #1460: a share target's participant_id stays the synthetic 0 (the core
    // keys share audio by subscription). sharer_id is diagnostics only: keying
    // by the sharer would put a placeholder frame on the sharer's own strip.
    if (target.frame_count == 1 || target.frame_count % 100 == 0) {
        EngineIpc::write(
            R"({"cmd":"audio","source_uuid":")" + source_uuid +
            R"(","participant_id":)" + std::to_string(target.participant_id) +
            (target.share_audio
                 ? std::string(R"(,"sharer_id":)") + std::to_string(sharer_id)
                 : std::string()) +
            R"(,"byte_len":)" + std::to_string(byte_len) + "}");
    }
}

void EngineAudio::onMixedAudioRawDataReceived(AudioRawData *data)
{
    if (!data || m_e2p_fd == kIpcInvalidFd || data->GetBufferLen() == 0) return;

    std::lock_guard<std::mutex> lock(m_targets_mtx);
    for (auto &entry : m_targets) {
        if (!entry.second) continue;
        // Skip isolate AND audience targets — both receive only one-way audio.
        // #1460: share targets receive only share audio.
        if (entry.second->isolate_audio || entry.second->audience_audio ||
            entry.second->share_audio) continue;
        output_audio_frame(*entry.second, entry.first, data,
                           "audio_frame_received");
    }
}

void EngineAudio::onOneWayAudioRawDataReceived(AudioRawData *data, uint32_t user_id)
{
    if (!data || m_e2p_fd == kIpcInvalidFd || data->GetBufferLen() == 0) return;

    std::lock_guard<std::mutex> lock(m_targets_mtx);

    // First pass: deliver to any isolate target bound to this user_id, and
    // determine whether this user is "claimed" by any isolate target.
    bool claimed_by_isolate = false;
    for (auto &entry : m_targets) {
        // #1460: share targets never take one-way audio.
        if (!entry.second || !entry.second->isolate_audio ||
            entry.second->share_audio) continue;
        if (entry.second->participant_id != user_id) continue;
        claimed_by_isolate = true;
        output_audio_frame(*entry.second, entry.first, data,
                           "audio_one_way_frame_received");
    }

    // Second pass: audience targets get every non-isolated participant's
    // one-way audio. Because Zoom only fires this callback for active
    // talkers, an audience target naturally behaves as "active speaker
    // among the non-isolated set."
    if (claimed_by_isolate) return;
    for (auto &entry : m_targets) {
        if (!entry.second || !entry.second->audience_audio ||
            entry.second->share_audio) continue;
        output_audio_frame(*entry.second, entry.first, data,
                           "audio_audience_frame_received");
    }
}

// #1460: the sharer's computer sound. Every share target gets it whatever
// user_id is, so a sharer change continues on the same ring with no
// re-subscribe. user_id is reported as sharer_id for diagnostics only.
void EngineAudio::onShareAudioRawDataReceived(AudioRawData *data, uint32_t user_id)
{
    if (!data || m_e2p_fd == kIpcInvalidFd || data->GetBufferLen() == 0) return;

    std::lock_guard<std::mutex> lock(m_targets_mtx);
    for (auto &entry : m_targets) {
        if (!entry.second || !entry.second->share_audio) continue;
        output_audio_frame(*entry.second, entry.first, data,
                           "audio_share_frame_received", user_id);
    }
}
void EngineAudio::onOneWayInterpreterAudioRawDataReceived(AudioRawData *,
                                                           const zchar_t *) {}

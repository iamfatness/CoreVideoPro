#pragma once

// The Zoom feed's engine side (#1538 phase 2, docs/reference/zoom-feed.md).
// Active only in a process started with `--feed`. It installs an external video
// source and a virtual mic BEFORE the join, reads the core's two feed SHM
// regions (shared/feed-ipc.h), paces the mic on an absolute 20 ms grid
// (feed/feed_pacer.h) and sends each picture with the audio block that carries
// its timestamp (feed/feed_av_aligner.h). It reports `feed_state` lines.
//
// Nothing here calls into EngineComms (the comms files stay byte-identical with
// CoreVideo Edge); a feed process never starts Comms.

#include "engine-writer.h"  // windows.h before the SDK headers
#include <zoom_sdk.h>
#include <meeting_service_interface.h>

#include <string>

class EngineFeed {
public:
    static EngineFeed &instance();

    // Once, from main() in feed mode, before any SDK call: the IPC token the
    // core derived the feed region names from.
    void configure(const std::string &ipc_token);
    // After auth, before Join: original sound settings, the external video
    // source and the virtual mic; starts the reader, pacer and video threads.
    void install();
    // In meeting: the original sound settings again (InMeeting pass), then
    // unmute our own audio and video (codes logged).
    void on_joined(ZOOMSDK::IMeetingService *meeting_service);
    // From the Windows message pump, on the SDK's thread: runs the MicSending
    // pass of the original sound settings that onMicStartSend asked for.
    void main_thread_tick();
    // Before Leave/CleanUPSDK: threads joined, sources removed.
    void shutdown();
    [[nodiscard]] bool installed() const;

private:
    EngineFeed() = default;
    struct Impl;
    Impl *impl();
};

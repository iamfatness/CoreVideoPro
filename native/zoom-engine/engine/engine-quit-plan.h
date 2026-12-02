// engine-quit-plan.h — the SDK-free half of the macOS engine's quit path, so
// the ORDER is testable without the Zoom SDK (main-macos.mm executes it).
//
// The bug this exists for: on `quit`, stdin/socket EOF or SIGTERM the macOS
// engine went straight to unInitSDK + exit(0) and never left the meeting, so
// Zoom kept a ghost "CoreVideo Pro" participant until its server timed the
// connection out. The Windows engine (main.cpp, end of main) leaves first.
//
// Contract (task brief): stop raw media, leave the meeting, wait for the SDK's
// ended state for at most kQuitLeaveWaitMs, unInitSDK, exit. With no meeting
// joined, exit exactly as before.
//
// Meeting status integers are ZoomSDKMeetingStatus
// (ZoomSDK.framework/Headers/ZoomSDKErrors.h:454-482): Idle 0, Failed 6,
// Ended 7. Everything else — including Connecting, WaitingForHost,
// Disconnecting, Reconnecting and the waiting room — still holds a seat (or is
// about to) and is left before teardown.

#pragma once

#include <vector>

namespace engine_quit {

enum class QuitStep {
    StopComms,          // EngineCommsMac::shutdown (Windows does this first too)
    StopRawMedia,       // handle_stop_media("shutdown"): renderers before unInit
    LeaveMeeting,       // leaveMeetingWithCmd:LeaveMeetingCmd_Leave
    AwaitMeetingEnded,  // asynchronous: the delegate's Ended OR the deadline
    StopHeartbeat,      // g_running = false before the sockets close
    CloseIpc,
    UnInitSdk,
    Exit,
};

// The core's normal shutdown (ZoomEngineRuntime::stopReader ->
// ZoomEngineProcessClient::terminate) closes IPC FIRST and sends no quit, then
// SIGTERMs at once and SIGKILLs ~1 s later. So in production the engine sees
// PeerClosed and Signal back to back; QuitCommand comes only from a client that
// sends quit with the socket still open (stop() without terminate, test tools).
enum class QuitTrigger {
    QuitCommand,  // {"cmd":"quit"} arrived
    PeerClosed,   // the core's end of the socket closed (shutdown or crash)
    Signal,       // SIGTERM/SIGINT — the core escalates to SIGKILL ~1 s later
};

// Upper bound on waiting for the ended state after a leave. Never unbounded: a
// hung SDK must not turn engine exit into a hang.
constexpr int kQuitLeaveWaitMs = 3000;

// After SIGTERM the core's ZoomEngineProcessClient::stop() (POSIX branch)
// SIGKILLs at ~1000 ms. Leave room inside that for unInitSDK, or the kill lands
// mid-teardown and the leave buys nothing.
constexpr int kSignalLeaveWaitMs = 600;

inline int leaveWaitMs(QuitTrigger trigger) {
    return trigger == QuitTrigger::Signal ? kSignalLeaveWaitMs : kQuitLeaveWaitMs;
}

// True when the status means no meeting seat is held: nothing to leave, and
// the state a leave is waiting for.
inline bool meetingEnded(int macMeetingStatus) {
    return macMeetingStatus == 0     // Idle
           || macMeetingStatus == 6  // Failed
           || macMeetingStatus == 7; // Ended
}

// Leave only when the SDK has a meeting service AND reports a held seat.
inline bool needsLeave(bool haveMeetingService, int macMeetingStatus) {
    return haveMeetingService && !meetingEnded(macMeetingStatus);
}

// The full ordered quit sequence. Without a meeting it is exactly the old
// path (comms, heartbeat, sockets, unInit, exit).
inline std::vector<QuitStep> quitSequence(bool leave) {
    std::vector<QuitStep> steps{QuitStep::StopComms};
    if (leave) {
        steps.push_back(QuitStep::StopRawMedia);
        steps.push_back(QuitStep::LeaveMeeting);
        steps.push_back(QuitStep::AwaitMeetingEnded);
    }
    steps.push_back(QuitStep::StopHeartbeat);
    steps.push_back(QuitStep::CloseIpc);
    steps.push_back(QuitStep::UnInitSdk);
    steps.push_back(QuitStep::Exit);
    return steps;
}

} // namespace engine_quit

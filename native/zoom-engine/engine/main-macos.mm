// ── macOS corevideo-zoom-engine — Objective-C++ implementation ───────────────
//
// Re-forked from the CoreVideo OBS plugin's macOS engine (main-macos.mm on its
// mac-port branch) and adapted to CoreVideo Pro's engine wire protocol. The
// Windows engine here (main.cpp + engine-video.cpp / engine-share.cpp /
// engine-audio.cpp) is written entirely against the Zoom Meeting SDK's **C++**
// interface surface: <zoom_sdk.h>, the `ZOOMSDK` namespace, IAuthService /
// IMeetingService, SDKAuth(AuthContext), the raw-data controllers, etc.
//
// The macOS Meeting SDK (ZoomSDK.framework, v7.1.5.84750) exposes **none** of
// that. It is a pure Objective-C framework: ZoomSDKAuthService,
// ZoomSDKMeetingService, ZoomSDKRawDataVideoSourceController,
// ZoomSDKRawDataAudioSourceController and Objective-C delegate protocols. So
// this file is a full Objective-C++ rewrite rather than a set of #ifdef fixes,
// implementing the SAME IPC wire protocol defined in shared/engine-ipc.h.
//
// Pro-protocol deltas vs the plugin engine this was forked from (keep in sync
// with main.cpp / engine-*.cpp — the Windows engine is the protocol reference):
//   - audio rides the 128-slot SHM RING (ShmAudioRingHeader), not the
//     single-slot snapshot; pipe "audio" events are 1-per-100 discovery
//     beacons (Z2b: per-packet events saturated the pipe)
//   - "frame" events are beacons (first frame / dims change / every 30th),
//     never per-frame, and carry no shm_gen
//   - SHM/socket names splice the --ipc-token instance infix
//     (EngineIpc::shm_prefix(), ipc_sock_p2e/e2p) — the OBS-collision fix
//   - raw_media_status events on every start/stop; join failures carry
//     {stage,msg,code,reason}; mono raw audio (ISO-2 stems assume mono)
//
// ── Threading (the constraint that shapes this file) ─────────────────────────
// The macOS SDK delivers every result through Objective-C delegate callbacks
// dispatched on the main run loop — the SDK's own sample app is a plain Cocoa
// app built on NSApplicationMain. The previous scaffold blocked the main thread
// in `while (ipc_read_line(...))`, which would starve that run loop, so no
// delegate could ever fire and auth would hang forever with no error.
//
// Therefore: the main thread runs the Cocoa run loop and nothing else, the IPC
// read loop runs on a background thread, and every SDK call is hopped back onto
// the main queue. Delegate callbacks then arrive on the main thread and write
// to IPC from there. EngineIpc::write is serialized with its own mutex, so
// interleaved writes from the reader thread and the main thread stay
// line-atomic.
//
// ── The SDK runtime must live in the app bundle (hard-won) ───────────────────
// ZoomSDK.framework is not self-contained. At auth time the SDK loads a set of
// sibling *bundles* (ssb_sdk, zNet, zPTUIEx, ZoomSDKChatUI, ...) and it finds
// them through the MAIN BUNDLE's Frameworks directory — NOT through the linker's
// rpath and NOT relative to ZoomSDK.framework's own location. Linking and
// loading the framework therefore proves nothing about whether auth can work.
//
// When those bundles are missing the failure is silent and misleading:
// initSDKWithParams still returns Success, getAuthService still returns a live
// object, and then sdkAuth returns ZoomSDKError_Failed(1) *synchronously* with
// no delegate callback ever firing — because the internal auth manager has no
// web-service module to hand the request to. Disassembling -[ZoomSDKAuthService
// sdkAuth:] confirms the auth context itself parses fine (an empty context
// returns InvalidParameter(5), which we never saw); the Failed(1) comes from an
// internal manager returning false before anything reaches the network.
//
// So the engine must ship as ZoomObsEngine.app with the SDK runtime in
// Contents/Frameworks (see scripts/make-macos-bundle.sh). preflight_sdk_runtime
// below turns that requirement into one explicit IPC error instead of a
// synchronous auth failure with no explanation.
//
// ── Implemented so far ───────────────────────────────────────────────────────
//   init  -> SDK init + sdkAuth, emitting auth_ok / auth_fail
// Everything else (join, roster, raw media) still fails loudly over IPC rather
// than pretending, exactly as before. Do NOT fake frames.

#import <ZoomSDK/ZoomSDK.h>
#import <Cocoa/Cocoa.h>

#include "engine-ipc.h"
#include "engine-comms-macos.h"
#include "engine-line-route.h"
#include "engine-command.h"
#include "SubscriptionEvidenceLines.h"
#include "end-other-meeting.h"
#include "engine-quit-plan.h"
#include <set>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include "engine-writer.h"
#include "iso-video-demand.h"
#include "iso-video-ring.h"
#include "i420-content-range-tracker.h"
#include "i420-even-frame.h"
#include "i420-range-expand.h"
#include "zoom-range-excursion-probe.h"

#include <sys/socket.h>
#include <sys/un.h>
#include <poll.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <optional>
#include <thread>
#include <unordered_map>
#include <vector>

// Mirrors main.cpp: append coarse startup stages to the file named by
// COREVIDEO_ZOOM_ENGINE_TRACE so a launch that dies before IPC is up still
// leaves a breadcrumb trail the supervisor can read.
static void trace_engine_stage(const std::string &stage)
{
    const char *path = std::getenv("COREVIDEO_ZOOM_ENGINE_TRACE");
    if (!path || !*path) return;
    std::ofstream out(path, std::ios::app);
    if (out) out << stage << "\n";
}

// Defined with the raw-media code further down; the meeting delegate has to
// release renderers and SHM regions when the meeting ends, and attach the
// screen-share controller once the meeting is up.
static void handle_stop_media(const char *reason, bool preserve_routes = false);
static bool g_capture_requested = false; // main queue; cleared before Stop/Leave
static void share_attach();
static void share_teardown();

// Set false during teardown so the heartbeat thread stops before the IPC
// sockets close. File scope because the heartbeat thread is detached and
// outlives any narrower scope.
static std::atomic<bool> g_running{true};

// False until initSDKWithParams returns. That call legitimately blocks the
// main thread for 10-15s (longer after a killed engine), and pings routed
// through the blocked main queue made the plugin's 10s watchdog kill every
// join at "before_init_sdk". Until init completes the heartbeat thread writes
// pings directly (same blind spot the pre-main-queue heartbeat always had);
// afterwards pings go via the main queue so a hung main thread is detected.
static std::atomic<bool> g_heartbeat_via_main_queue{false};

// Quit path (engine-quit-plan.h). Main queue only. Declared here because the
// meeting delegate resumes the quit when the SDK reports the meeting ended.
static bool g_quit_awaiting_end = false;
static void finish_quit(const char *why);

// ── JSON helpers ─────────────────────────────────────────────────────────────
// Deliberately identical to the ones in main.cpp so both engines parse the
// plugin's messages the same way. The plugin emits flat, well-formed objects;
// this is the same intentionally-minimal scanner the Windows engine uses.
static std::string json_str(const std::string &json, const std::string &key)
{
    const std::string needle = "\"" + key + "\":\"";
    auto pos = json.find(needle);
    if (pos == std::string::npos) return {};
    pos += needle.size();
    std::string result;
    while (pos < json.size()) {
        char c = json[pos++];
        if (c == '\\') {
            if (pos < json.size()) pos++; // skip escaped character
            continue;
        }
        if (c == '"') break;
        result += c;
    }
    return result;
}

static std::string json_escape(const std::string &in)
{
    std::string out;
    out.reserve(in.size() + 8);
    for (char c : in) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out += c; break;
        }
    }
    return out;
}

static std::string redacted_tail(const std::string &value)
{
    if (value.empty()) return "empty";
    if (value.size() <= 4) return "****";
    return "****" + value.substr(value.size() - 4);
}

// ── Auth result naming ───────────────────────────────────────────────────────
// The plugin classifies auth failures by NAME, not by numeric code:
// zoom_join::classify_sdk_auth_result() in src/zoom-join-decision.h switches on
// the AUTHRET_* strings the Windows engine reports, and the code is only echoed
// into the operator message for support bundles. The macOS ZoomSDKAuthError
// enum is a different type with different numeric values, so mapping it onto
// the same AUTHRET_* vocabulary is what makes the plugin's existing error
// catalog work unchanged on macOS. Do not "simplify" this into the raw ObjC
// enum name -- that would silently degrade every auth error to the generic
// fallback message.
static const char *auth_result_name(ZoomSDKAuthError ret)
{
    switch (ret) {
    case ZoomSDKAuthError_Success:                return "AUTHRET_SUCCESS";
    case ZoomSDKAuthError_KeyOrSecretWrong:       return "AUTHRET_KEYORSECRETWRONG";
    case ZoomSDKAuthError_AccountNotSupport:      return "AUTHRET_ACCOUNTNOTSUPPORT";
    case ZoomSDKAuthError_AccountNotEnableSDK:    return "AUTHRET_ACCOUNTNOTENABLESDK";
    case ZoomSDKAuthError_Timeout:                return "AUTHRET_OVERTIME";
    case ZoomSDKAuthError_NetworkIssue:           return "AUTHRET_NETWORKISSUE";
    case ZoomSDKAuthError_Client_Incompatible:    return "AUTHRET_CLIENT_INCOMPATIBLE";
    case ZoomSDKAuthError_JwtTokenWrong:          return "AUTHRET_JWTTOKENWRONG";
    case ZoomSDKAuthError_KeyOrSecretEmpty:       return "AUTHRET_KEYORSECRETEMPTY";
    case ZoomSDKAuthError_LimitExceededException: return "AUTHRET_LIMIT_EXCEEDED_EXCEPTION";
    case ZoomSDKAuthError_Unknown:                return "AUTHRET_UNKNOWN";
    default:                                      return "AUTHRET_UNKNOWN";
    }
}

// Auth mode of the in-flight sdkAuth call ("jwt" or "public_app_key"). The
// plugin needs it to interpret a key/secret/jwt rejection correctly. Written on
// the main queue before sdkAuth and read in the delegate callback, which also
// runs on the main queue, so no additional synchronization is needed.
// Stable names for the join/auth error codes the core surfaces to operators.
// Mirrors main.cpp's sdk_error_name; the macOS ZoomSDKError numbering matches
// the Windows SDKError range for these values (verified during the OBS-plugin
// port: join-failure codes pass through untranslated on both platforms).
static const char *zoom_sdk_error_name(ZoomSDKError error)
{
    switch (error) {
    case ZoomSDKError_Success:            return "SDKERR_SUCCESS";
    case ZoomSDKError_Failed:             return "SDKERR_FAILED";
    case ZoomSDKError_Uninit:             return "SDKERR_UNINITIALIZE";
    case ZoomSDKError_ServiceFailed:      return "SDKERR_SERVICE_FAILED";
    case ZoomSDKError_WrongUsage:         return "SDKERR_WRONG_USAGE";
    case ZoomSDKError_InvalidParameter:   return "SDKERR_INVALID_PARAMETER";
    case ZoomSDKError_NoPermission:       return "SDKERR_NO_PERMISSION";
    case ZoomSDKError_NoRecordingInProgress: return "SDKERR_NO_RECORDING_IN_PROGRESS";
    default:                              return "SDKERR_UNKNOWN";
    }
}

static std::string g_current_auth_mode = "jwt";

// ── Auth delegate ────────────────────────────────────────────────────────────
@interface CVAuthDelegate : NSObject <ZoomSDKAuthDelegate>
@end

@implementation CVAuthDelegate

- (void)onZoomSDKAuthReturn:(ZoomSDKAuthError)returnValue
{
    if (returnValue == ZoomSDKAuthError_Success) {
        // Opt into HD video so the meeting negotiates Group HD / 1080p streams
        // when the account is entitled, exactly as the Windows engine does in
        // onAuthenticationReturn (main.cpp, EnableHDVideo(true)). Without it the
        // macOS SDK accepted every 1080p raw-data subscription (sdkCode 0) yet
        // delivered 320x180 to every guest camera (installer 12, 2026-11-22).
        ZoomSDKSettingService *settings = [[ZoomSDK sharedSDK] getSettingService];
        ZoomSDKVideoSetting *video = settings ? [settings getVideoSetting] : nil;
        if (video) {
            const ZoomSDKError h_err = [video enableCatchHDVideo:YES];
            EngineIpc::write(std::string(R"({"cmd":"debug","stage":"enable_hd_video","code":)") +
                             std::to_string(static_cast<int>(h_err)) +
                             R"(,"enabled":)" + ([video isCatchHDVideoOn] ? "true" : "false") + "}");
        } else {
            EngineIpc::write(std::string(R"({"cmd":"debug","stage":"create_setting_service_failed","code":)") +
                             (settings ? "-2" : "-1") + "}");
        }
        EngineIpc::write(R"({"cmd":"auth_ok"})");
        return;
    }
    EngineIpc::write(std::string(R"({"cmd":"auth_fail","code":)") +
                     std::to_string(static_cast<int>(returnValue)) +
                     R"(,"name":")" + auth_result_name(returnValue) +
                     R"(","auth_mode":")" + json_escape(g_current_auth_mode) +
                     "\"}");
}

- (void)onZoomAuthIdentityExpired
{
    EngineIpc::write(R"({"cmd":"error","msg":"identity_expired"})");
}

- (void)onZoomIdentityExpired
{
    EngineIpc::write(R"({"cmd":"error","msg":"identity_expired"})");
}

@end

static CVAuthDelegate *g_auth_delegate = nil;

// ── SDK runtime preflight ────────────────────────────────────────────────────
// See the header note: the SDK resolves its runtime bundles through the main
// bundle's Frameworks directory, and their absence surfaces only as a
// synchronous sdkAuth failure with no callback. Check it up front so the cause
// is stated instead of inferred. Returns the directory it checked so the error
// can name it.
static bool preflight_sdk_runtime(std::string &frameworks_dir)
{
    NSString *frameworks = [[NSBundle mainBundle] privateFrameworksPath];
    if (!frameworks) {
        frameworks_dir = "(no main bundle: the engine is not running from a .app)";
        return false;
    }
    frameworks_dir = frameworks.UTF8String ? frameworks.UTF8String : "";
    NSString *sdk = [frameworks stringByAppendingPathComponent:@"ZoomSDK.framework"];
    return [[NSFileManager defaultManager] fileExistsAtPath:sdk];
}

// ── init / auth ──────────────────────────────────────────────────────────────
// Runs on the main queue. Mirrors the init branch of main.cpp's command loop,
// including the debug breadcrumbs, which are what make a hung auth diagnosable.
static void handle_init(const std::string &line)
{
    std::string jwt = json_str(line, "jwt");
    const std::string public_app_key = json_str(line, "public_app_key");
    EngineIpc::write(R"({"cmd":"debug","stage":"init_received"})");

    std::string frameworks_dir;
    if (!preflight_sdk_runtime(frameworks_dir)) {
        EngineIpc::write(
            std::string(R"({"cmd":"auth_fail","stage":"sdk_runtime_missing","code":0,)"
                        R"("name":"AUTHRET_UNKNOWN","auth_mode":")") +
            json_escape(public_app_key.empty() ? "jwt" : "public_app_key") +
            R"(","reason":"ZoomSDK.framework is not in the engine app's )"
            R"(Frameworks directory. The macOS Zoom SDK loads its runtime )"
            R"(bundles from there, so authentication cannot work without it. )"
            R"(Rebuild the bundle with scripts/make-macos-bundle.sh. Looked in: )" +
            json_escape(frameworks_dir) + "\"}");
        return;
    }

    ZoomSDK *sdk = [ZoomSDK sharedSDK];

    ZoomSDKInitParams *params = [[ZoomSDKInitParams alloc] init];
    // Match the Windows engine, which leaves InitParam's customized-UI flag at
    // its default and therefore runs with the SDK's own UI available. An earlier
    // revision of this file forced customized UI on "headless helper" grounds;
    // that was a macOS-only divergence with no counterpart on Windows, and it
    // removed the operator's only view of what the engine is actually sending
    // back into the meeting.
    params.needCustomizedUI = NO;
    params.enableLog = YES;
    params.zoomDomain = @"https://zoom.us";

    // Raw-data memory mode is configured on the ZoomSDK singleton, NOT on
    // ZoomSDKInitParams (unlike Windows, where it lives in InitParam.rawdataOpts).
    // Heap mode matches the Windows engine's ZoomSDKRawDataMemoryModeHeap so the
    // SHM writer sees the same buffer lifetime rules once raw media lands.
    sdk.videoRawDataMode = ZoomSDKRawDataMemoryMode_Heap;
    sdk.shareRawDataMode = ZoomSDKRawDataMemoryMode_Heap;
    sdk.audioRawDataMode = ZoomSDKRawDataMemoryMode_Heap;

    EngineIpc::write(R"({"cmd":"debug","stage":"before_init_sdk"})");
    ZoomSDKError err = [sdk initSDKWithParams:params];
    EngineIpc::write(R"({"cmd":"debug","stage":"after_init_sdk","code":)" +
                     std::to_string(static_cast<int>(err)) + "}");
    // SDK init is done — from here on, heartbeat pings must prove the main
    // thread is alive (see the heartbeat thread in main()).
    g_heartbeat_via_main_queue.store(true, std::memory_order_release);
    // Comms may touch SDK objects only from here on (its tick runs from
    // main() onward, long before init).
    if (err == ZoomSDKError_Success) EngineCommsMac::instance().set_sdk_ready(true);
    if (err != ZoomSDKError_Success) {
        EngineIpc::write(R"({"cmd":"auth_fail","stage":"init","code":)" +
                         std::to_string(static_cast<int>(err)) +
                         R"(,"name":"AUTHRET_UNKNOWN","auth_mode":")" +
                         json_escape(public_app_key.empty() ? "jwt"
                                                            : "public_app_key") +
                         "\"}");
        return;
    }

    EngineIpc::write(R"({"cmd":"debug","stage":"before_create_auth"})");
    ZoomSDKAuthService *auth_svc = [sdk getAuthService];
    if (!auth_svc) {
        EngineIpc::write(R"({"cmd":"auth_fail","stage":"create_auth","code":0,)"
                         R"("name":"AUTHRET_UNKNOWN","auth_mode":")" +
                         json_escape(public_app_key.empty() ? "jwt"
                                                            : "public_app_key") +
                         "\"}");
        return;
    }

    // The delegate is an assign (unowned) property, so this object must outlive
    // the service; it is intentionally a never-released global.
    if (!g_auth_delegate) g_auth_delegate = [[CVAuthDelegate alloc] init];
    auth_svc.delegate = g_auth_delegate;

    ZoomSDKAuthContext *ctx = [[ZoomSDKAuthContext alloc] init];
    if (!public_app_key.empty()) {
        // public_app_key and jwt are mutually exclusive; sending both lets the
        // SDK pick, which makes failures impossible to attribute.
        jwt.clear();
        ctx.publicAppKey = [NSString stringWithUTF8String:public_app_key.c_str()];
        ctx.jwtToken = nil;
        g_current_auth_mode = "public_app_key";
    } else {
        ctx.jwtToken = [NSString stringWithUTF8String:jwt.c_str()];
        ctx.publicAppKey = nil;
        g_current_auth_mode = "jwt";
    }

    EngineIpc::write(
        R"({"cmd":"debug","stage":"before_sdk_auth","auth_mode":")" +
        std::string(public_app_key.empty() ? "jwt" : "public_app_key") +
        R"(","jwt_present":)" + std::string(jwt.empty() ? "false" : "true") +
        R"(,"public_app_key_present":)" +
        std::string(public_app_key.empty() ? "false" : "true") +
        R"(,"public_app_key_tail":")" +
        json_escape(redacted_tail(public_app_key)) + "\"" + "}");

    err = [auth_svc sdkAuth:ctx];
    EngineIpc::write(R"({"cmd":"debug","stage":"after_sdk_auth","code":)" +
                     std::to_string(static_cast<int>(err)) + "}");
    if (err != ZoomSDKError_Success) {
        // Synchronous rejection: onZoomSDKAuthReturn will never fire, so report
        // here or the plugin would wait on a callback that is not coming.
        EngineIpc::write(R"({"cmd":"auth_fail","stage":"sdk_auth","code":)" +
                         std::to_string(static_cast<int>(err)) +
                         R"(,"name":")" + auth_result_name(ZoomSDKAuthError_Unknown) +
                         R"(","auth_mode":")" + json_escape(g_current_auth_mode) +
                         "\"}");
    }
}

// ── Meeting failure names ────────────────────────────────────────────────────
// Keyed on the raw integer rather than the ObjC enum on purpose. The plugin
// classifies join failures by NUMERIC CODE (zoom_join::classify_join_failure in
// src/zoom-join-decision.h switches on 23/60/62/63/64/82/500..506), and those
// numbers are identical in Windows' MeetingFailCode and macOS'
// ZoomSDKMeetingError — only the spellings differ. So the code passes through
// untouched and this table only supplies the human-readable name for operator
// messages and support bundles, in the same MEETING_FAIL_* vocabulary the
// Windows engine emits. Do NOT switch on the ObjC enum names here: that would
// read as a translation and invite someone to "fix" the codes to match it.
static const char *meeting_fail_name(int code)
{
    switch (code) {
    case 1:   return "MEETING_FAIL_CONNECTION_ERR";
    case 2:   return "MEETING_FAIL_RECONNECT_ERR";
    case 3:   return "MEETING_FAIL_MMR_ERR";
    case 4:   return "MEETING_FAIL_PASSWORD_ERR";
    case 5:   return "MEETING_FAIL_SESSION_ERR";
    case 6:   return "MEETING_FAIL_MEETING_OVER";
    case 7:   return "MEETING_FAIL_MEETING_NOT_START";
    case 8:   return "MEETING_FAIL_MEETING_NOT_EXIST";
    case 9:   return "MEETING_FAIL_MEETING_USER_FULL";
    case 10:  return "MEETING_FAIL_CLIENT_INCOMPATIBLE";
    case 11:  return "MEETING_FAIL_NO_MMR";
    case 12:  return "MEETING_FAIL_CONFLOCKED";
    case 13:  return "MEETING_FAIL_MEETING_RESTRICTED";
    case 14:  return "MEETING_FAIL_MEETING_RESTRICTED_JBH";
    case 15:  return "MEETING_FAIL_CANNOT_EMIT_WEBREQUEST";
    case 16:  return "MEETING_FAIL_CANNOT_START_TOKENEXPIRE";
    case 19:  return "MEETING_FAIL_REGISTERWEBINAR_FULL";
    case 20:  return "MEETING_FAIL_REGISTERWEBINAR_HOSTREGISTER";
    case 21:  return "MEETING_FAIL_REGISTERWEBINAR_PANELISTREGISTER";
    case 22:  return "MEETING_FAIL_REGISTERWEBINAR_DENIED_EMAIL";
    case 23:  return "MEETING_FAIL_ENFORCE_LOGIN";
    case 50:  return "MEETING_FAIL_WRITE_CONFIG_FILE";
    case 60:  return "MEETING_FAIL_FORBID_TO_JOIN_INTERNAL_MEETING";
    case 62:  return "MEETING_FAIL_HOST_DISALLOW_OUTSIDE_USER_JOIN";
    case 63:  return "MEETING_FAIL_UNABLE_TO_JOIN_EXTERNAL_MEETING";
    case 64:  return "MEETING_FAIL_BLOCKED_BY_ACCOUNT_ADMIN";
    case 82:  return "MEETING_FAIL_NEED_SIGN_IN_FOR_PRIVATE_MEETING";
    case 500: return "MEETING_FAIL_APP_PRIVILEGE_TOKEN_ERROR";
    case 501: return "MEETING_FAIL_AUTHORIZED_USER_NOT_INMEETING";
    case 502: return "MEETING_FAIL_ON_BEHALF_TOKEN_CONFLICT_LOGIN_ERROR";
    case 503: return "MEETING_FAIL_USER_LEVEL_TOKEN_NOT_HAVE_HOST_ZAK_OBF";
    case 504: return "MEETING_FAIL_APP_CAN_NOT_ANONYMOUS_JOIN_MEETING";
    case 505: return "MEETING_FAIL_ON_BEHALF_TOKEN_INVALID";
    case 506: return "MEETING_FAIL_ON_BEHALF_TOKEN_NOT_MATCH_MEETING";
    default:  return "MEETING_FAIL_UNKNOWN";
    }
}

// ── Roster state ─────────────────────────────────────────────────────────────
// Mirrors ParticipantInfo in engine/src/main.cpp so `participants` is emitted
// byte for byte identically — the plugin's read side is shared and unchanged.
//
// The Windows engine guards this state with a mutex because the SDK fires its
// callbacks from arbitrary threads. Here everything — delegate callbacks and
// every command hopped over from the reader thread — runs on the main queue, so
// there is nothing to race with. That invariant is load-bearing: never touch
// g_roster from the reader thread.
struct ParticipantInfo {
    uint32_t user_id = 0;
    std::string display_name;
    std::string persistent_id;
    bool has_video = false;
    bool is_talking = false;
    bool is_muted = false;
    bool is_sharing_screen = false;
    bool is_host = false;
    bool is_me = false;
};

static std::vector<ParticipantInfo> g_roster;
static uint32_t g_active_speaker = 0;
static uint64_t g_meeting_generation = 0;
static uint64_t g_roster_revision = 0;

// Who is currently screen sharing, or 0. Written by the share delegate (main
// queue) and read by user_to_info, which also runs there; atomic because the
// share renderer's frame callback reads it from an SDK thread.
static std::atomic<uint32_t> g_active_share_user{0};
// C03 share generation: counts every change of g_active_share_user (start,
// stop, switch, restart) for the life of the process. Written under
// g_share_mtx together with the user. It rides on every share frame event (the
// generation the frame was written under) and on every roster (the generation
// is_sharing_screen describes), so the core can tell a frame of the current
// share from a leftover of an earlier one whichever of the two arrives first.
static std::atomic<uint64_t> g_share_generation{0};
// The generation g_roster's is_sharing_screen flags were built under. Captured
// by rebuild_roster with the flags (main queue, where the sharer also changes)
// so a roster never pairs one generation's flags with another's number.
static uint64_t g_roster_share_generation = 0;

static ZoomSDKMeetingService *meeting_service()
{
    return [[ZoomSDK sharedSDK] getMeetingService];
}

static ZoomSDKMeetingActionController *action_controller()
{
    ZoomSDKMeetingService *svc = meeting_service();
    return svc ? [svc getMeetingActionController] : nil;
}

static std::string to_utf8(NSString *s)
{
    if (!s) return {};
    const char *c = s.UTF8String;
    return c ? std::string(c) : std::string();
}

static ParticipantInfo user_to_info(ZoomSDKUserInfo *u)
{
    ParticipantInfo info;
    if (!u) return info;
    info.user_id      = [u getUserID];
    info.display_name = to_utf8([u getUserName]);
    if ([u respondsToSelector:@selector(getPersistentId)]) {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Warc-performSelector-leaks"
        info.persistent_id = to_utf8((NSString *)[u performSelector:@selector(getPersistentId)]);
#pragma clang diagnostic pop
    }
    info.has_video    = [u isVideoOn] ? true : false;
    info.is_talking   = [u isTalking] ? true : false;
    info.is_host      = [u isHost] ? true : false;
    info.is_me        = [u isMySelf] ? true : false;

    // Windows reads IsAudioMuted() directly; macOS only exposes a status enum,
    // so fold the three muted variants onto the same boolean.
    const ZoomSDKAudioStatus audio = [u getAudioStatus];
    info.is_muted = (audio == ZoomSDKAudioStatus_Muted ||
                     audio == ZoomSDKAudioStatus_MutedByHost ||
                     audio == ZoomSDKAudioStatus_MutedAllByHost);

    info.is_sharing_screen =
        info.user_id == g_active_share_user.load(std::memory_order_acquire);
    return info;
}

static void rebuild_roster()
{
    ZoomSDKMeetingActionController *ctrl = action_controller();
    if (!ctrl) return;
    NSArray *list = [ctrl getParticipantsList];
    if (!list) return;

    std::vector<ParticipantInfo> next;
    next.reserve(list.count);
    for (NSNumber *uid in list) {
        ZoomSDKUserInfo *user = [ctrl getUserByUserID:uid.unsignedIntValue];
        if (!user) continue;
        next.push_back(user_to_info(user));
    }
    g_roster = std::move(next);
    g_roster_share_generation = g_share_generation.load(std::memory_order_acquire);

    g_active_speaker = 0;
    for (const auto &p : g_roster) {
        if (p.is_talking) {
            g_active_speaker = p.user_id;
            break;
        }
    }
}

static void send_roster()
{
    ++g_roster_revision;
    std::string msg = R"({"cmd":"participants","meeting_generation":)" +
        std::to_string(g_meeting_generation) + R"(,"roster_revision":)" +
        std::to_string(g_roster_revision) + R"(,"share_generation":)" +
        std::to_string(g_roster_share_generation) + R"(,"active_speaker_id":)" +
        std::to_string(g_active_speaker) + R"(,"participants":[)";
    for (size_t i = 0; i < g_roster.size(); ++i) {
        const auto &p = g_roster[i];
        if (i) msg += ",";
        msg += R"({"id":)" + std::to_string(p.user_id) +
            R"(,"name":")" + json_escape(p.display_name) +
            R"(","persistent_id":")" + json_escape(p.persistent_id) +
            R"(","has_video":)" + (p.has_video ? "true" : "false") +
            R"(,"is_talking":)" + (p.is_talking ? "true" : "false") +
            R"(,"is_muted":)" + (p.is_muted ? "true" : "false") +
            R"(,"is_host":)" + (p.is_host ? "true" : "false") +
            R"(,"is_me":)" + (p.is_me ? "true" : "false") +
            R"(,"is_sharing_screen":)" +
            (p.is_sharing_screen ? "true" : "false") + "}";
    }
    msg += "]}";
    EngineIpc::write(msg);
}

// ── Meeting + roster delegate ────────────────────────────────────────────────
// Reproduces onMeetingStatusChanged / the participants-controller callbacks from
// engine/src/main.cpp. Every method of ZoomSDKMeetingActionControllerDelegate is
// @required (the protocol declares no @optional section), so the ones we do not
// use are stubbed rather than omitted — same shape as the Windows engine's block
// of empty overrides. An omitted @required method is an unrecognized-selector
// crash the moment the SDK calls it.
// #475 / Tier 0.13: the operator's takeover choice for the join in flight.
// Set from EVERY join line (never sticky — it ends their own Zoom client's
// session), read by -onEndOtherMeetingToJoinMeetingNotification:. Main queue
// only (handle_join and the delegate both run there).
static bool g_end_other_meeting = false;

@interface CVMeetingDelegate : NSObject <ZoomSDKMeetingServiceDelegate,
                                         ZoomSDKMeetingActionControllerDelegate>
@end

@implementation CVMeetingDelegate

- (void)onMeetingStatusChange:(ZoomSDKMeetingStatus)state
                 meetingError:(ZoomSDKMeetingError)error
                    EndReason:(EndMeetingReason)reason
{
    // First, on EVERY status, before the engine reacts (Windows
    // EngineComms::on_meeting_status): mic ownership drops synchronously and
    // the bank is released away from InMeeting.
    EngineCommsMac::instance().on_meeting_status(static_cast<int>(state));
    EngineIpc::write(R"({"cmd":"debug","stage":"meeting_status","status":)" +
                     std::to_string(static_cast<int>(state)) +
                     R"(,"result":)" + std::to_string(static_cast<int>(error)) + "}");

    switch (state) {
    case ZoomSDKMeetingStatus_InWaitingRoom:
        EngineIpc::write(R"({"cmd":"waiting_room"})");
        break;
    case ZoomSDKMeetingStatus_InMeeting: {
        ++g_meeting_generation;
        g_roster_revision = 0;
        EngineIpc::write(R"({"cmd":"joined"})");
        ZoomSDKMeetingActionController *ctrl = action_controller();
        if (!ctrl) {
            // Without it there is no roster at all (getParticipantsList and
            // getUserByUserID both live here), so say so rather than silently
            // reporting an empty meeting.
            EngineIpc::write(
                R"({"cmd":"debug","stage":"participants_controller","code":-1})");
            break;
        }
        ctrl.delegate = self;
        share_attach();
        rebuild_roster();
        send_roster();
        break;
    }
    case ZoomSDKMeetingStatus_Disconnecting:
    case ZoomSDKMeetingStatus_Ended: {
        handle_stop_media("meeting_left");
        ZoomSDKMeetingActionController *ctrl = action_controller();
        if (ctrl && ctrl.delegate == self) ctrl.delegate = nil;
        g_roster.clear();
        g_active_speaker = 0;
        EngineIpc::write(R"({"cmd":"left"})");
        break;
    }
    case ZoomSDKMeetingStatus_Failed: {
        handle_stop_media("meeting_failed");
        ZoomSDKMeetingActionController *ctrl = action_controller();
        if (ctrl && ctrl.delegate == self) ctrl.delegate = nil;
        g_roster.clear();
        g_active_speaker = 0;
        EngineIpc::write(R"({"cmd":"error","msg":"meeting_failed","code":)" +
                         std::to_string(static_cast<int>(error)) +
                         R"(,"reason":")" +
                         meeting_fail_name(static_cast<int>(error)) + "\"}");
        break;
    }
    default:
        break;
    }

    // A quit is waiting on this leave: resume it, but from a fresh main-queue
    // turn so unInitSDK never runs inside the SDK's own callback stack.
    if (g_quit_awaiting_end && engine_quit::meetingEnded(static_cast<int>(state)))
        dispatch_async(dispatch_get_main_queue(), ^{ finish_quit("meeting_ended"); });
}

// ── Join-time prompt: this account is already in the meeting (#475) ─────────
// The Windows engine's EngineConfigurationEvent answer, ported. Unanswered, the
// join hangs until the core's timeout. Answer NOW: the SDK owns both blocks and
// the choice was made before the join was sent. Never end the operator's other
// session unless this join asked to; otherwise Cancel and fail the join with
// "account-busy-elsewhere", which the core turns into the sentence offering
// "Join and end my other Zoom session".
- (void)onEndOtherMeetingToJoinMeetingNotification:(ZoomSDKError (^)(void))actionEndOtherMeeting
                                       actionCancel:(void (^)(void))actionCancel
{
    if (!actionEndOtherMeeting || !actionCancel) {
        EngineIpc::write(engine_join::endOtherMeetingUnanswerableLine());
        return;
    }
    const auto answer = engine_join::answerEndOtherMeeting(g_end_other_meeting);
    if (answer == engine_join::EndOtherMeetingAnswer::EndOther) {
        EngineIpc::write(engine_join::endOtherMeetingEventLine(answer));
        actionEndOtherMeeting();
        return;
    }
    actionCancel();
    EngineIpc::write(engine_join::endOtherMeetingEventLine(answer));
}

// ── Roster-affecting callbacks (the ones main.cpp acts on) ───────────────────
- (void)onUserJoin:(NSArray *)array { rebuild_roster(); send_roster(); }
- (void)onUserLeft:(NSArray *)array { rebuild_roster(); send_roster(); }
- (void)onUserNamesChanged:(NSArray<NSNumber *> *)userList { rebuild_roster(); send_roster(); }
- (void)onUserAudioStatusChange:(NSArray *)userAudioStatusArray { rebuild_roster(); send_roster(); }
- (void)onVideoStatusChange:(ZoomSDKVideoStatus)videoStatus UserID:(unsigned int)userID
{
    rebuild_roster();
    send_roster();
}

- (void)onUserActiveAudioChange:(NSArray *)useridArray
{
    // main.cpp's onUserActiveAudioChange: the head of the list is the active
    // speaker, and every id in it is currently talking.
    const uint32_t active =
        (useridArray.count > 0)
            ? [(NSNumber *)useridArray.firstObject unsignedIntValue]
            : 0;
    g_active_speaker = active;
    for (auto &p : g_roster) p.is_talking = false;
    for (NSNumber *uid in useridArray) {
        const uint32_t id = uid.unsignedIntValue;
        for (auto &p : g_roster) {
            if (p.user_id == id) p.is_talking = true;
        }
    }
    EngineIpc::write(R"({"cmd":"active_speaker","participant_id":)" +
                     std::to_string(active) + "}");
    send_roster();
}

- (void)onActiveSpeakerVideoUserChanged:(unsigned int)userID
{
    if (g_active_speaker == 0) g_active_speaker = userID;
    EngineIpc::write(R"({"cmd":"active_speaker","participant_id":)" +
                     std::to_string(userID) + "}");
}

// ── Required-but-unused (see the class comment) ──────────────────────────────
- (void)onUserInfoUpdate:(unsigned int)userID {}
- (void)onVirtualNameTagStatusChanged:(BOOL)bOn userID:(unsigned int)userID {}
- (void)onVirtualNameTagRosterInfoUpdated:(unsigned int)userID {}
- (void)onHostChange:(unsigned int)userID {}
- (void)onMeetingCoHostChanged:(unsigned int)userID isCoHost:(BOOL)isCoHost {}
- (void)onSpotlightVideoUserChange:(NSArray *)spotlightedUserList {}
- (void)onLowOrRaiseHandStatusChange:(BOOL)raise UserID:(unsigned int)userID {}
- (void)onJoinMeetingResponse:(ZoomSDKJoinMeetingHelper *)joinMeetingHelper {}
- (void)onMultiToSingleShareNeedConfirm:(ZoomSDKMultiToSingleShareConfirmHandler *)confirmHandle {}
- (void)onActiveVideoUserChanged:(unsigned int)userID {}
- (void)onHostAskUnmute {}
- (void)onHostAskStartVideo {}
- (void)onInvalidReclaimHostKey {}
- (void)onHostVideoOrderUpdated:(NSArray *)orderList {}
- (void)onLocalVideoOrderUpdated:(NSArray *)localOrderList {}
- (void)onFollowHostVideoOrderChanged:(BOOL)follow {}
- (void)onAllHandsLowered {}
- (void)onUserVideoQualityChanged:(ZoomSDKVideoQuality)quality userID:(unsigned int)userID {}
- (void)onChatMsgDeleteNotification:(NSString *)msgID
                  messageDeleteType:(ZoomSDKChatMessageDeleteType)deleteBy {}
- (void)onChatStatusChangedNotification:(ZoomSDKChatStatus *)chatStatus {}
- (void)onShareMeetingChatStatusChanged:(BOOL)isStart {}
- (void)onSuspendParticipantsActivities {}
- (void)onAllowParticipantsStartVideoNotification:(BOOL)allow {}
- (void)onAllowParticipantsRenameNotification:(BOOL)allow {}
- (void)onAllowParticipantsUnmuteSelfNotification:(BOOL)allow {}
- (void)onAllowParticipantsShareWhiteBoardNotification:(BOOL)allow {}
- (void)onMeetingLockStatus:(BOOL)isLock {}
- (void)onRequestLocalRecordingPrivilegeChanged:(ZoomSDKLocalRecordingRequestPrivilegeStatus)status {}
- (void)onAllowParticipantsRequestCloudRecording:(BOOL)allow {}
- (void)onInMeetingUserAvatarPathUpdated:(unsigned int)userID {}
- (void)onAICompanionActiveChangeNotice:(BOOL)active {}
- (void)onParticipantProfilePictureStatusChange:(BOOL)hidden {}
- (void)onVideoAlphaChannelStatusChanged:(BOOL)isAlphaModeOn {}
- (void)onFocusModeStateChanged:(BOOL)on {}
- (void)onFocusModeShareTypeChanged:(ZoomSDKFocusModeShareType)shareType {}
- (void)onMeetingQAStatusChanged:(BOOL)isMeetingQAFeatureOn {}
- (void)onCameraControlRequestReceived:(unsigned int)userId
                           requestType:(ZoomSDKCameraControlRequestType)requestType
                         actionApprove:(ZoomSDKError (^)(void))actionApprove
                         actionDecline:(ZoomSDKError (^)(void))actionDecline {}
- (void)onCameraControlRequestResult:(unsigned int)userId
                          resultType:(ZoomSDKCameraControlRequestResult)resultType {}
- (void)onMuteOnEntryStatusChange:(BOOL)enable {}
- (void)onMeetingTopicChanged:(NSString *)topic {}
- (void)onBotAuthorizerRelationChanged:(unsigned int)authorizeUserID {}
- (void)onCreateCompanionRelation:(unsigned int)parentUserID
                      childUserID:(unsigned int)childUserID {}
- (void)onRemoveCompanionRelation:(unsigned int)childUserID {}
- (void)onGrantCoOwnerPrivilegeChanged:(BOOL)canGrantOther {}
- (void)notifyToJoin3rdPartyTelephonyAudio:(NSString *)audioInfo {}

@end

static CVMeetingDelegate *g_meeting_delegate = nil;

// The join context is deliberately a never-released global. main.cpp keeps its
// JoinParam strings alive for the same reason: Join/joinMeeting: is asynchronous
// and this file is built without ARC, so releasing the context on return would
// risk pulling it out from under an in-flight call.
static ZoomSDKJoinMeetingElements *g_join_ctx = nil;

static NSString *ns_or_nil(const std::string &s)
{
    return s.empty() ? nil : [NSString stringWithUTF8String:s.c_str()];
}

// ── join / leave ─────────────────────────────────────────────────────────────
// Runs on the main queue. Mirrors the join branch of main.cpp's command loop,
// including the breadcrumb shape, so the two engines are diffable in a log.
static void handle_join(const std::string &line)
{
    const std::string meeting_id          = json_str(line, "meeting_id");
    const std::string passcode            = json_str(line, "passcode");
    std::string       display_name        = json_str(line, "display_name");
    const std::string on_behalf_token     = json_str(line, "on_behalf_token");
    const std::string user_zak            = json_str(line, "user_zak");
    const std::string app_privilege_token = json_str(line, "app_privilege_token");
    if (display_name.empty()) display_name = "CoreVideo Pro";
    // #475: an EXPLICIT per-join choice, re-read on every join so a takeover
    // can never leak into the next one and silently evict the operator's own
    // Zoom client.
    g_end_other_meeting = engine_join::joinRequestsEndOtherMeeting(line);
    // Windows main.cpp:1536. Pro never sends the flag (Private comms governs).
    EngineCommsMac::instance().set_capture_only(
        line.find("\"capture_only\":true") != std::string::npos);

    EngineIpc::write(R"({"cmd":"debug","stage":"join_received","meeting_id":")" +
        json_escape(meeting_id) + R"(","has_on_behalf_token":)" +
        std::string(on_behalf_token.empty() ? "false" : "true") +
        R"(,"has_user_zak":)" +
        std::string(user_zak.empty() ? "false" : "true") +
        R"(,"has_app_privilege_token":)" +
        std::string(app_privilege_token.empty() ? "false" : "true") + "}");

    ZoomSDKMeetingService *svc = meeting_service();
    if (!svc) {
        EngineIpc::write(
            R"({"cmd":"error","msg":"meeting_service_unavailable","stage":"join",)"
            R"("reason":"getMeetingService returned nil; the SDK is not )"
            R"(authenticated or was not initialized."})");
        return;
    }

    if (!g_meeting_delegate) g_meeting_delegate = [[CVMeetingDelegate alloc] init];
    svc.delegate = g_meeting_delegate;
    // The SDK's default UI would put its own "end other meeting?" alert in
    // front of the delegate, from a headless engine nobody is looking at.
    // Hide it so the prompt reaches -onEndOtherMeetingToJoinMeetingNotification:,
    // and never let the SDK end the operator's other session on its own.
    if (ZoomSDKMeetingConfiguration *config = [svc getMeetingConfiguration]) {
        config.hideEndOtherMeetingAlert = YES;
        config.enableAutoEndOtherMeeting = NO;
    }

    long long meeting_number = 0;
    try {
        meeting_number = std::stoll(meeting_id);
    } catch (...) {
        EngineIpc::write(R"({"cmd":"error","msg":"invalid_meeting_id"})");
        return;
    }

    g_join_ctx = [[ZoomSDKJoinMeetingElements alloc] init];
    g_join_ctx.userType          = ZoomSDKUserType_WithoutLogin;
    g_join_ctx.meetingNumber     = meeting_number;
    g_join_ctx.displayName       = [NSString stringWithUTF8String:display_name.c_str()];
    g_join_ctx.password          = ns_or_nil(passcode);
    g_join_ctx.onBehalfToken     = ns_or_nil(on_behalf_token);
    g_join_ctx.zak               = ns_or_nil(user_zak);
    g_join_ctx.appPrivilegeToken = ns_or_nil(app_privilege_token);
    g_join_ctx.isNoVideo         = NO;
    g_join_ctx.isNoAudio         = NO;
    g_join_ctx.isMyVoiceInMix    = YES;
    // Match the Windows engine's raw-media negotiation exactly: the plugin's
    // read side assumes 48 kHz PCM and full-range BT.709 I420.
    g_join_ctx.audioRawdataSamplingRate = ZoomSDKAudioRawdataSamplingRate_48K;
    g_join_ctx.videoRawdataColorspace   = ZoomSDKVideoRawdataColorspace_BT709_F;
    // Mono raw audio (the SDK default), matching the Windows Pro engine: the
    // ISO-2 recording stems assume mono Zoom sources (up-mixed L=R at the
    // encoder), so requesting stereo here would change recording semantics —
    // decide that product-wide, not in a platform port.

    const ZoomSDKError err = [svc joinMeeting:g_join_ctx];
    EngineIpc::write(R"({"cmd":"debug","stage":"after_join","code":)" +
                     std::to_string(static_cast<int>(err)) + "}");
    if (err != ZoomSDKError_Success) {
        // A synchronous rejection means onMeetingStatusChange will never fire,
        // so without this the plugin waits on a status that is not coming and
        // eventually reports the engine as hung — blaming the transport for a
        // rejected argument.
        //
        // Deliberately NOT reported as "meeting_failed": that message carries a
        // MeetingFailCode, and this is a ZoomSDKError from the call itself. The
        // two enums overlap numerically (5 is InvalidParameter here but
        // MEETING_FAIL_SESSION_ERR there), so reusing it would hand the plugin's
        // error catalog a confidently wrong diagnosis.
        // Same event shape as the Windows engine's synchronous join failure
        // ({stage,msg,code,reason}) so the core's join-error handling and the
        // plugin-side error catalog work unchanged across platforms.
        EngineIpc::write(R"({"cmd":"error","stage":"join","msg":"join_failed","code":)" +
                         std::to_string(static_cast<int>(err)) +
                         R"(,"reason":")" + zoom_sdk_error_name(err) +
                         R"(","detail":"joinMeeting: was rejected by the Meeting SDK )"
                         R"(before contacting Zoom. Check the meeting number and join tokens."})");
    }
}

static void handle_leave()
{
    if (g_capture_requested) handle_stop_media("leave_requested");
    ZoomSDKMeetingService *svc = meeting_service();
    if (svc) [svc leaveMeetingWithCmd:LeaveMeetingCmd_Leave];
}

// ── Raw media: shared helpers ────────────────────────────────────────────────
// Same validators as engine/src/main.cpp. A source uuid becomes part of a POSIX
// shm object name, so the character set is deliberately narrow.
static uint32_t json_uint(const std::string &json, const std::string &key)
{
    const std::string needle = "\"" + key + "\":";
    auto pos = json.find(needle);
    if (pos == std::string::npos) return 0;
    pos += needle.size();
    try {
        return static_cast<uint32_t>(std::stoul(json.substr(pos)));
    } catch (...) {
        return 0;
    }
}

static bool is_valid_source_uuid(const std::string &uuid)
{
    if (uuid.empty() || uuid.size() > 64) return false;
    return std::all_of(uuid.begin(), uuid.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

static ZoomSDKRawDataController *raw_data_controller()
{
    return [[ZoomSDK sharedSDK] getRawDataController];
}

// Seqlock write, byte-identical to the Windows engine's: bump the sequence to an
// odd value, publish the header, copy the payload, then bump it to even. The
// plugin's reader spins until it sees a stable even sequence, so an odd value
// means "a write is in flight, discard".
static uint32_t shm_seq_begin(uint32_t current)
{
    uint32_t seq = current + 1;
    if ((seq & 1u) == 0) ++seq;
    return seq;
}

// ── Raw video ────────────────────────────────────────────────────────────────
// One ZoomSDKRenderer per participant, fanned out to every source uuid bound to
// that participant — the same shape as ParticipantSubscription in
// engine/src/engine-video.cpp, and for the same reason: two OBS sources showing
// the same participant must not cost two Zoom subscriptions.
//
// The SDK delivers onRawDataReceived: on its own thread, so unlike the roster
// this state IS mutex-guarded. CVRenderer tracks the participant and destruction flag and
// forwards into C++ — keeping the containers at file scope avoids non-trivial
// C++ ivars inside an ObjC class.
struct VideoTarget {
    ShmRegion shm;
    // ISO arrival ring (shared/iso-video-ring.h): every published frame of a
    // source the core is ISO-recording, so the file does not depend on which
    // frames the Program tick happened to sample. Created on demand.
    ShmRegion iso_shm;
    bool      iso_fail_reported = false;
    uint32_t requested_resolution = 1;
    uint64_t  frame_count = 0;
    uint32_t  last_beacon_w = 0;    // beacon dedup: emit on dims change
    uint32_t  last_beacon_h = 0;
    bool      shm_fail_reported = false;
};

@class CVRenderer;
struct VideoSubscription {
    uint32_t participant_id = 0;
    ZoomSDKRenderer *renderer = nil;
    CVRenderer *delegate = nil;
    uint64_t renderer_epoch = 0;    // changes even when a replacement reuses a delegate address
    uint64_t binding_id = 0;
    unsigned attempts = 0;         // consecutive attaches without a published frame
    std::unordered_map<std::string, VideoTarget> targets;
    uint32_t requested_resolution() const {
        uint32_t tier = 0;
        for (const auto &target : targets)
            tier = std::max(tier, target.second.requested_resolution);
        return tier;
    }
    // Per-frame limited-range normalization, the Windows engine's
    // ParticipantSubscription state (engine-video.cpp:228-250). One tracker per
    // subscription, like Windows: every fan-out target carries the same frame.
    // Guarded by g_video_mtx (held in video_on_frame).
    I420ContentRangeTracker range_tracker;
    ZoomRangeExcursionProbe range_probe;
    uint64_t limited_frames = 0;
};

// COREVIDEO_ZOOM_RANGE_CORRECTION=0 is the same env rollback as Windows
// (engine-video.cpp:56-58): back to the SDK's isLimitedI420 flag alone.
static bool zoom_range_correction_enabled()
{
    static const bool enabled = [] {
        const char *v = std::getenv("COREVIDEO_ZOOM_RANGE_CORRECTION");
        return !v || v[0] != '0' || v[1] != '\0';
    }();
    return enabled;
}

static bool zoom_range_diagnostics_enabled()
{
    static const bool enabled = [] {
        const char *v = std::getenv("COREVIDEO_ZOOM_RANGE_DIAGNOSTICS");
        return v && v[0] == '1' && v[1] == '\0';
    }();
    return enabled;
}

// valid_i420_frame's 8192x8192 ceiling: the largest frame either path accepts
// (the SHM is sized per frame by *_ensure_shm, so this is a sanity bound, not
// the SHM capacity). The per-thread scratch keeps its high-water size.
static constexpr size_t kMaxPreparedYLen = static_cast<size_t>(8192) * 8192;

static std::mutex g_video_mtx;
static std::unordered_map<uint32_t, VideoSubscription> g_video;      // by participant
static std::unordered_map<std::string, uint32_t> g_source_participant;
static bool g_raw_media_active = false;

static void video_on_frame(uint32_t participant_id, uint64_t epoch, ZoomSDKYUVRawDataI420 *data);

static uint64_t g_next_video_binding = 0;
static uint64_t g_next_renderer_epoch = 0;
static constexpr unsigned kMaxCameraAttempts = 4;
static void schedule_video_retry_locked(const VideoSubscription &sub);
static void report_video_failure_locked(const VideoSubscription &sub, const char *failed_stage,
                                        std::optional<int> code, const std::string &failures);

@interface CVRenderer : NSObject <ZoomSDKRendererDelegate>
{
    uint32_t _participantId;
    uint64_t _epoch;
    std::atomic<bool> _destroyed;
}
- (BOOL)isDestroyed;
- (instancetype)initWithParticipant:(uint32_t)participantId epoch:(uint64_t)epoch;
@end

@implementation CVRenderer

- (instancetype)initWithParticipant:(uint32_t)participantId epoch:(uint64_t)epoch
{
    if ((self = [super init])) {
        _participantId = participantId;
        _epoch = epoch;
        _destroyed.store(false);
    }
    return self;
}

- (void)onRawDataReceived:(ZoomSDKYUVRawDataI420 *)data
{
    video_on_frame(_participantId, _epoch, data);
}

- (void)onSubscribedUserDataOn
{
    EngineIpc::write(R"({"cmd":"debug","stage":"video_raw_status","participant_id":)" +
                     std::to_string(_participantId) + R"(,"status":1})");
}

- (void)onSubscribedUserDataOff
{
    EngineIpc::write(R"({"cmd":"debug","stage":"video_raw_status","participant_id":)" +
                     std::to_string(_participantId) + R"(,"status":0})");
}

- (void)onSubscribedUserLeft {}

- (BOOL)isDestroyed { return _destroyed.load(); }

- (void)onRendererBeDestroyed
{
    // The SDK may call synchronously inside subscribe/destroy while we hold
    // g_video_mtx. Mark the pointer unusable now; reconcile on the main queue.
    if (_destroyed.exchange(true)) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        std::lock_guard<std::mutex> lock(g_video_mtx);
        auto it = g_video.find(_participantId);
        if (it == g_video.end() || it->second.delegate != self) return;
        it->second.renderer = nil;
        it->second.renderer_epoch = 0;
        [it->second.delegate release];
        it->second.delegate = nil;
        if (it->second.attempts == 0) // the previous renderer had delivered frames
            schedule_video_retry_locked(it->second);
        else
            report_video_failure_locked(it->second, "renderer_destroyed", std::nullopt, "");
    });
}

@end

static ZoomSDKResolution sdk_resolution(uint32_t resolution)
{
    switch (resolution) {
    case 0:  return ZoomSDKResolution_360P;
    case 2:  return ZoomSDKResolution_1080P;
    case 1:
    default: return ZoomSDKResolution_720P;
    }
}

// Validate a frame and CROP it to even dimensions, reporting the cropped size
// through w/h.
//
// The SHM payload is laid out as y_len + y_len/4 + y_len/4, which only describes
// an I420 frame whose width and height are both even — for odd dimensions the
// real chroma planes are ceil(w/2) x ceil(h/2), which is larger than y_len/4.
// engine-video.cpp and engine-share.cpp handle that by REJECTING odd frames.
// That is fine for camera video, which is always even, and quietly fatal for
// screen share: a shared window is whatever size the window happens to be, and
// on macOS that is routinely odd (observed 1728x1117), so every single share
// frame was discarded as invalid and the source stayed black.
//
// Cropping one row/column is imperceptible and keeps the wire format and the
// plugin's reader exactly as they are, so that is what we do instead. The
// caller must keep the ORIGINAL width for stride arithmetic — see
// copy_i420_even.
static bool valid_i420_frame(ZoomSDKYUVRawDataI420 *data, uint32_t &w, uint32_t &h,
                             size_t &y_len)
{
    if (w == 0 || h == 0) return false;
    if (w > 8192 || h > 8192) return false;
    if (![data getYBuffer] || ![data getUBuffer] || ![data getVBuffer]) return false;

    w &= ~1u;
    h &= ~1u;
    if (w == 0 || h == 0) return false;

    y_len = static_cast<size_t>(w) * static_cast<size_t>(h);
    return true;
}

// Copy an I420 frame into the SHM payload, cropping to the even dimensions
// valid_i420_frame settled on. `src_w` is the frame's real width, which sets the
// source strides: the macOS SDK exposes no stride accessors on
// ZoomSDKYUVRawDataI420, so planes are assumed tightly packed at w and
// ceil(w/2). When nothing was cropped this degenerates to the same three plain
// memcpys the Windows engine does.
static void copy_i420_even(char *dst, ZoomSDKYUVRawDataI420 *data,
                           uint32_t w, uint32_t h, uint32_t src_w)
{
    i420_pack_even(reinterpret_cast<uint8_t *>(dst),
                   reinterpret_cast<const uint8_t *>([data getYBuffer]),
                   reinterpret_cast<const uint8_t *>([data getUBuffer]),
                   reinterpret_cast<const uint8_t *>([data getVBuffer]), w, h, src_w);
}

static bool video_ensure_shm(VideoTarget &target, const std::string &source_uuid,
                             size_t y_len)
{
    const size_t total = sizeof(ShmFrameHeader) + y_len + y_len / 4 + y_len / 4;
    if (total < y_len) return false;
    if (target.shm.ptr && target.shm.size >= total) return true;

    const std::string region_name = EngineIpc::shm_prefix() + source_uuid;
    return shm_region_create(target.shm, region_name, total);
}

static void video_on_frame(uint32_t participant_id, uint64_t epoch, ZoomSDKYUVRawDataI420 *data)
{
    if (!data) return;
    const uint32_t src_w = [data getStreamWidth];
    const uint32_t src_h = [data getStreamHeight];
    uint32_t w = src_w, h = src_h;
    size_t y_len = 0;
    if (!valid_i420_frame(data, w, h, y_len)) {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"video_frame_invalid","participant_id":)" +
            std::to_string(participant_id) + R"(,"w":)" + std::to_string(src_w) +
            R"(,"h":)" + std::to_string(src_h) + "}");
        return;
    }

    // try_lock, never block: this runs on an SDK raw-data thread, and the SDK
    // may wait for in-flight callbacks inside unSubscribe/destroyRender — which
    // the main thread calls while holding g_video_mtx. Blocking here would
    // recreate the renderer-teardown deadlock as an ABBA variant. Losing one
    // frame under contention is invisible at 25–30 fps.
    std::unique_lock<std::mutex> lock(g_video_mtx, std::try_to_lock);
    if (!lock.owns_lock()) return;
    auto sub = g_video.find(participant_id);
    if (sub == g_video.end() || sub->second.renderer_epoch != epoch || [sub->second.delegate isDestroyed]) return;

    // Limited-range normalization (owner decision D1, mac Tiles Task 5): the
    // SDK flag can stay limited while raw content alternates between full and
    // studio swing, which pulsed the Windows Tiles soak's brightness
    // (docs/archive/qa/tiles-live-soak-2026-09-07.md). Classify from content
    // evidence exactly like engine-video.cpp:228-250 — on the SDK's raw Y plane,
    // once per frame (cheap: every 64th sample), under g_video_mtx because the
    // tracker is per-subscription state.
    VideoSubscription &vsub = sub->second;
    const bool sdkLimited = [data isLimitedI420];
    const auto *rawY = reinterpret_cast<const uint8_t *>([data getYBuffer]);
    bool limited = sdkLimited;
    if (zoom_range_correction_enabled()) {
        const auto decision = vsub.range_tracker.classify(rawY, y_len, sdkLimited);
        limited = decision.limited;
        if (decision.transition) {
            EngineIpc::write(R"({"cmd":"debug","stage":"video_range_classified","participant_id":)" +
                             std::to_string(participant_id) + ",\"sdkLimited\":" +
                             (sdkLimited ? "true" : "false") + ",\"contentLimited\":" +
                             (limited ? "true" : "false") + ",\"matchedCompression\":" +
                             (decision.matchedCompression ? "true" : "false") +
                             ",\"outside\":" + std::to_string(decision.outside) +
                             ",\"sampled\":" + std::to_string(decision.sampled) + '}');
        }
    }
    if (limited && (++vsub.limited_frames == 1 || vsub.limited_frames % 100 == 0))
        EngineIpc::write(R"({"cmd":"debug","stage":"video_limited_range_expanded","count":)" +
                         std::to_string(vsub.limited_frames) + "}");

    // A limited frame is packed and expanded ONCE into a per-thread scratch
    // frame (the Windows I420RangeNormalizer shape), with g_video_mtx RELEASED
    // so the other feeds' try_lock does not fail across the expansion, and
    // before any target's sequence goes odd so the seqlock window holds only a
    // memcpy. The lock is then re-taken (still try_lock: same deadlock rule as
    // above) and the subscription re-found, since it may have gone meanwhile.
    const uint8_t *prepared = nullptr;
    if (limited) {
        thread_local I420EvenFrame scratch;
        prepared = i420_prepare_with_lock_released(lock, [&] {
            return scratch.prepare(rawY, reinterpret_cast<const uint8_t *>([data getUBuffer]),
                                   reinterpret_cast<const uint8_t *>([data getVBuffer]),
                                   w, h, src_w, /*limited=*/true, kMaxPreparedYLen);
        });
        if (!prepared) return;
        sub = g_video.find(participant_id);
        if (sub == g_video.end() || sub->second.renderer_epoch != epoch || [sub->second.delegate isDestroyed]) return;
    }
    VideoSubscription &live = sub->second;
    const size_t frame_bytes = y_len + 2 * (y_len / 4);

    if (zoom_range_diagnostics_enabled()) {
        // Raw SDK luma vs what is published (the prepared frame when expanded,
        // else the raw plane itself), once per frame.
        if (auto excursion = live.range_probe.observe(
                rawY, prepared ? prepared : rawY, y_len, sdkLimited, limited)) {
            const auto sample = [](const ZoomRangeExcursionProbe::Sample &s) {
                return "{\"rawMean\":" + std::to_string(s.rawMean) +
                       ",\"publishedMean\":" + std::to_string(s.publishedMean) +
                       ",\"rawBelow16\":" + std::to_string(s.rawBelow16) +
                       ",\"rawAbove235\":" + std::to_string(s.rawAbove235) +
                       ",\"sampled\":" + std::to_string(s.sampled) +
                       ",\"sdkLimited\":" + (s.sdkLimited ? "true" : "false") +
                       ",\"effectiveLimited\":" + (s.effectiveLimited ? "true" : "false") + '}';
            };
            EngineIpc::write(R"({"cmd":"debug","stage":"video_range_excursion","participant_id":)" +
                             std::to_string(participant_id) + ",\"before\":" + sample(excursion->before) +
                             ",\"flash\":" + sample(excursion->flash) +
                             ",\"after\":" + sample(excursion->after) + '}');
        }
    }

    const bool first_renderer_frame = live.attempts != 0;
    for (auto &entry : live.targets) {
        const std::string &source_uuid = entry.first;
        VideoTarget &target = entry.second;

        if (!video_ensure_shm(target, source_uuid, y_len) || !target.shm.ptr) {
            // Once per failure episode, not once per frame.
            if (!target.shm_fail_reported) {
                target.shm_fail_reported = true;
                EngineIpc::write(
                    R"({"cmd":"debug","stage":"video_shm_create_failed","source_uuid":")" +
                    source_uuid + R"(","participant_id":)" +
                    std::to_string(participant_id) + R"(,"w":)" + std::to_string(w) +
                    R"(,"h":)" + std::to_string(h) + "}");
                EngineIpc::write(
                    R"({"cmd":"error","msg":"shm_create_failed","source_uuid":")" +
                    source_uuid + R"(","participant_id":)" +
                    std::to_string(participant_id) + R"(,"w":)" + std::to_string(w) +
                    R"(,"h":)" + std::to_string(h) + "}");
            }
            continue;
        }
        if (target.shm_fail_reported) {
            target.shm_fail_reported = false;
            EngineIpc::write(
                R"({"cmd":"debug","stage":"video_shm_recovered","source_uuid":")" +
                source_uuid + R"(","participant_id":)" +
                std::to_string(participant_id) + "}");
        }

        auto *hdr    = static_cast<ShmFrameHeader *>(target.shm.ptr);
        auto *pixels = static_cast<char *>(target.shm.ptr) + sizeof(ShmFrameHeader);
        const uint32_t seq = shm_seq_begin(hdr->sequence);
        hdr->sequence = seq;
        std::atomic_thread_fence(std::memory_order_release);
        hdr->width  = w;
        hdr->height = h;
        hdr->y_len  = static_cast<uint32_t>(y_len);

        if (prepared) std::memcpy(pixels, prepared, frame_bytes);
        else copy_i420_even(pixels, data, w, h, src_w);
        std::atomic_thread_fence(std::memory_order_release);
        hdr->sequence = seq + 1;

        // ISO arrival ring: the same picture and sequence just published, so
        // the core can record every arrival of an ISO-armed source.
        if (const uint32_t iso_epoch = IsoVideoDemand::instance().get(source_uuid)) {
            const bool mapped = target.iso_shm.ptr ||
                shm_region_create(target.iso_shm, EngineIpc::shm_prefix() + source_uuid + "-iso",
                                  zoom_iso::bytes);
            const auto captured = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count() / 100;
            const auto *published = reinterpret_cast<const uint8_t *>(pixels);
            const bool wrote = mapped &&
                zoom_iso::write(target.iso_shm.ptr, target.iso_shm.size, iso_epoch, seq + 1, w, h,
                                published, published + y_len, published + y_len + y_len / 4, captured);
            if (!wrote && !target.iso_fail_reported) {
                target.iso_fail_reported = true;  // once per failure episode
                EngineIpc::write("{\"cmd\":\"error\",\"stage\":\"iso_video\",\"reason\":\"arrival_ring_write_failed\"}");
            } else if (wrote) {
                target.iso_fail_reported = false;
            }
        } else if (target.iso_shm.ptr) {
            shm_region_destroy(target.iso_shm);
        }

        live.attempts = 0; // a frame reached SHM; a subsequent outage starts a new budget
        ++target.frame_count;
        if (target.frame_count == 1 && (w != src_w || h != src_h)) {
            EngineIpc::write(
                R"({"cmd":"debug","stage":"video_frame_cropped_to_even","source_uuid":")" +
                source_uuid + R"(","src_w":)" + std::to_string(src_w) +
                R"(,"src_h":)" + std::to_string(src_h) + R"(,"w":)" +
                std::to_string(w) + R"(,"h":)" + std::to_string(h) + "}");
        }
        if (target.frame_count == 1 || target.frame_count % 120 == 0) {
            EngineIpc::write(
                R"({"cmd":"debug","stage":"video_frame_received","source_uuid":")" +
                source_uuid + R"(","participant_id":)" +
                std::to_string(participant_id) + R"(,"count":)" +
                std::to_string(target.frame_count) + R"(,"w":)" + std::to_string(w) +
                R"(,"h":)" + std::to_string(h) + "}");
        }

        // Pro protocol: "frame" pipe events are DISCOVERY beacons (first frame,
        // dims change, every 30th), never per-frame — the core polls the SHM
        // region at tick rate and per-frame events would saturate the pipe
        // (mirrors engine-video.cpp). A dims change also tells the core to
        // remap a region the resize above just recreated.
        const bool dimsChanged = w != target.last_beacon_w || h != target.last_beacon_h;
        if (first_renderer_frame || target.frame_count == 1 || dimsChanged || target.frame_count % 30 == 0) {
            target.last_beacon_w = w;
            target.last_beacon_h = h;
            EngineIpc::write(
                R"({"cmd":"frame","source_uuid":")" + source_uuid +
                R"(","participant_id":)" + std::to_string(participant_id) +
                R"(,"w":)" + std::to_string(w) + R"(,"h":)" + std::to_string(h) + "}");
        }
    }
}

// Caller must hold g_video_mtx.
static void video_release_renderer_locked(VideoSubscription &sub)
{
    if (sub.renderer && ![sub.delegate isDestroyed]) {
        // destroyRender may invoke its delegate synchronously. Detach before
        // our deliberate teardown so it cannot schedule SDK-loss recovery.
        sub.renderer.delegate = nil;
        [sub.renderer unSubscribe];
        ZoomSDKRawDataController *rdc = raw_data_controller();
        if (rdc) [rdc destroyRender:sub.renderer];
    }
    sub.renderer = nil;
    sub.renderer_epoch = 0;
    [sub.delegate release];
    sub.delegate = nil;
}

static void video_teardown_locked(uint32_t participant_id)
{
    auto it = g_video.find(participant_id);
    if (it == g_video.end()) return;
    video_release_renderer_locked(it->second);
    for (auto &t : it->second.targets) {
        shm_region_destroy(t.second.shm);
        shm_region_destroy(t.second.iso_shm);
    }
    g_video.erase(it);
}

static void attach_video_locked(VideoSubscription &sub);

static void video_subscribe(uint32_t participant_id, const std::string &source_uuid,
                            uint32_t resolution)
{
    if (participant_id == 0) {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"video_subscribe_skipped","source_uuid":")" +
            source_uuid + R"(","participant_id":0,"reason":"missing_participant"})");
        return;
    }
    if (resolution > 2) resolution = 1;

    std::lock_guard<std::mutex> lock(g_video_mtx);

    // Bound distinct video sources exactly like engine-video.cpp: each source
    // backs an SHM region, so an unbounded map is an unbounded region leak.
    // Re-registering an existing source never counts against the cap.
    constexpr size_t kMaxVideoSources = 32;
    if (g_source_participant.find(source_uuid) == g_source_participant.end() &&
        g_source_participant.size() >= kMaxVideoSources) {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"video_subscribe_rejected_capacity","source_uuid":")" +
            source_uuid + R"(","participant_id":)" +
            std::to_string(participant_id) + R"(,"limit":)" +
            std::to_string(kMaxVideoSources) + "}");
        return;
    }

    // Rebinding a source to a different participant must release the old one.
    auto bound = g_source_participant.find(source_uuid);
    if (bound != g_source_participant.end() && bound->second != participant_id) {
        auto old = g_video.find(bound->second);
        if (old != g_video.end()) {
            auto t = old->second.targets.find(source_uuid);
            if (t != old->second.targets.end()) {
                shm_region_destroy(t->second.shm);
                shm_region_destroy(t->second.iso_shm);
                old->second.targets.erase(t);
            }
            if (old->second.targets.empty()) video_teardown_locked(bound->second);
        }
    }
    g_source_participant[source_uuid] = participant_id;

    auto [it, inserted] = g_video.try_emplace(participant_id);
    auto &sub = it->second;
    auto [target, added] = sub.targets.try_emplace(source_uuid);
    const bool changed = added || target->second.requested_resolution != resolution;
    target->second.requested_resolution = resolution;
    if (inserted) {
        sub.binding_id = ++g_next_video_binding;
        sub.participant_id = participant_id;
    } else if (changed && !sub.renderer && sub.attempts == kMaxCameraAttempts) {
        sub.attempts = 0; // new demand after exhaustion gets a fresh bounded attempt
    } else {
        return; // fan-out shares the live renderer or its pending retry
    }
    if (g_raw_media_active) {
        attach_video_locked(sub);
    } else {
        EngineIpc::write(R"({"cmd":"debug","stage":"video_subscribe_deferred","source_uuid":")" +
                         source_uuid + R"(","participant_id":)" + std::to_string(participant_id) + "}");
    }
}

static void schedule_video_retry_locked(const VideoSubscription &sub)
{
    if (!g_capture_requested || !g_raw_media_active || sub.attempts >= kMaxCameraAttempts) return;
    const uint32_t pid = sub.participant_id;
    const uint64_t binding = sub.binding_id;
    const int64_t delay = NSEC_PER_SEC * (1LL << (std::max(1u, sub.attempts) - 1));
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, delay), dispatch_get_main_queue(), ^{
        std::lock_guard<std::mutex> lock(g_video_mtx);
        auto it = g_video.find(pid);
        if (g_capture_requested && g_raw_media_active && it != g_video.end() &&
            it->second.binding_id == binding && !it->second.renderer)
            attach_video_locked(it->second);
    });
}

// Caller holds g_video_mtx. The entry and all its SHM targets survive failure.
static void attach_video_locked(VideoSubscription &sub)
{
    ++sub.attempts;
    const uint32_t participant_id = sub.participant_id;
    const uint32_t resolution = sub.requested_resolution();
    const std::string &source_uuid = sub.targets.begin()->first;
    ZoomSDKRawDataController *rdc = raw_data_controller();
    const char *failed_stage = "raw_data_controller_unavailable";
    std::optional<int> sdk_code;
    std::string failures;
    const auto recordFailure = [&](const char *stage, int tier, std::optional<int> code) {
        failed_stage = stage;
        sdk_code = code;
        if (!failures.empty()) failures += ",";
        failures += R"({"stage":")" + std::string(stage) + R"(","resolution":)" + std::to_string(tier) +
                    (code ? R"(,"code":)" + std::to_string(*code) : "") + "}";
    };
    // Walk the requested resolution down on failure, exactly as the Windows
    // engine does — a 1080p subscription that the account or link will not carry
    // should degrade, not drop the participant entirely.
    for (int candidate = static_cast<int>(resolution); rdc && candidate >= 0; --candidate) {
        ZoomSDKRenderer *renderer = nil;
        const ZoomSDKError create_err = [rdc createRender:&renderer];
        if (create_err != ZoomSDKError_Success || !renderer) {
            recordFailure(create_err == ZoomSDKError_Success ? "create_renderer_returned_nil" : "create_renderer",
                          candidate, static_cast<int>(create_err));
            EngineIpc::write(corevideo::engine::evidence::createRendererFailed(
                source_uuid, participant_id, static_cast<int>(create_err), candidate));
            continue;
        }

        const uint64_t epoch = ++g_next_renderer_epoch;
        CVRenderer *delegate = [[CVRenderer alloc] initWithParticipant:participant_id epoch:epoch];
        renderer.delegate = delegate;

        const ZoomSDKError res_err =
            [renderer setResolution:sdk_resolution(static_cast<uint32_t>(candidate))];
        EngineIpc::write(corevideo::engine::evidence::setResolution(
            source_uuid, participant_id, static_cast<int>(res_err), candidate));
        if (res_err != ZoomSDKError_Success)
            recordFailure("set_resolution", candidate, static_cast<int>(res_err));

        if ([delegate isDestroyed]) {
            recordFailure("renderer_destroyed", candidate, std::nullopt);
            [delegate release];
            continue;
        }
        const ZoomSDKError sub_err =
            [renderer subscribe:participant_id rawDataType:ZoomSDKRawDataType_Video];
        EngineIpc::write(corevideo::engine::evidence::videoSubscribe(
            source_uuid, participant_id, static_cast<int>(sub_err), candidate));
        if ([delegate isDestroyed]) {
            recordFailure("renderer_destroyed", candidate, std::nullopt);
            [delegate release];
            continue;
        }
        if (sub_err == ZoomSDKError_Success) {
            sub.renderer = renderer;
            sub.renderer_epoch = epoch;
            sub.delegate = delegate;
            if (static_cast<uint32_t>(candidate) != resolution) {
                EngineIpc::write(corevideo::engine::evidence::resolutionDowngraded(
                    source_uuid, participant_id, static_cast<int>(resolution), candidate));
            }
            return;
        }

        recordFailure("subscribe", candidate, static_cast<int>(sub_err));
        renderer.delegate = nil;
        [delegate release];
        [rdc destroyRender:renderer];
    }

    EngineIpc::write(corevideo::engine::evidence::subscribeFailedAll(
        source_uuid, participant_id, static_cast<int>(resolution)));
    report_video_failure_locked(sub, failed_stage, sdk_code, failures);
}

static void report_video_failure_locked(const VideoSubscription &sub, const char *failed_stage,
                                        std::optional<int> sdk_code, const std::string &failures)
{
    const bool retry = sub.attempts < kMaxCameraAttempts;
    const std::string event = retry
        ? R"({"cmd":"debug","stage":"video_subscribe_retry")"
        : R"({"cmd":"error","msg":"video_subscribe_failed")";
    EngineIpc::write(event + R"(,"source_uuid":")" + sub.targets.begin()->first +
                     R"(","participant_id":)" + std::to_string(sub.participant_id) +
                     R"(,"failed_stage":")" + failed_stage + "\"" +
                     (sdk_code ? R"(,"code":)" + std::to_string(*sdk_code) : "") +
                     R"(,"requested":)" + std::to_string(sub.requested_resolution()) +
                     R"(,"attempt":)" + std::to_string(sub.attempts) +
                     R"(,"failures":[)" + failures + "]}");
    if (retry) schedule_video_retry_locked(sub);
}

static void video_unsubscribe(const std::string &source_uuid)
{
    std::lock_guard<std::mutex> lock(g_video_mtx);
    auto bound = g_source_participant.find(source_uuid);
    if (bound == g_source_participant.end()) return;
    const uint32_t participant_id = bound->second;
    g_source_participant.erase(bound);

    auto sub = g_video.find(participant_id);
    if (sub == g_video.end()) return;
    auto t = sub->second.targets.find(source_uuid);
    if (t != sub->second.targets.end()) {
        shm_region_destroy(t->second.shm);
        shm_region_destroy(t->second.iso_shm);
        sub->second.targets.erase(t);
    }
    if (sub->second.targets.empty()) video_teardown_locked(participant_id);
}

// ── Raw screen share ─────────────────────────────────────────────────────────
// Share differs from participant video in one structural way: there is a single
// renderer for whatever share is currently viewable, not one per source. The
// share source id is chosen by the SDK and changes whenever someone starts,
// stops, or switches what they are sharing, so the renderer is torn down and
// rebuilt on those transitions while the SHM targets (one per OBS source bound
// in screenshare mode) persist across them.
struct ShareTarget {
    ShmRegion shm;
    uint64_t  frame_count = 0;
    bool      shm_fail_reported = false;
};

static std::mutex g_share_mtx;
// True on a thread that holds g_share_mtx through ShareLockGuard. The SDK can
// deliver a renderer callback SYNCHRONOUSLY from inside a call we make under
// the lock (subscribe, unSubscribe, destroyRender): try_lock on a std::mutex
// the calling thread already owns is undefined behaviour, so those callbacks
// test this flag first and never touch the mutex.
static thread_local bool t_share_lock_held = false;
struct ShareLockGuard {
    ShareLockGuard()
    {
        // Not recursive: a second guard on the owning thread would deadlock.
        assert(!t_share_lock_held);
        g_share_mtx.lock();
        t_share_lock_held = true;
    }
    ~ShareLockGuard() { t_share_lock_held = false; g_share_mtx.unlock(); }
    ShareLockGuard(const ShareLockGuard &) = delete;
    ShareLockGuard &operator=(const ShareLockGuard &) = delete;
};
// C03 review round 5: every share renderer gets an epoch that is never reused,
// captured by its delegate at creation. g_share_renderer_epoch is the epoch of
// the renderer currently subscribed (0 = none), guarded by g_share_mtx. A
// frame callback is accepted only when its delegate's epoch is the current
// one. (Comparing delegate ADDRESSES is not enough: the old delegate is
// released and the next one is usually allocated at the same address.)
static uint64_t g_share_renderer_epoch = 0;
static uint64_t g_share_renderer_epoch_counter = 0;
static std::unordered_map<std::string, ShareTarget> g_share_targets;
static ZoomSDKRenderer *g_share_renderer = nil;
static id g_share_renderer_delegate = nil;
static uint32_t g_share_source_id = 0;

// C03 review: the roster's is_sharing_screen IS the core's share state (the core
// makes "share:<sharer>" live from it). Every change of the active sharer goes
// through share_set_active_user_locked, which marks the roster dirty; the
// caller publishes it with share_publish_roster_if_dirty() AFTER releasing
// g_share_mtx (rebuild_roster calls the SDK, which must not run under it).
// Without this a sharer switch (onShareContentChanged) stamped frames with the
// new sharer while the roster still named the old one.
static bool g_share_roster_dirty = false;  // guarded by g_share_mtx

static void share_set_active_user_locked(uint32_t user_id)
{
    if (g_active_share_user.exchange(user_id, std::memory_order_acq_rel) != user_id) {
        g_share_generation.fetch_add(1, std::memory_order_acq_rel);
        g_share_roster_dirty = true;
    }
}

// Main queue, g_share_mtx NOT held.
static void share_publish_roster_if_dirty()
{
    bool dirty = false;
    {
        ShareLockGuard lock;
        dirty = g_share_roster_dirty;
        g_share_roster_dirty = false;
    }
    if (!dirty) return;
    rebuild_roster();
    send_roster();
}

static ZoomSDKASController *as_controller()
{
    ZoomSDKMeetingService *svc = meeting_service();
    return svc ? [svc getASController] : nil;
}

static void share_on_frame(ZoomSDKYUVRawDataI420 *data, uint64_t renderer_epoch);

@interface CVShareRenderer : NSObject <ZoomSDKRendererDelegate> {
@public
    uint64_t rendererEpoch;  // set once before the delegate is attached
}
@end

@implementation CVShareRenderer

- (void)onRawDataReceived:(ZoomSDKYUVRawDataI420 *)data { share_on_frame(data, rendererEpoch); }

- (void)onSubscribedUserDataOn
{
    EngineIpc::write(R"({"cmd":"debug","stage":"share_raw_status","status":1})");
}

- (void)onSubscribedUserDataOff
{
    EngineIpc::write(R"({"cmd":"debug","stage":"share_raw_status","status":0})");
}

- (void)onSubscribedUserLeft {}

- (void)onRendererBeDestroyed
{
    // Synchronous from our own destroyRender under the lock: the caller has
    // already cleared this state.
    if (t_share_lock_held) return;
    ShareLockGuard lock;
    if (rendererEpoch != g_share_renderer_epoch) return;  // a replaced renderer
    g_share_renderer = nil;
    g_share_source_id = 0;
    g_share_renderer_epoch = 0;
}

@end

static bool share_ensure_shm(ShareTarget &target, const std::string &source_uuid,
                             size_t y_len)
{
    const size_t total = sizeof(ShmFrameHeader) + y_len + y_len / 4 + y_len / 4;
    if (total < y_len) return false;
    if (target.shm.ptr && target.shm.size >= total) return true;

    const std::string region_name = EngineIpc::shm_prefix() + source_uuid;
    return shm_region_create(target.shm, region_name, total);
}

static void share_on_frame(ZoomSDKYUVRawDataI420 *data, uint64_t renderer_epoch)
{
    if (!data) return;
    // Delivered synchronously inside an SDK call this thread made while holding
    // g_share_mtx (see t_share_lock_held): the mutex must not be touched, and
    // the share state is mid-change, so the frame is dropped ON PURPOSE and
    // said so. On a static slide this can be the only frame (open defect,
    // lane report round 5).
    if (t_share_lock_held) {
        static uint64_t dropped = 0;  // only ever touched under g_share_mtx (this thread holds it)
        if (++dropped == 1 || dropped % 100 == 0)
            EngineIpc::write(R"({"cmd":"debug","stage":"share_frame_dropped_synchronous","count":)" +
                             std::to_string(dropped) + "}");
        return;
    }
    const uint32_t src_w = [data getStreamWidth];
    const uint32_t src_h = [data getStreamHeight];
    uint32_t w = src_w, h = src_h;
    size_t y_len = 0;
    if (!valid_i420_frame(data, w, h, y_len)) {
        EngineIpc::write(R"({"cmd":"debug","stage":"share_frame_invalid","w":)" +
                         std::to_string(src_w) + R"(,"h":)" +
                         std::to_string(src_h) + "}");
        return;
    }

    // Never block an SDK callback thread on a mutex the main thread holds
    // across SDK teardown calls (the reason video_on_frame uses try_lock). But
    // unlike a camera, a share frame is NOT always repainted by a next one: a
    // static slide delivers one frame and then nothing for minutes, so a
    // frame lost to a microsecond-long collision with the main queue (a
    // subscribe command, a roster publish) would leave that share with no
    // picture at all. Retry for a bounded ~5 ms, then give up as before: a
    // teardown that waits on this callback is delayed by at most that.
    std::unique_lock<std::mutex> lock(g_share_mtx, std::try_to_lock);
    for (int attempt = 0; !lock.owns_lock() && attempt < 50; ++attempt) {
        std::this_thread::sleep_for(std::chrono::microseconds(100));
        (void)lock.try_lock();
    }
    if (!lock.owns_lock()) return;
    // Nothing subscribed: drop before any pack or expand (a limited 4K share
    // frame is ~12 MB of work for no reader; N1 review round 2).
    if (g_share_targets.empty()) return;

    // The plugin keys share frames by the SHARING participant, matching the
    // Windows engine, so an operator sees the share attributed to a person.
    // C03 review round 4: the sharer and its generation are read UNDER
    // g_share_mtx, the lock every sharer change holds, and only for a frame
    // from the CURRENT renderer (by its never-reused epoch). A callback already
    // in flight from a renderer that a stop or switch has since replaced must
    // not write the old share's picture stamped as the new share (or after the
    // roster said it stopped).
    if (renderer_epoch == 0 || renderer_epoch != g_share_renderer_epoch) return;
    const uint32_t share_user_id = g_active_share_user.load(std::memory_order_acquire);
    const uint64_t share_generation = g_share_generation.load(std::memory_order_acquire);
    if (share_user_id == 0) return;

    // Share limited-range expansion, the Windows twin (engine-share.cpp:326):
    // the SDK flag alone, no content tracker (Windows has none for share).
    // Expanded once into a per-thread scratch frame with g_share_mtx RELEASED
    // (the same seam as video_on_frame), before any sequence goes odd; each
    // target then only memcpys it. Targets are re-read after the re-take.
    const bool shareLimited = [data isLimitedI420];
    const uint8_t *sharePrepared = nullptr;
    if (shareLimited) {
        thread_local I420EvenFrame shareScratch;
        sharePrepared = i420_prepare_with_lock_released(lock, [&] {
            return shareScratch.prepare(
                reinterpret_cast<const uint8_t *>([data getYBuffer]),
                reinterpret_cast<const uint8_t *>([data getUBuffer]),
                reinterpret_cast<const uint8_t *>([data getVBuffer]), w, h, src_w,
                /*limited=*/true, kMaxPreparedYLen);
        });
        if (!sharePrepared) return;
        // The lock was released for the expand: the share may have changed.
        if (renderer_epoch != g_share_renderer_epoch ||
            share_generation != g_share_generation.load(std::memory_order_acquire))
            return;
    }
    const size_t share_frame_bytes = y_len + 2 * (y_len / 4);
    static uint64_t share_limited_frames = 0;  // guarded by g_share_mtx
    if (shareLimited && (++share_limited_frames == 1 || share_limited_frames % 100 == 0))
        EngineIpc::write(R"({"cmd":"debug","stage":"share_limited_range_expanded","count":)" +
                         std::to_string(share_limited_frames) + "}");
    for (auto &entry : g_share_targets) {
        const std::string &source_uuid = entry.first;
        ShareTarget &target = entry.second;

        if (!share_ensure_shm(target, source_uuid, y_len) || !target.shm.ptr) {
            if (!target.shm_fail_reported) {
                target.shm_fail_reported = true;
                EngineIpc::write(
                    R"({"cmd":"debug","stage":"share_shm_create_failed","source_uuid":")" +
                    source_uuid + R"(","w":)" + std::to_string(w) +
                    R"(,"h":)" + std::to_string(h) + "}");
                EngineIpc::write(
                    R"({"cmd":"error","msg":"shm_create_failed","source_uuid":")" +
                    source_uuid + R"(","w":)" + std::to_string(w) +
                    R"(,"h":)" + std::to_string(h) + "}");
            }
            continue;
        }
        if (target.shm_fail_reported) {
            target.shm_fail_reported = false;
            EngineIpc::write(
                R"({"cmd":"debug","stage":"share_shm_recovered","source_uuid":")" +
                source_uuid + "\"}");
        }

        auto *hdr    = static_cast<ShmFrameHeader *>(target.shm.ptr);
        auto *pixels = static_cast<char *>(target.shm.ptr) + sizeof(ShmFrameHeader);
        const uint32_t seq = shm_seq_begin(hdr->sequence);
        hdr->sequence = seq;
        std::atomic_thread_fence(std::memory_order_release);
        hdr->width  = w;
        hdr->height = h;
        hdr->y_len  = static_cast<uint32_t>(y_len);

        if (sharePrepared) std::memcpy(pixels, sharePrepared, share_frame_bytes);
        else copy_i420_even(pixels, data, w, h, src_w);
        std::atomic_thread_fence(std::memory_order_release);
        hdr->sequence = seq + 1;

        ++target.frame_count;
        if (target.frame_count == 1 && (w != src_w || h != src_h)) {
            EngineIpc::write(
                R"({"cmd":"debug","stage":"share_frame_cropped_to_even","source_uuid":")" +
                source_uuid + R"(","src_w":)" + std::to_string(src_w) +
                R"(,"src_h":)" + std::to_string(src_h) + R"(,"w":)" +
                std::to_string(w) + R"(,"h":)" + std::to_string(h) + "}");
        }
        if (target.frame_count == 1 || target.frame_count % 120 == 0) {
            EngineIpc::write(
                R"({"cmd":"debug","stage":"share_frame_received","source_uuid":")" +
                source_uuid + R"(","share_source_id":)" +
                std::to_string(g_share_source_id) + R"(,"count":)" +
                std::to_string(target.frame_count) + R"(,"w":)" + std::to_string(w) +
                R"(,"h":)" + std::to_string(h) + "}");
        }

        EngineIpc::write(
            R"({"cmd":"frame","source_uuid":")" + source_uuid +
            R"(","participant_id":)" + std::to_string(share_user_id) +
            R"(,"share_generation":)" + std::to_string(share_generation) +
            R"(,"w":)" + std::to_string(w) + R"(,"h":)" + std::to_string(h) + "}");
    }
}

// Caller must hold g_share_mtx.
static void share_unsubscribe_renderer_locked()
{
    ZoomSDKRenderer *renderer = g_share_renderer;
    g_share_renderer = nil;
    g_share_source_id = 0;
    g_share_renderer_epoch = 0;  // no frame of the outgoing renderer is accepted from here
    if (!renderer) return;
    // Same synchronous-callback deadlock as video_teardown_locked: detach the
    // delegate before destroyRender or onRendererBeDestroyed relocks
    // g_share_mtx on this thread.
    renderer.delegate = nil;
    [renderer unSubscribe];
    ZoomSDKRawDataController *rdc = raw_data_controller();
    if (rdc) [rdc destroyRender:renderer];
    [g_share_renderer_delegate release];
    g_share_renderer_delegate = nil;
}

// Caller must hold g_share_mtx.
static bool share_subscribe_to_locked(uint32_t share_source_id, const char *reason)
{
    if (!g_raw_media_active || share_source_id == 0) return false;
    if (g_share_renderer && g_share_source_id == share_source_id) return true;

    share_unsubscribe_renderer_locked();

    ZoomSDKRawDataController *rdc = raw_data_controller();
    if (!rdc) return false;
    ZoomSDKRenderer *renderer = nil;
    const ZoomSDKError create_err = [rdc createRender:&renderer];
    if (create_err != ZoomSDKError_Success || !renderer) {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"share_create_renderer_failed","code":)" +
            std::to_string(static_cast<int>(create_err)) +
            R"(,"share_source_id":)" + std::to_string(share_source_id) + "}");
        return false;
    }

    CVShareRenderer *delegate = [[CVShareRenderer alloc] init];
    delegate->rendererEpoch = ++g_share_renderer_epoch_counter;
    renderer.delegate = delegate;

    const ZoomSDKError res_err = [renderer setResolution:ZoomSDKResolution_1080P];
    EngineIpc::write(R"({"cmd":"debug","stage":"share_set_resolution","code":)" +
                     std::to_string(static_cast<int>(res_err)) +
                     R"(,"share_source_id":)" + std::to_string(share_source_id) + "}");

    const ZoomSDKError err =
        [renderer subscribe:share_source_id rawDataType:ZoomSDKRawDataType_Share];
    EngineIpc::write(R"({"cmd":"debug","stage":"share_subscribe","code":)" +
                     std::to_string(static_cast<int>(err)) +
                     R"(,"share_source_id":)" + std::to_string(share_source_id) +
                     R"(,"reason":")" + std::string(reason ? reason : "unknown") + "\"}");
    if (err != ZoomSDKError_Success) {
        renderer.delegate = nil;
        [delegate release];
        [rdc destroyRender:renderer];
        return false;
    }

    g_share_renderer = renderer;
    g_share_renderer_delegate = delegate;
    g_share_renderer_epoch = delegate->rendererEpoch;
    g_share_source_id = share_source_id;
    return true;
}

// Find whatever share is currently viewable and subscribe to it. Caller must
// hold g_share_mtx.
static void share_subscribe_active_locked(const char *reason)
{
    ZoomSDKASController *as = as_controller();
    if (!as) {
        EngineIpc::write(R"({"cmd":"debug","stage":"share_controller","code":-1})");
        return;
    }
    NSArray<NSNumber *> *sharers = [as getViewableSharingUserList];
    for (NSNumber *uid in sharers) {
        const unsigned int user_id = uid.unsignedIntValue;
        NSArray<ZoomSDKSharingSourceInfo *> *sources =
            [as getSharingSourceInfoList:user_id];
        for (ZoomSDKSharingSourceInfo *info in sources) {
            if (info.shareSourceID == 0) continue;
            share_set_active_user_locked(user_id);
            share_subscribe_to_locked(info.shareSourceID, reason);
            return;
        }
    }
    // Nobody is sharing. Drop any renderer we still hold (mirrors the Windows
    // engine's share_unavailable branch) — a subscription to a share that no
    // longer exists is exactly the state that crashed the SDK in live testing.
    share_unsubscribe_renderer_locked();
    share_set_active_user_locked(0);
    EngineIpc::write(R"({"cmd":"debug","stage":"share_none_active","reason":")" +
                     std::string(reason ? reason : "unknown") + R"(","sharers":)" +
                     std::to_string(sharers.count) + "}");
}

static void share_subscribe_locked(const std::string &source_uuid);
static void share_subscribe(const std::string &source_uuid)
{
    {
        ShareLockGuard lock;
        share_subscribe_locked(source_uuid);
    }
    share_publish_roster_if_dirty();
}

static void share_subscribe_locked(const std::string &source_uuid)
{
    // Bound distinct SHM-backed share targets (engine-local hardening; Pro's
    // shared header carries no cap helper). Re-registering never counts.
    constexpr size_t kMaxShareSources = 32;
    const bool present = g_share_targets.find(source_uuid) != g_share_targets.end();
    if (!present && g_share_targets.size() >= kMaxShareSources) {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"share_subscribe_rejected_capacity","source_uuid":")" +
            source_uuid + R"(","limit":)" + std::to_string(kMaxShareSources) + "}");
        EngineIpc::write(
            R"({"cmd":"error","msg":"subscribe_rejected","reason":"shm_capacity","source_uuid":")" +
            source_uuid + R"(","limit":)" + std::to_string(kMaxShareSources) + "}");
        return;
    }
    g_share_targets.emplace(source_uuid, ShareTarget{});
    if (!g_raw_media_active) {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"share_subscribe_deferred","source_uuid":")" +
            source_uuid + "\"}");
        return;
    }
    share_subscribe_active_locked("share_subscribe");
}

static void share_unsubscribe(const std::string &source_uuid)
{
    ShareLockGuard lock;
    auto it = g_share_targets.find(source_uuid);
    if (it == g_share_targets.end()) return;
    shm_region_destroy(it->second.shm);
    g_share_targets.erase(it);
    // Last consumer gone: drop the Zoom subscription too rather than decoding a
    // share nobody is showing.
    if (g_share_targets.empty()) share_unsubscribe_renderer_locked();
}

static void share_teardown()
{
    ShareLockGuard lock;
    share_unsubscribe_renderer_locked();
    for (auto &entry : g_share_targets) shm_region_destroy(entry.second.shm);
    g_share_targets.clear();
    // Leave/teardown: the meeting's roster is going away with it; the core
    // resets its roster on `left`, so nothing is re-sent from here.
    if (g_active_share_user.exchange(0, std::memory_order_acq_rel) != 0)
        g_share_generation.fetch_add(1, std::memory_order_acq_rel);
    g_share_roster_dirty = false;
}

@interface CVShareDelegate : NSObject <ZoomSDKASControllerDelegate>
@end

// The SDK does not support raw-data subscriptions to the local user's own
// share: a self share never appears in getViewableSharingUserList, delivers at
// most one frame, and a renderer left bound to it after SelfEnd crashed the
// SDK in live testing (engine killed by signal ~16s later). The Windows engine
// is immune by construction — its Sharing_Self_* enum values fall through the
// event switch — but on macOS onShareContentChanged fires for self shares with
// the same signature as everyone else's, so filter by user id.
static bool share_is_self(unsigned int user_id)
{
    ZoomSDKMeetingActionController *ctrl = action_controller();
    ZoomSDKUserInfo *me = ctrl ? [ctrl getMyself] : nil;
    return me && user_id != 0 && [me getUserID] == user_id;
}

@implementation CVShareDelegate

- (void)onSharingStatusChanged:(ZoomSDKSharingSourceInfo *)shareInfo
{
    if (!shareInfo) return;
    const bool self_share = share_is_self(shareInfo.userID);
    EngineIpc::write(R"({"cmd":"debug","stage":"share_status","user_id":)" +
                     std::to_string(shareInfo.userID) +
                     R"(,"share_source_id":)" + std::to_string(shareInfo.shareSourceID) +
                     R"(,"status":)" +
                     std::to_string(static_cast<int>(shareInfo.status)) +
                     R"(,"self":)" + (self_share ? "true" : "false") + "}");

    // Scoped: rebuild_roster below calls back into the SDK (getUserList), and
    // SDK calls must not run under g_share_mtx — the SDK's own callbacks take
    // that mutex from its threads.
    {
    ShareLockGuard lock;
    switch (shareInfo.status) {
    case ZoomSDKShareStatus_OtherBegin:
    case ZoomSDKShareStatus_ViewOther:
    case ZoomSDKShareStatus_Resume:
        if (self_share) break;
        if (shareInfo.userID != 0)
            share_set_active_user_locked(shareInfo.userID);
        if (shareInfo.shareSourceID != 0)
            share_subscribe_to_locked(shareInfo.shareSourceID, "share_status");
        else
            share_subscribe_active_locked("share_status");
        break;
    case ZoomSDKShareStatus_SelfEnd:
        // Safety net only: we never subscribe to a self share, so tear down
        // solely if a renderer is somehow bound to this exact source.
        if (shareInfo.shareSourceID != 0 &&
            shareInfo.shareSourceID == g_share_source_id) {
            share_unsubscribe_renderer_locked();
            share_subscribe_active_locked("self_share_end");
        }
        break;
    case ZoomSDKShareStatus_OtherEnd:
        if (shareInfo.shareSourceID == 0 ||
            shareInfo.shareSourceID == g_share_source_id) {
            share_unsubscribe_renderer_locked();
            share_set_active_user_locked(0);
            // Someone else may still be sharing — re-evaluate rather than
            // assuming the meeting has no share left.
            share_subscribe_active_locked("share_end");
        }
        break;
    default:
        break;
    }
    g_share_roster_dirty = false;  // published unconditionally just below
    } // release g_share_mtx before touching the SDK again
    rebuild_roster();
    send_roster();
}

- (void)onShareContentChanged:(ZoomSDKSharingSourceInfo *)shareInfo
{
    if (!shareInfo) return;
    const bool self_share = share_is_self(shareInfo.userID);
    EngineIpc::write(
        R"({"cmd":"debug","stage":"share_content_changed","user_id":)" +
        std::to_string(shareInfo.userID) + R"(,"share_source_id":)" +
        std::to_string(shareInfo.shareSourceID) +
        R"(,"self":)" + (self_share ? "true" : "false") + "}");
    if (self_share) return; // see share_is_self
    {
        ShareLockGuard lock;
        if (shareInfo.userID != 0)
            share_set_active_user_locked(shareInfo.userID);
        if (shareInfo.shareSourceID != 0)
            share_subscribe_to_locked(shareInfo.shareSourceID, "share_content_changed");
    }
    // A sharer switch with no stop in between: the roster must name the new
    // sharer now, as Windows does via set_active_share_user (C03 review).
    share_publish_roster_if_dirty();
}

- (void)onFailedToStartShare
{
    EngineIpc::write(R"({"cmd":"debug","stage":"share_failed_to_start"})");
}

@end

static CVShareDelegate *g_share_delegate = nil;

static void share_attach()
{
    ZoomSDKASController *as = as_controller();
    if (!as) {
        EngineIpc::write(R"({"cmd":"debug","stage":"share_controller","code":-1})");
        return;
    }
    if (!g_share_delegate) g_share_delegate = [[CVShareDelegate alloc] init];
    as.delegate = g_share_delegate;
    {
        ShareLockGuard lock;
        if (g_raw_media_active) share_subscribe_active_locked("meeting_joined");
    }
    share_publish_roster_if_dirty();
}

// ── Raw audio ────────────────────────────────────────────────────────────────
// One subscription to the shared audio helper, fanned out per source. Routing
// matches engine/src/engine-audio.cpp: isolate → that participant's one-way
// audio only; audience → every non-isolated participant's one-way audio;
// neither → the full meeting mix.
struct AudioTarget {
    uint32_t participant_id = 0;
    bool     isolate_audio = false;
    bool     audience_audio = false;
    ShmRegion shm;
    uint64_t frame_count = 0;
    bool     shm_fail_reported = false;
};

static std::mutex g_audio_mtx;
static std::unordered_map<std::string, AudioTarget> g_audio;
static bool g_audio_subscribed = false;

static bool audio_ensure_shm(AudioTarget &target, const std::string &source_uuid,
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

// Caller must hold g_audio_mtx.
static void audio_output_frame(AudioTarget &target, const std::string &source_uuid,
                               ZoomSDKAudioRawData *data, const char *stage)
{
    const uint32_t byte_len = [data getBufferLen];
    if (byte_len == 0) return;

    if (!audio_ensure_shm(target, source_uuid, byte_len) || !target.shm.ptr) {
        if (!target.shm_fail_reported) {
            target.shm_fail_reported = true;
            EngineIpc::write(
                R"({"cmd":"debug","stage":"audio_shm_create_failed","source_uuid":")" +
                source_uuid + R"(","byte_len":)" + std::to_string(byte_len) + "}");
            EngineIpc::write(
                R"({"cmd":"error","msg":"shm_create_failed","source_uuid":")" +
                source_uuid + R"(","byte_len":)" + std::to_string(byte_len) + "}");
        }
        return;
    }
    if (target.shm_fail_reported) {
        target.shm_fail_reported = false;
        EngineIpc::write(
            R"({"cmd":"debug","stage":"audio_shm_recovered","source_uuid":")" +
            source_uuid + "\"}");
    }

    // Ring write, mirroring engine-audio.cpp: per-slot seqlock (odd while
    // writing) then publish the counter.
    auto *hdr = static_cast<ShmAudioRingHeader *>(target.shm.ptr);
    const uint32_t w = hdr->write_counter;
    const uint32_t copyLen = byte_len <= kAudioRingSlotPayload ? byte_len : kAudioRingSlotPayload;
    auto *slotBase = static_cast<char *>(target.shm.ptr) + sizeof(ShmAudioRingHeader) +
                     static_cast<size_t>(w % kAudioRingSlots) * audio_ring_slot_stride();
    auto *slot = reinterpret_cast<ShmAudioRingSlot *>(slotBase);
    slot->seq = 2u * w + 1u;
    std::atomic_thread_fence(std::memory_order_release);
    slot->sample_rate = static_cast<uint32_t>([data getSampleRate]);
    slot->channels    = static_cast<uint16_t>([data getChannelNum]);
    slot->reserved    = 0;
    slot->byte_len    = copyLen;
    std::memcpy(slotBase + sizeof(ShmAudioRingSlot), [data getBuffer], copyLen);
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
            std::to_string([data getSampleRate]) + R"(,"channels":)" +
            std::to_string([data getChannelNum]) + R"(,"byte_len":)" +
            std::to_string(byte_len) + R"(,"participant_id":)" +
            std::to_string(target.participant_id) + "}");
    }

    // Z2b: the core drains rings on its own 50Hz poll — the pipe event is a
    // DISCOVERY beacon only. Per-packet events (100/s/stream) saturated the
    // pipe and stalled producers; one per second keeps discovery + liveness.
    if (target.frame_count == 1 || target.frame_count % 100 == 0) {
        EngineIpc::write(
            R"({"cmd":"audio","source_uuid":")" + source_uuid +
            R"(","participant_id":)" + std::to_string(target.participant_id) +
            R"(,"byte_len":)" + std::to_string(byte_len) + "}");
    }
}

@interface CVAudioDelegate : NSObject <ZoomSDKAudioRawDataDelegate>
@end

static CVAudioDelegate *g_audio_delegate = nil; // guarded by g_audio_mtx
static ZoomSDKAudioRawDataHelper *g_audio_helper = nil; // main queue, retained until detach

@implementation CVAudioDelegate

- (void)onMixedAudioRawDataReceived:(ZoomSDKAudioRawData *)data
{
    if (!data || [data getBufferLen] == 0) return;
    std::lock_guard<std::mutex> lock(g_audio_mtx);
    if (self != g_audio_delegate) return;
    for (auto &entry : g_audio) {
        // isolate and audience targets both take one-way audio only.
        if (entry.second.isolate_audio || entry.second.audience_audio) continue;
        audio_output_frame(entry.second, entry.first, data, "audio_frame_received");
    }
}

- (void)onOneWayAudioRawDataReceived:(ZoomSDKAudioRawData *)data userID:(unsigned int)userID
{
    if (!data || [data getBufferLen] == 0) return;
    std::lock_guard<std::mutex> lock(g_audio_mtx);
    if (self != g_audio_delegate) return;

    bool claimed_by_isolate = false;
    for (auto &entry : g_audio) {
        if (!entry.second.isolate_audio) continue;
        if (entry.second.participant_id != userID) continue;
        claimed_by_isolate = true;
        audio_output_frame(entry.second, entry.first, data,
                           "audio_one_way_frame_received");
    }
    if (claimed_by_isolate) return;

    for (auto &entry : g_audio) {
        if (!entry.second.audience_audio) continue;
        audio_output_frame(entry.second, entry.first, data,
                           "audio_audience_frame_received");
    }
}

- (void)onOneWayAudioRawDataReceived:(ZoomSDKAudioRawData *)data nodeID:(unsigned int)nodeID {}
- (void)onShareAudioRawDataReceived:(ZoomSDKAudioRawData *)data {}
- (void)onShareAudioRawDataReceived:(ZoomSDKAudioRawData *)data userID:(unsigned int)userID {}
- (void)onOneWayInterpreterAudioRawDataReceived:(ZoomSDKAudioRawData *)data
                                strLanguageName:(NSString *)languageName {}

@end

static void audio_release_helper()
{
    CVAudioDelegate *retired = nil;
    {
        std::lock_guard<std::mutex> lock(g_audio_mtx);
        retired = g_audio_delegate;
        g_audio_delegate = nil;
    }
    g_audio_helper.delegate = nil;
    if (g_audio_subscribed) [g_audio_helper unSubscribe];
    g_audio_subscribed = false;
    [g_audio_helper release];
    g_audio_helper = nil;
    [retired release];
}

static bool audio_subscribe_if_needed(const std::string &source_uuid,
                                      const char *stage)
{
    if (g_audio_subscribed) return true;
    if (!g_raw_media_active) return false;

    ZoomSDKRawDataController *rdc = raw_data_controller();
    if (!rdc) return false;
    ZoomSDKAudioRawDataHelper *helper = nil;
    const ZoomSDKError get_err = [rdc getAudioRawDataHelper:&helper];
    if (get_err != ZoomSDKError_Success || !helper) {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"audio_helper_unavailable","source_uuid":")" +
            source_uuid + R"(","code":)" +
            std::to_string(static_cast<int>(get_err)) + "}");
        return false;
    }

    g_audio_helper = [helper retain];
    {
        std::lock_guard<std::mutex> lock(g_audio_mtx);
        g_audio_delegate = [[CVAudioDelegate alloc] init];
    }
    helper.delegate = g_audio_delegate;
    const ZoomSDKError err = [helper subscribe];
    EngineIpc::write(
        R"({"cmd":"debug","stage":")" + std::string(stage) +
        R"(","source_uuid":")" + source_uuid + R"(","code":)" +
        std::to_string(static_cast<int>(err)) + "}");
    if (err != ZoomSDKError_Success) {
        audio_release_helper();
        return false;
    }

    g_audio_subscribed = true;
    return true;
}

static void audio_init(const std::string &source_uuid, uint32_t participant_id,
                       bool isolate_audio, bool audience_audio)
{
    {
        std::lock_guard<std::mutex> lock(g_audio_mtx);
        AudioTarget &target = g_audio[source_uuid];
        target.participant_id = participant_id;
        // Both set is treated as isolate, matching engine-audio.cpp.
        target.isolate_audio = isolate_audio;
        target.audience_audio = isolate_audio ? false : audience_audio;
    }
    audio_subscribe_if_needed(source_uuid, "audio_subscribe");
}

static void audio_remove(const std::string &source_uuid)
{
    std::lock_guard<std::mutex> lock(g_audio_mtx);
    auto it = g_audio.find(source_uuid);
    if (it == g_audio.end()) return;
    shm_region_destroy(it->second.shm);
    g_audio.erase(it);
    EngineIpc::write(
        R"({"cmd":"debug","stage":"audio_target_removed","source_uuid":")" +
        source_uuid + "\"}");
}

// ── start / stop raw media ───────────────────────────────────────────────────
// Raw data requires raw recording to be running. Subscriptions requested before
// that are held as pending bindings and created here, so the plugin can assign
// sources in any order relative to start_media.
static void resubscribe_raw_media(const char *reason)
{
    std::vector<uint32_t> pending;
    {
        std::lock_guard<std::mutex> lock(g_video_mtx);
        for (const auto &entry : g_video)
            if (!entry.second.renderer && entry.second.attempts == 0) pending.push_back(entry.first);
    }
    EngineIpc::write(R"({"cmd":"debug","stage":"raw_media_resubscribe","reason":")" +
                     std::string(reason ? reason : "") + R"(","count":)" +
                     std::to_string(pending.size()) + "}");
    for (auto pid : pending) {
        // Let active camera callbacks publish between SDK calls for different participants.
        std::lock_guard<std::mutex> lock(g_video_mtx);
        auto it = g_video.find(pid);
        if (it != g_video.end() && !it->second.renderer && it->second.attempts == 0)
            attach_video_locked(it->second);
    }

    std::vector<std::string> audio_sources;
    {
        std::lock_guard<std::mutex> lock(g_audio_mtx);
        for (auto &entry : g_audio) audio_sources.push_back(entry.first);
    }
    if (!audio_sources.empty())
        audio_subscribe_if_needed(audio_sources.front(), "audio_resubscribe");

    // Share targets bound before raw media started are deferred the same way
    // video subscriptions are; pick up whatever is being shared now.
    {
        ShareLockGuard lock;
        if (!g_share_targets.empty())
            share_subscribe_active_locked(reason);
    }
    share_publish_roster_if_dirty();
}

// Guards the privilege-request retry loop: without it, a host who denies the
// request would have us re-ask on every callback.
static bool g_privilege_requested = false;
static bool g_privilege_revoked = false; // wait for the host; never reprompt on a stale grant

// Defined below; the record delegate retries the start once the host grants
// local-recording permission.
static void handle_start_media(const char *reason);

@interface CVRecordDelegate : NSObject <ZoomSDKMeetingRecordDelegate>
@end

static CVRecordDelegate *g_record_delegate = nil;

@implementation CVRecordDelegate

// SDK callbacks can arrive inside start/stopRawRecording. Apply them in order
// after the SDK call returns and only to the capture that installed this delegate.
- (void)onLocalRecordingPrivilegeRequestStatus:(ZoomSDKRequestLocalRecordingStatus)status
{
    dispatch_async(dispatch_get_main_queue(), ^{
        if (self != g_record_delegate || !g_capture_requested || g_raw_media_active) return;
        EngineIpc::write(
            R"({"cmd":"debug","stage":"local_recording_privilege_status","status":)" +
            std::to_string(static_cast<int>(status)) + "}");
        if (status == ZoomSDKRequestLocalRecordingStatus_Granted) {
            handle_start_media("privilege_granted");
            return;
        }
        EngineIpc::write(
            R"({"cmd":"error","msg":"raw_media_start_failed","reason":"local_recording_privilege_denied","status":)" +
            std::to_string(static_cast<int>(status)) + "}");
    });
}

- (void)onRecordPrivilegeChange:(BOOL)canRec
{
    dispatch_async(dispatch_get_main_queue(), ^{
        if (self != g_record_delegate || !g_capture_requested) return;
        EngineIpc::write(R"({"cmd":"debug","stage":"record_privilege_change","can_record":)" +
                         std::string(canRec ? "true" : "false") + "}");
        if (canRec) {
            handle_start_media("privilege_changed");
        } else if (g_raw_media_active) {
            g_privilege_revoked = true;
            handle_stop_media("recording_privilege_revoked", true);
        }
    });
}

- (void)onRecord2MP4Done:(BOOL)success Path:(NSString *)recordPath {}
- (void)onRecord2MP4Progressing:(int)percentage {}
- (void)onCloudRecordingStatus:(ZoomSDKRecordingStatus)status {}
- (void)onCustomizedRecordingSourceReceived:(CustomizedRecordingLayoutHelper *)helper {}
- (void)onLocalRecordStatus:(ZoomSDKRecordingStatus)status userID:(unsigned int)userID {}
- (void)onLocalRecordingPrivilegeRequested:(ZoomSDKRequestLocalRecordingPrivilegeHandler *)handler {}
- (void)onCloudRecordingStorageFull:(time_t)gracePeriodDate {}
- (void)onRequestCloudRecordingResponse:(ZoomSDKRequestStartCloudRecordingStatus)status {}
- (void)onStartCloudRecordingRequested:(ZoomSDKRequestStartCloudRecordingHandler *)handler {}
- (void)onEnableAndStartSmartRecordingRequested:(ZoomSDKRequestEnableAndStartSmartRecordingHandler *)handler {}
- (void)onSmartRecordingEnableActionCallback:(ZoomSDKSmartRecordingEnableActionHandler *)handler {}

@end

static void handle_start_media(const char *reason)
{
    if (g_raw_media_active) return;
    g_capture_requested = true;
    ZoomSDKMeetingService *svc = meeting_service();
    if (!svc) {
        EngineIpc::write(
            R"({"cmd":"error","msg":"raw_media_start_failed","reason":"not_in_meeting"})");
        return;
    }
    ZoomSDKMeetingRecordController *rec = [svc getRecordController];
    if (!rec) {
        EngineIpc::write(R"({"cmd":"debug","stage":"recording_controller","code":-1})");
        EngineIpc::write(
            R"({"cmd":"error","msg":"raw_media_start_failed",)"
            R"("reason":"recording_controller_unavailable"})");
        return;
    }

    // Attach before asking: the grant arrives asynchronously on this delegate.
    if (!g_record_delegate) g_record_delegate = [[CVRecordDelegate alloc] init];
    rec.delegate = g_record_delegate;

    const ZoomSDKError can_raw = [rec canStartRawRecording];
    EngineIpc::write(R"({"cmd":"debug","stage":"can_start_raw_recording","code":)" +
                     std::to_string(static_cast<int>(can_raw)) + "}");
    if (can_raw != ZoomSDKError_Success && g_privilege_revoked) return;
    if (can_raw != ZoomSDKError_Success && g_privilege_requested) {
        // Already asked once this meeting; do not re-prompt the host on every
        // retry. Report and stop.
        EngineIpc::write(
            R"({"cmd":"error","msg":"raw_media_start_failed","reason":"cannot_start_raw_recording",)"
            R"("code":)" + std::to_string(static_cast<int>(can_raw)) +
            R"(,"privilege_requested":true,"detail":"Local-recording permission was )"
            R"(already requested and has not been granted."})");
        return;
    }
    if (can_raw != ZoomSDKError_Success) {
        // Usually NoPermission(6): the engine joined as a participant and the
        // host has not granted local recording. Ask for it rather than giving
        // up — same fallback as main.cpp. The host sees a prompt; when they
        // accept, onLocalRecordingPrivilegeRequestStatus fires and we retry.
        const ZoomSDKError support_req = [rec isSupportRequestLocalRecordingPrivilege];
        EngineIpc::write(
            R"({"cmd":"debug","stage":"support_recording_privilege_request","code":)" +
            std::to_string(static_cast<int>(support_req)) + "}");
        g_privilege_requested = true;
        const ZoomSDKError req = [rec requestLocalRecordingPrivilege];
        EngineIpc::write(
            R"({"cmd":"debug","stage":"request_recording_privilege","code":)" +
            std::to_string(static_cast<int>(req)) + "}");
        EngineIpc::write(
            R"({"cmd":"error","msg":"raw_media_start_failed","reason":"cannot_start_raw_recording",)"
            R"("code":)" + std::to_string(static_cast<int>(can_raw)) +
            R"(,"privilege_requested":)" +
            std::string(req == ZoomSDKError_Success ? "true" : "false") +
            R"(,"detail":"Raw recording needs local-recording permission. )"
            R"(The meeting host must allow this participant to record."})");
        return;
    }

    const ZoomSDKError start_raw = [rec startRawRecording];
    EngineIpc::write(R"({"cmd":"debug","stage":"start_raw_recording","code":)" +
                     std::to_string(static_cast<int>(start_raw)) + "}");
    if (start_raw != ZoomSDKError_Success) {
        EngineIpc::write(
            R"({"cmd":"error","msg":"raw_media_start_failed","reason":"start_raw_recording_failed","code":)" +
            std::to_string(static_cast<int>(start_raw)) + "}");
        return;
    }

    g_raw_media_active = true;
    g_privilege_revoked = false;
    // Kept for log parity with the plugin engine; Pro's core keys off the
    // first-class raw_media_status event below, not this debug stage.
    EngineIpc::write(R"({"cmd":"debug","stage":"raw_media_ready","reason":")" +
                     std::string(reason ? reason : "") + "\"}");
    // First-class raw-media state event (IPC_EVT_RAW_MEDIA_STATUS): the core
    // mirrors this into its snapshot (`zoom.rawMediaActive`) so the shell's
    // Capture toggle reflects engine-reported truth, not command hope.
    EngineIpc::write(
        std::string(R"({"cmd":")") + IPC_EVT_RAW_MEDIA_STATUS +
        R"(","active":true,"reason":")" +
        json_escape(reason ? reason : "raw_media_ready") + "\"}");
    resubscribe_raw_media(reason);
}

static void handle_stop_media(const char *reason, bool preserve_routes)
{
    g_raw_media_active = false;
    if (!preserve_routes) {
        g_capture_requested = false;
        g_privilege_requested = false;
        g_privilege_revoked = false;
    }
    {
        std::lock_guard<std::mutex> lock(g_video_mtx);
        for (auto &[pid, sub] : g_video) {
            video_release_renderer_locked(sub);
            if (preserve_routes) {
                sub.binding_id = ++g_next_video_binding; // retire timers from the old grant
                sub.attempts = 0;
            } else {
                for (auto &target : sub.targets) shm_region_destroy(target.second.shm);
            }
        }
        if (!preserve_routes) {
            g_video.clear();
            g_source_participant.clear();
        }
    }
    audio_release_helper();
    if (preserve_routes) {
        ShareLockGuard lock;
        share_unsubscribe_renderer_locked();
    } else {
        {
            std::lock_guard<std::mutex> lock(g_audio_mtx);
            for (auto &entry : g_audio) shm_region_destroy(entry.second.shm);
            g_audio.clear();
        }
        share_teardown();
    }
    ZoomSDKMeetingService *svc = meeting_service();
    ZoomSDKMeetingRecordController *rec = svc ? [svc getRecordController] : nil;
    if (!preserve_routes) {
        if (g_record_delegate && rec.delegate == g_record_delegate) rec.delegate = nil;
        [g_record_delegate release];
        g_record_delegate = nil;
    }
    if (rec) {
        const ZoomSDKError err = [rec stopRawRecording];
        EngineIpc::write(R"({"cmd":"debug","stage":"stop_raw_recording","code":)" +
                         std::to_string(static_cast<int>(err)) + "}");
    }
    EngineIpc::write(R"({"cmd":"debug","stage":"raw_media_stopped","reason":")" +
                     std::string(reason ? reason : "") + "\"}");
    EngineIpc::write(
        std::string(R"({"cmd":")") + IPC_EVT_RAW_MEDIA_STATUS +
        R"(","active":false,"reason":")" +
        json_escape(reason ? reason : "manual_stop") + "\"}");
}

// Anything not yet ported fails loudly and never silently pretends.
static void handle_unimplemented(const char *stage)
{
    EngineIpc::write(
        std::string(R"({"cmd":"error","msg":"macos_engine_unimplemented",)"
                    R"("stage":")") + stage + R"(",)"
        R"("reason":"This macOS ZoomObsEngine path is not implemented yet. )"
        R"(SDK init and authentication are ported; join, roster and raw media )"
        R"(are still in progress. See the CoreVideo macOS port PR."})");
}

// ── POSIX IPC setup (mirrors engine/src/main.cpp's POSIX branch) ─────────────
static int unix_listen(const char *path)
{
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0)
        return -1;

    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);
    unlink(path); // remove stale socket file
    if (bind(srv, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0 ||
        listen(srv, 1) < 0) {
        close(srv);
        return -1;
    }
    return srv;
}

static int unix_accept_timeout(int srv, int timeout_ms)
{
    struct pollfd pfd = {srv, POLLIN, 0};
    if (poll(&pfd, 1, timeout_ms) <= 0)
        return -1;
    return accept(srv, nullptr, nullptr);
}

static bool ipc_setup(IpcFd &p2e, IpcFd &e2p, const std::string &token)
{
    trace_engine_stage("ipc_setup:begin");
    int srv_p2e = unix_listen(ipc_sock_p2e(token).c_str());
    int srv_e2p = unix_listen(ipc_sock_e2p(token).c_str());
    if (srv_p2e < 0 || srv_e2p < 0) {
        if (srv_p2e >= 0)
            close(srv_p2e);
        if (srv_e2p >= 0)
            close(srv_e2p);
        trace_engine_stage("ipc_setup:create_socket_failed");
        return false;
    }
    trace_engine_stage("ipc_setup:sockets_created");
    constexpr int kConnectTimeoutMs = 30000; // 30 s
    p2e = unix_accept_timeout(srv_p2e, kConnectTimeoutMs);
    e2p = unix_accept_timeout(srv_e2p, kConnectTimeoutMs);
    close(srv_p2e);
    close(srv_e2p);
    const bool connected = p2e >= 0 && e2p >= 0;
    trace_engine_stage(connected ? "ipc_setup:connected" : "ipc_setup:connect_timeout");
    return connected;
}

static void ipc_teardown(IpcFd p2e, IpcFd e2p, const std::string &token)
{
    close(p2e);
    close(e2p);
    unlink(ipc_sock_p2e(token).c_str());
    unlink(ipc_sock_e2p(token).c_str());
}

// ── Quit ─────────────────────────────────────────────────────────────────────
// The order lives in engine-quit-plan.h (tested without the SDK); this runs it.
// Before this, every quit went straight to unInitSDK + exit(0) and never left
// the meeting, leaving a ghost participant until Zoom's server timed it out.
//
// The wait for the ended state is NOT a blocking loop on the main thread: the
// SDK's status callback is delivered on this run loop, so blocking it would
// guarantee the wait always times out. Instead the sequence stops at
// AwaitMeetingEnded and resumes from either the delegate (-onMeetingStatusChange:
// with Ended/Failed/Idle) or a dispatch_after deadline, whichever comes first.
// finish_quit is idempotent. Main queue only.
static IpcFd g_quit_p2e = kIpcInvalidFd;
static IpcFd g_quit_e2p = kIpcInvalidFd;
static std::string g_quit_token;
static std::vector<engine_quit::QuitStep> g_quit_steps;
static size_t g_quit_next = 0;
static bool g_quit_started = false;

static const char *quit_trigger_name(engine_quit::QuitTrigger trigger)
{
    switch (trigger) {
    case engine_quit::QuitTrigger::QuitCommand: return "quit";
    case engine_quit::QuitTrigger::PeerClosed:  return "peer_closed";
    case engine_quit::QuitTrigger::Signal:      return "signal";
    }
    return "unknown";
}

static void arm_quit_deadline(int wait_ms)
{
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW,
                                 static_cast<int64_t>(wait_ms) * NSEC_PER_MSEC),
                   dispatch_get_main_queue(), ^{ finish_quit("leave_wait_deadline"); });
}

// Runs steps from g_quit_next until the sequence ends (exit) or reaches the
// asynchronous wait.
static void run_quit_steps()
{
    using engine_quit::QuitStep;
    while (g_quit_next < g_quit_steps.size()) {
        const QuitStep step = g_quit_steps[g_quit_next++];
        switch (step) {
        case QuitStep::StopComms:
            // Comms first, while IPC is still open (it writes debug lines):
            // stops the timer, releases the bank, joins the audio worker
            // (Windows main.cpp runs EngineComms::shutdown before Leave).
            EngineCommsMac::instance().shutdown();
            break;
        case QuitStep::StopRawMedia:
            // ZoomISO teardown rule, as Windows: renderers go before the SDK.
            handle_stop_media("shutdown");
            break;
        case QuitStep::LeaveMeeting: {
            ZoomSDKMeetingService *svc = meeting_service();
            if (svc) [svc leaveMeetingWithCmd:LeaveMeetingCmd_Leave];
            EngineIpc::write(R"({"cmd":"debug","stage":"quit_leave_sent"})");
            break;
        }
        case QuitStep::AwaitMeetingEnded: {
            // The leave may already have completed synchronously.
            ZoomSDKMeetingService *svc = meeting_service();
            if (!svc || engine_quit::meetingEnded(static_cast<int>([svc getMeetingStatus])))
                break;
            g_quit_awaiting_end = true;
            return; // resumed by finish_quit
        }
        case QuitStep::StopHeartbeat:
            // Before the sockets close, or the heartbeat can write into a
            // descriptor teardown already closed (and the process reused).
            g_running.store(false, std::memory_order_release);
            break;
        case QuitStep::CloseIpc:
            ipc_teardown(g_quit_p2e, g_quit_e2p, g_quit_token);
            g_quit_p2e = g_quit_e2p = kIpcInvalidFd;
            break;
        case QuitStep::UnInitSdk:
            [[ZoomSDK sharedSDK] unInitSDK];
            break;
        case QuitStep::Exit:
            exit(0);
        }
    }
}

static void finish_quit(const char *why)
{
    if (!g_quit_awaiting_end) return; // not waiting, or already resumed
    g_quit_awaiting_end = false;
    EngineIpc::write(std::string(R"({"cmd":"debug","stage":"quit_leave_done","why":")") +
                     why + "\"}");
    run_quit_steps();
}

// The engine inherits the core's stdout/stderr (fork+exec, no redirect). If
// they are pipes or sockets whose reader is going away with the core, a write
// from us or the SDK during the leave wait would SIGPIPE-kill the engine.
// Point those two at /dev/null for the rest of the process. A regular file or a
// tty is left alone (no SIGPIPE risk, and a log file keeps teardown lines).
// F_SETNOSIGPIPE is not used: it would change the open file description the
// core shares with us.
static void silence_stdio_pipes()
{
    const int devnull = open("/dev/null", O_WRONLY);
    if (devnull < 0) return;
    for (int fd : {STDOUT_FILENO, STDERR_FILENO}) {
        struct stat st {};
        if (fstat(fd, &st) == 0 && (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode)))
            dup2(devnull, fd);
    }
    close(devnull);
}

static void begin_quit(engine_quit::QuitTrigger trigger)
{
    const int wait_ms = engine_quit::leaveWaitMs(trigger);
    if (g_quit_started) {
        // A second trigger (typically the core's SIGTERM right behind its IPC
        // close) may only SHORTEN the wait: whichever deadline fires first
        // resumes.
        if (g_quit_awaiting_end) arm_quit_deadline(wait_ms);
        return;
    }
    g_quit_started = true;
    silence_stdio_pipes();
    ZoomSDKMeetingService *svc = meeting_service();
    const int status = svc ? static_cast<int>([svc getMeetingStatus]) : 0;
    const bool leave = engine_quit::needsLeave(svc != nil, status);
    EngineIpc::write(std::string(R"({"cmd":"debug","stage":"quit_begin","trigger":")") +
                     quit_trigger_name(trigger) + R"(","meeting_status":)" +
                     std::to_string(status) + R"(,"leave":)" +
                     (leave ? "true" : "false") + "}");
    g_quit_steps = engine_quit::quitSequence(leave);
    g_quit_next = 0;
    run_quit_steps();
    if (g_quit_awaiting_end) arm_quit_deadline(wait_ms);
}

int main(int argc, char **argv)
{
    // Per-instance IPC token from the parent (ZoomEngineProcessClient). Isolates
    // this engine's sockets / SHM regions from any other process on the base
    // "ZoomObsPlugin_" name — chiefly the OBS zoom plugin. Set the SHM prefix
    // before any pipe or SDK callback can create a region.
    const std::string ipc_token = ipc_token_from_args(argc, argv);
    EngineIpc::set_shm_prefix(ipc_token);
    trace_engine_stage("main:entered");

    IpcFd p2e = kIpcInvalidFd;
    IpcFd e2p = kIpcInvalidFd;
    if (!ipc_setup(p2e, e2p, ipc_token))
        return 1;
    EngineIpc::init(e2p); // must be called before any writes
    g_quit_p2e = p2e;
    g_quit_e2p = e2p;
    g_quit_token = ipc_token;
    trace_engine_stage("main:ipc_ready");

    // At shutdown the core closes both sockets FIRST and sends no quit at all
    // (ZoomEngineRuntime::stopReader -> ZoomEngineProcessClient::terminate ->
    // closeIpc, then stop()), so every line written during the leave wait goes
    // to a dead socket. A SIGPIPE there would kill the engine before the leave
    // completes. SO_NOSIGPIPE makes those writes return EPIPE instead
    // (EngineIpc::write reports false). Deliberately NOT signal(SIGPIPE,
    // SIG_IGN): an ignored disposition survives exec, so the SDK's helper
    // processes (aomhost, CptHost, airhost, capHost) would inherit it.
    // stdout/stderr are covered in begin_quit (silence_stdio_pipes).
    for (int fd : {p2e, e2p}) {
        const int on = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
    }

    // SIGTERM/SIGINT run the same quit (leave first) instead of dying on the
    // spot. The core's POSIX stop() sends SIGTERM right after closing IPC and
    // SIGKILLs ~1 s later, so a signal shortens the leave wait to fit
    // (engine_quit::kSignalLeaveWaitMs). Handled on the main queue via a
    // dispatch source, never in an async-signal context. The disposition is an
    // EMPTY HANDLER, not SIG_IGN: a caught signal resets to SIG_DFL on exec, so
    // SDK helpers keep the default and the SIGTERM-based cleanup of them still
    // works; the dispatch source fires either way.
    for (int sig : {SIGTERM, SIGINT}) {
        struct sigaction sa {};
        sa.sa_handler = [](int) {};
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART;
        sigaction(sig, &sa, nullptr);
        dispatch_source_t src = dispatch_source_create(
            DISPATCH_SOURCE_TYPE_SIGNAL, static_cast<uintptr_t>(sig), 0,
            dispatch_get_main_queue());
        dispatch_source_set_event_handler(src, ^{
            begin_quit(engine_quit::QuitTrigger::Signal);
        });
        dispatch_resume(src);
        // Intentionally never released: lives for the process.
        static std::vector<dispatch_source_t> keep;
        keep.push_back(src);
    }

    EngineIpc::write(R"({"cmd":"ready"})");

    // Heartbeat, matching engine/src/main.cpp: ping every ~2s so the plugin can
    // tell a hung-but-alive engine from a quiet one. Its absence here was not
    // cosmetic — zoom-engine-client.cpp declares the engine dead after 10s of
    // IPC silence, so the macOS engine was reported as "stopped responding"
    // after every idle stretch, including a perfectly healthy sit in a meeting.
    // The ping is written from the MAIN QUEUE, not from this thread: every SDK
    // delegate and every subscribe/teardown runs on the main thread, so a ping
    // from a side thread vouches for an engine that may no longer be able to do
    // any work. A renderer-teardown deadlock froze the main thread for hours
    // while a detached-thread heartbeat kept the plugin convinced all was well.
    // Routed through the main queue, a hung main thread silences the heartbeat
    // and the plugin's 10 s watchdog kills and recovers the engine.
    std::thread heartbeat([]() {
        while (g_running.load(std::memory_order_acquire)) {
            for (int i = 0; i < 20 && g_running.load(std::memory_order_acquire); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (!g_running.load(std::memory_order_acquire)) break;
            if (g_heartbeat_via_main_queue.load(std::memory_order_acquire)) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (g_running.load(std::memory_order_acquire))
                        EngineIpc::write(R"({"cmd":"ping"})");
                });
            } else if (!EngineIpc::write(R"({"cmd":"ping"})")) {
                break;
            }
        }
    });
    heartbeat.detach();

    // The IPC read loop must NOT run on the main thread: the main thread has to
    // stay in the Cocoa run loop so the SDK's delegate callbacks can be
    // delivered. Reading here and dispatching SDK work to the main queue is what
    // makes asynchronous auth possible at all.
    std::thread reader([]() {
        const IpcFd p2e = g_quit_p2e;
        bool quit_command = false;
        std::string line;
        std::set<std::string> unknown_cmds_logged;
        while (ipc_read_line(p2e, line)) {
            if (line.empty())
                continue;

            // Comms lines first, as the Windows engine routes them (see
            // engine-line-route.h).
            if (routeEngineLine(line) == EngineLineRoute::Comms) {
                const std::string comms_line = line;
                dispatch_async(dispatch_get_main_queue(), ^{
                    EngineCommsMac::instance().handle_line(comms_line);
                });
                continue;
            }

            const EngineCommand command = engine_parse_command(line);
            if (command == EngineCommand::Quit) {
                quit_command = true;
                break;
            }

            // Copy for the block: `line` is reused by the next read.
            const std::string msg = line;
            // Dispatch is by the parsed "cmd" value, never by substring.
            if (command == EngineCommand::Init) {
                dispatch_async(dispatch_get_main_queue(), ^{ handle_init(msg); });
            } else if (command == EngineCommand::Join) {
                dispatch_async(dispatch_get_main_queue(), ^{ handle_join(msg); });
            } else if (command == EngineCommand::Leave) {
                dispatch_async(dispatch_get_main_queue(), ^{ handle_leave(); });
            } else if (command == EngineCommand::StartMedia) {
                dispatch_async(dispatch_get_main_queue(),
                               ^{ handle_start_media("manual_start"); });
            } else if (command == EngineCommand::StopMedia) {
                dispatch_async(dispatch_get_main_queue(),
                               ^{ handle_stop_media("manual_stop"); });
            } else if (command == EngineCommand::SubscribeAudio) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    const std::string uuid = json_str(msg, "source_uuid");
                    if (!is_valid_source_uuid(uuid)) return;
                    audio_init(uuid, json_uint(msg, "participant_id"),
                               msg.find(R"("isolate_audio":true)") != std::string::npos,
                               msg.find(R"("audience_audio":true)") != std::string::npos);
                });
            // Checked BEFORE subscribe: "unsubscribe" contains "subscribe", so the
            // reverse order routes an unsubscribe into the subscribe branch. (The
            // Windows engine has that ordering and gets away with it only because
            // participant_id parses as 0 there, which its subscribe path treats as
            // an unsubscribe — but it never drops the audio target.)
            } else if (command == EngineCommand::Unsubscribe) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    const std::string uuid = json_str(msg, "source_uuid");
                    if (!is_valid_source_uuid(uuid)) return;
                    // The plugin does not say which kind the source was, so
                    // clear it from all three paths; each is a no-op if the
                    // source was never bound there.
                    video_unsubscribe(uuid);
                    share_unsubscribe(uuid);
                    audio_remove(uuid);
                });
            } else if (command == EngineCommand::Subscribe) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    const std::string uuid = json_str(msg, "source_uuid");
                    if (!is_valid_source_uuid(uuid)) return;
                    if (json_str(msg, "mode") == "screenshare") {
                        share_subscribe(uuid);
                        return;
                    }
                    uint32_t res = json_uint(msg, "resolution");
                    if (res > 2) res = 1;
                    const uint32_t pid = json_uint(msg, "participant_id");
                    video_subscribe(pid, uuid, res);
                });
            } else if (engine_command_name(line) == "iso_video") {
                // Leaf table only (no SDK call), so it is set on this thread.
                if (!IsoVideoDemand::instance().set(json_str(msg, "source_uuid"), json_uint(msg, "epoch")))
                    EngineIpc::write("{\"cmd\":\"error\",\"stage\":\"iso_video\",\"reason\":\"arrival_ring_capacity\"}");
            } else {
                // Unknown or missing cmd: log each distinct name once (bounded)
                // so an unhandled command is visible instead of vanishing.
                const std::string name = engine_command_name(line);
                if (unknown_cmds_logged.size() < 16 &&
                    unknown_cmds_logged.insert(name).second) {
                    fprintf(stderr, "[zoom-engine] ignoring unknown command '%s'\n",
                            name.empty() ? "<no cmd>" : name.c_str());
                }
            }
        }

        // Peer closed the socket or sent quit: unwind from the main thread,
        // which owns the run loop. begin_quit leaves a joined meeting first.
        const auto trigger = quit_command ? engine_quit::QuitTrigger::QuitCommand
                                          : engine_quit::QuitTrigger::PeerClosed;
        dispatch_async(dispatch_get_main_queue(), ^{ begin_quit(trigger); });
    });
    reader.detach();

    // Hand the main thread to Cocoa. Delegate callbacks are delivered from here;
    // the reader thread's final dispatch_async is what ends the process.
    //
    // A bare [[NSRunLoop currentRunLoop] run] is NOT sufficient: the SDK is an
    // AppKit client (its own sample is built on NSApplicationMain), so an
    // NSApplication instance must exist.
    //
    // Regular activation policy, not Accessory: the SDK's meeting UI is enabled
    // (matching Windows), and an Accessory app has no menu bar and cannot make
    // its windows properly key — the meeting window would appear but behave
    // badly. The cost is a Dock icon for the engine while it runs.
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    // Comms' 100 ms tick on the main queue; it touches no SDK object until
    // handle_init reports the SDK initialised.
    dispatch_async(dispatch_get_main_queue(), ^{ EngineCommsMac::instance().start(); });
    [NSApp run];
    return 0;
}

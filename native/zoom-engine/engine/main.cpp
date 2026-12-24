#include "engine-ipc.h"
#include "engine-writer.h"
#include "engine-video.h"
#include "iso-video-demand.h"
#include "engine-share.h"
#include "engine-audio.h"
#include "engine-comms.h"  // Comms delta (shared with Edge delta 7)
#include "engine-feed.h"   // the Zoom feed (#1538 phase 2), --feed only
#include "engine-settings.h"  // one ISettingService per process
#include "feed/feed_sdk_options.h"  // per-role InitSDK options (feed: own SDK data path)
#include <zoom_sdk.h>
#include <auth_service_interface.h>
#include <setting_service_interface.h>
#include <meeting_service_interface.h>
#if __has_include(<meeting_service_components/meeting_audio_interface.h>)
#include <meeting_service_components/meeting_configuration_interface.h>
#include <meeting_service_components/meeting_audio_interface.h>
#else
#include <meeting_audio_interface.h>
#endif
#if __has_include(<meeting_service_components/meeting_participants_ctrl_interface.h>)
#include <meeting_service_components/meeting_participants_ctrl_interface.h>
#else
#include <meeting_participants_ctrl_interface.h>
#endif
#if __has_include(<meeting_service_components/meeting_raw_archiving_interface.h>)
#include <meeting_service_components/meeting_raw_archiving_interface.h>
#define COREVIDEO_HAS_RAW_ARCHIVING 1
#elif __has_include(<meeting_raw_archiving_interface.h>)
#include <meeting_raw_archiving_interface.h>
#define COREVIDEO_HAS_RAW_ARCHIVING 1
#endif
#if __has_include(<meeting_service_components/meeting_recording_interface.h>)
#include <meeting_service_components/meeting_recording_interface.h>
#define COREVIDEO_HAS_RECORDING_CTRL 1
#elif __has_include(<meeting_recording_interface.h>)
#include <meeting_recording_interface.h>
#define COREVIDEO_HAS_RECORDING_CTRL 1
#endif
#if __has_include(<meeting_service_components/meeting_video_interface.h>)
#include <meeting_service_components/meeting_video_interface.h>
#else
#include <meeting_video_interface.h>
#endif
#include <algorithm>
#include <string>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

static void trace_engine_stage(const std::string &stage)
{
    const char *path = std::getenv("COREVIDEO_ZOOM_ENGINE_TRACE");
    if (!path || !*path) return;
    std::ofstream out(path, std::ios::app);
    if (out) out << stage << "\n";
}

static std::string redacted_tail(const std::string &value)
{
    if (value.empty()) return "empty";
    if (value.size() <= 4) return "****";
    return "****" + value.substr(value.size() - 4);
}

static const char *auth_result_name(ZOOMSDK::AuthResult ret)
{
    switch (ret) {
    case ZOOMSDK::AUTHRET_SUCCESS:
        return "AUTHRET_SUCCESS";
    case ZOOMSDK::AUTHRET_KEYORSECRETEMPTY:
        return "AUTHRET_KEYORSECRETEMPTY";
    case ZOOMSDK::AUTHRET_KEYORSECRETWRONG:
        return "AUTHRET_KEYORSECRETWRONG";
    case ZOOMSDK::AUTHRET_ACCOUNTNOTSUPPORT:
        return "AUTHRET_ACCOUNTNOTSUPPORT";
    case ZOOMSDK::AUTHRET_ACCOUNTNOTENABLESDK:
        return "AUTHRET_ACCOUNTNOTENABLESDK";
    case ZOOMSDK::AUTHRET_UNKNOWN:
        return "AUTHRET_UNKNOWN";
    case ZOOMSDK::AUTHRET_SERVICE_BUSY:
        return "AUTHRET_SERVICE_BUSY";
    case ZOOMSDK::AUTHRET_NONE:
        return "AUTHRET_NONE";
    case ZOOMSDK::AUTHRET_OVERTIME:
        return "AUTHRET_OVERTIME";
    case ZOOMSDK::AUTHRET_NETWORKISSUE:
        return "AUTHRET_NETWORKISSUE";
    case ZOOMSDK::AUTHRET_CLIENT_INCOMPATIBLE:
        return "AUTHRET_CLIENT_INCOMPATIBLE";
    case ZOOMSDK::AUTHRET_JWTTOKENWRONG:
        return "AUTHRET_JWTTOKENWRONG";
    case ZOOMSDK::AUTHRET_LIMIT_EXCEEDED_EXCEPTION:
        return "AUTHRET_LIMIT_EXCEEDED_EXCEPTION";
    default:
        return "AUTHRET_UNRECOGNIZED";
    }
}

static std::string g_current_auth_mode = "unknown";
// #1538 phase 2: started with --feed, this process is the Zoom feed (meeting B).
// It never starts Comms; it installs the feed camera and mic before the join and
// joins with its own voice out of the mixed audio (docs/reference/zoom-feed.md).
static bool g_feed_mode = false;

// ── Platform setup ────────────────────────────────────────────────────────────
#if defined(WIN32)
#  include <windows.h>

static std::wstring to_zstr(const std::string &utf8)
{
    if (utf8.empty()) return {};
    const int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                        utf8.c_str(), -1, nullptr, 0);
    if (len <= 0) return {};
    std::wstring wide(static_cast<size_t>(len), L'\0');
    const int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                            utf8.c_str(), -1, wide.data(), len);
    if (written <= 0) return {};
    if (!wide.empty() && wide.back() == L'\0') wide.pop_back();
    return wide;
}

static bool ipc_connect_timeout(HANDLE pipe, DWORD timeout_ms)
{
    OVERLAPPED ov = {};
    ov.hEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return false;
    BOOL ok = ConnectNamedPipe(pipe, &ov);
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        DWORD waited = WaitForSingleObject(ov.hEvent, timeout_ms);
        if (waited != WAIT_OBJECT_0) {
            CancelIo(pipe);
            CloseHandle(ov.hEvent);
            return false;
        }
        DWORD dummy;
        ok = GetOverlappedResult(pipe, &ov, &dummy, FALSE);
    }
    CloseHandle(ov.hEvent);
    return ok || GetLastError() == ERROR_PIPE_CONNECTED;
}

static bool ipc_setup(IpcFd &p2e, IpcFd &e2p, const std::string &token)
{
    trace_engine_stage("ipc_setup:begin");
    p2e = CreateNamedPipeA(ipc_pipe_p2e(token).c_str(),
                           PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED,
                           PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                           1, 65536, 65536, 0, nullptr);
    e2p = CreateNamedPipeA(ipc_pipe_e2p(token).c_str(),
                           PIPE_ACCESS_OUTBOUND | FILE_FLAG_OVERLAPPED,
                           PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                           1, 65536, 65536, 0, nullptr);
    if (p2e == INVALID_HANDLE_VALUE || e2p == INVALID_HANDLE_VALUE) {
        trace_engine_stage("ipc_setup:create_pipe_failed");
        return false;
    }
    trace_engine_stage("ipc_setup:pipes_created");
    constexpr DWORD kConnectTimeoutMs = 30000;
    if (!ipc_connect_timeout(p2e, kConnectTimeoutMs) ||
        !ipc_connect_timeout(e2p, kConnectTimeoutMs)) {
        trace_engine_stage("ipc_setup:connect_timeout");
        return false;
    }
    trace_engine_stage("ipc_setup:connected");
    return true;
}

static void ipc_teardown(IpcFd p2e, IpcFd e2p, const std::string & /*token*/)
{
    CloseHandle(p2e);
    CloseHandle(e2p);
}

static void pump_windows_messages()
{
    MSG msg;
    while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    // Feed: SDK work a callback asked for (the audio settings at mic start),
    // run here on the SDK's own thread, outside the callback.
    if (g_feed_mode) EngineFeed::instance().main_thread_tick();
}

static bool ipc_read_line_with_message_pump(IpcFd fd, std::string &out,
                                            size_t max_len = 65536)
{
    out.clear();
    while (true) {
        char ch = 0;
        DWORD n = 0;
        OVERLAPPED ov = {};
        ov.hEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
        if (!ov.hEvent) return false;

        BOOL ok = ReadFile(fd, &ch, 1, &n, &ov);
        if (!ok && GetLastError() == ERROR_IO_PENDING) {
            HANDLE event = ov.hEvent;
            while (true) {
                DWORD wait = MsgWaitForMultipleObjects(
                    1, &event, FALSE, 50, QS_ALLINPUT);
                if (wait == WAIT_OBJECT_0) {
                    ok = GetOverlappedResult(fd, &ov, &n, FALSE);
                    break;
                }
                if (wait == WAIT_OBJECT_0 + 1 || wait == WAIT_TIMEOUT) {
                    pump_windows_messages();
                    continue;
                }
                CancelIo(fd);
                CloseHandle(ov.hEvent);
                return false;
            }
        }

        const DWORD err = ok ? ERROR_SUCCESS : GetLastError();
        CloseHandle(ov.hEvent);
        pump_windows_messages();

        if (!ok && err != ERROR_SUCCESS) return false;
        if (n != 1) return false;
        if (ch == '\n') return true;
        if (out.size() >= max_len) return false;
        out += ch;
    }
}

#else // POSIX (macOS / Linux)
#  include <sys/socket.h>
#  include <sys/un.h>
#  include <poll.h>
#  include <unistd.h>
#  include <cstring>

static std::string to_zstr(const std::string &s) { return s; }

static int unix_listen(const char *path)
{
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    if (srv < 0) return -1;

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
    if (poll(&pfd, 1, timeout_ms) <= 0) return -1;
    return accept(srv, nullptr, nullptr);
}

static bool ipc_setup(IpcFd &p2e, IpcFd &e2p, const std::string &token)
{
    trace_engine_stage("ipc_setup:begin");
    int srv_p2e = unix_listen(ipc_sock_p2e(token).c_str());
    int srv_e2p = unix_listen(ipc_sock_e2p(token).c_str());
    if (srv_p2e < 0 || srv_e2p < 0) {
        if (srv_p2e >= 0) close(srv_p2e);
        if (srv_e2p >= 0) close(srv_e2p);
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
#endif // platform

// ── Minimal JSON field extraction (no external dependency) ───────────────────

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

static const char *meeting_fail_name(int code)
{
    switch (code) {
    case ZOOMSDK::MEETING_FAIL_CONNECTION_ERR:
        return "MEETING_FAIL_CONNECTION_ERR";
    case ZOOMSDK::MEETING_FAIL_RECONNECT_ERR:
        return "MEETING_FAIL_RECONNECT_ERR";
    case ZOOMSDK::MEETING_FAIL_PASSWORD_ERR:
        return "MEETING_FAIL_PASSWORD_ERR";
    case ZOOMSDK::MEETING_FAIL_MEETING_OVER:
        return "MEETING_FAIL_MEETING_OVER";
    case ZOOMSDK::MEETING_FAIL_MEETING_NOT_START:
        return "MEETING_FAIL_MEETING_NOT_START";
    case ZOOMSDK::MEETING_FAIL_MEETING_NOT_EXIST:
        return "MEETING_FAIL_MEETING_NOT_EXIST";
    case ZOOMSDK::MEETING_FAIL_MEETING_USER_FULL:
        return "MEETING_FAIL_MEETING_USER_FULL";
    case ZOOMSDK::MEETING_FAIL_CONFLOCKED:
        return "MEETING_FAIL_CONFLOCKED";
    case ZOOMSDK::MEETING_FAIL_MEETING_RESTRICTED:
        return "MEETING_FAIL_MEETING_RESTRICTED";
    case ZOOMSDK::MEETING_FAIL_ENFORCE_LOGIN:
        return "MEETING_FAIL_ENFORCE_LOGIN";
    case ZOOMSDK::MEETING_FAIL_FORBID_TO_JOIN_INTERNAL_MEETING:
        return "MEETING_FAIL_FORBID_TO_JOIN_INTERNAL_MEETING";
    case ZOOMSDK::MEETING_FAIL_HOST_DISALLOW_OUTSIDE_USER_JOIN:
        return "MEETING_FAIL_HOST_DISALLOW_OUTSIDE_USER_JOIN";
    case ZOOMSDK::MEETING_FAIL_UNABLE_TO_JOIN_EXTERNAL_MEETING:
        return "MEETING_FAIL_UNABLE_TO_JOIN_EXTERNAL_MEETING";
    case ZOOMSDK::MEETING_FAIL_BLOCKED_BY_ACCOUNT_ADMIN:
        return "MEETING_FAIL_BLOCKED_BY_ACCOUNT_ADMIN";
    case ZOOMSDK::MEETING_FAIL_NEED_SIGN_IN_FOR_PRIVATE_MEETING:
        return "MEETING_FAIL_NEED_SIGN_IN_FOR_PRIVATE_MEETING";
    case ZOOMSDK::MEETING_FAIL_APP_PRIVILEGE_TOKEN_ERROR:
        return "MEETING_FAIL_APP_PRIVILEGE_TOKEN_ERROR";
    case ZOOMSDK::MEETING_FAIL_AUTHORIZED_USER_NOT_INMEETING:
        return "MEETING_FAIL_AUTHORIZED_USER_NOT_INMEETING";
    case ZOOMSDK::MEETING_FAIL_APP_CAN_NOT_ANONYMOUS_JOIN_MEETING:
        return "MEETING_FAIL_APP_CAN_NOT_ANONYMOUS_JOIN_MEETING";
    case ZOOMSDK::MEETING_FAIL_ON_BEHALF_TOKEN_CONFLICT_LOGIN_ERROR:
        return "MEETING_FAIL_ON_BEHALF_TOKEN_CONFLICT_LOGIN_ERROR";
    case ZOOMSDK::MEETING_FAIL_USER_LEVEL_TOKEN_NOT_HAVE_HOST_ZAK_OBF:
        return "MEETING_FAIL_USER_LEVEL_TOKEN_NOT_HAVE_HOST_ZAK_OBF";
    case ZOOMSDK::MEETING_FAIL_ON_BEHALF_TOKEN_INVALID:
        return "MEETING_FAIL_ON_BEHALF_TOKEN_INVALID";
    case ZOOMSDK::MEETING_FAIL_ON_BEHALF_TOKEN_NOT_MATCH_MEETING:
        return "MEETING_FAIL_ON_BEHALF_TOKEN_NOT_MATCH_MEETING";
    case ZOOMSDK::MEETING_FAIL_JMAK_USER_EMAIL_NOT_MATCH:
        return "MEETING_FAIL_JMAK_USER_EMAIL_NOT_MATCH";
    default:
        return "MEETING_FAIL_UNKNOWN";
    }
}

static const char *sdk_error_name(ZOOMSDK::SDKError error)
{
    switch (error) {
    case ZOOMSDK::SDKERR_SUCCESS:
        return "SDKERR_SUCCESS";
    case ZOOMSDK::SDKERR_UNINITIALIZE:
        return "SDKERR_UNINITIALIZE";
    case ZOOMSDK::SDKERR_UNAUTHENTICATION:
        return "SDKERR_UNAUTHENTICATION";
    case ZOOMSDK::SDKERR_INVALID_PARAMETER:
        return "SDKERR_INVALID_PARAMETER";
    case ZOOMSDK::SDKERR_MODULE_LOAD_FAILED:
        return "SDKERR_MODULE_LOAD_FAILED";
    case ZOOMSDK::SDKERR_OTHER_SDK_INSTANCE_RUNNING:
        return "SDKERR_OTHER_SDK_INSTANCE_RUNNING";
    default:
        return "SDKERR_UNKNOWN";
    }
}

// UUID may only contain alphanumerics, hyphens, and underscores to prevent
// path traversal when used as a POSIX shared-memory name.
static bool is_valid_source_uuid(const std::string &uuid)
{
    if (uuid.empty() || uuid.size() > 64) return false;
    return std::all_of(uuid.begin(), uuid.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
               (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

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
    // Measured by the SDK's onUserNetworkStatusChanged callback; empty until the
    // SDK has reported this user at least once (never a guessed "good").
    std::string network_quality;
};

// Wire vocabulary for the SDK's ConnectionQuality (#765). "good" covers
// Normal/Good/Excellent, "recovering" is Not_Good, "low" is Bad/Very_Bad, and
// Unknown stays off the wire so no consumer can mistake it for a measurement.
static const char *network_quality_label(ZOOMSDK::ConnectionQuality level)
{
    switch (level) {
    case ZOOMSDK::Conn_Quality_Very_Bad:
    case ZOOMSDK::Conn_Quality_Bad: return "low";
    case ZOOMSDK::Conn_Quality_Not_Good: return "recovering";
    case ZOOMSDK::Conn_Quality_Normal:
    case ZOOMSDK::Conn_Quality_Good:
    case ZOOMSDK::Conn_Quality_Excellent: return "good";
    default: return "";
    }
}

static std::string zchar_to_utf8(const zchar_t *name)
{
    if (!name) return {};
#if defined(WIN32)
    int len = WideCharToMultiByte(CP_UTF8, 0, name, -1,
                                  nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    const int written = WideCharToMultiByte(CP_UTF8, 0, name, -1, out.data(), len,
                                            nullptr, nullptr);
    if (written <= 0) return {};
    out.resize(static_cast<size_t>(written));
    if (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
#else
    return name;
#endif
}

class EngineParticipants : public ZOOMSDK::IMeetingParticipantsCtrlEvent,
                           public ZOOMSDK::IMeetingAudioCtrlEvent,
                           public ZOOMSDK::IMeetingVideoCtrlEvent,
                           public EngineShareRosterSink {
public:
    explicit EngineParticipants(IpcFd e2p) : m_e2p(e2p) {}

    void attach(ZOOMSDK::IMeetingParticipantsController *part_ctrl,
                ZOOMSDK::IMeetingAudioController *audio_ctrl,
                ZOOMSDK::IMeetingVideoController *video_ctrl)
    {
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            ++m_meeting_generation;
            m_roster_revision = 0;
        }
        m_ctrl = part_ctrl;
        if (m_ctrl) m_ctrl->SetEvent(this);
        m_audio_ctrl = audio_ctrl;
        if (m_audio_ctrl) m_audio_ctrl->SetEvent(this);
        m_video_ctrl = video_ctrl;
        if (m_video_ctrl) m_video_ctrl->SetEvent(this);
        rebuild_roster();
        send_roster();
    }

    void set_active_share_user(uint32_t user_id, uint64_t share_generation) override
    {
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_active_share_user.store(user_id, std::memory_order_release);
            m_share_generation = share_generation;
            for (auto &p : m_roster)
                p.is_sharing_screen = user_id != 0 && p.user_id == user_id;
            ++m_roster_revision;
        }
        send_roster();
    }

    void detach()
    {
        if (m_video_ctrl) {
            m_video_ctrl->SetEvent(nullptr);
            m_video_ctrl = nullptr;
        }
        if (m_audio_ctrl) {
            m_audio_ctrl->SetEvent(nullptr);
            m_audio_ctrl = nullptr;
        }
        if (m_ctrl) {
            m_ctrl->SetEvent(nullptr);
            m_ctrl = nullptr;
        }
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            m_roster.clear();
            m_network_levels.clear();
            m_active_speaker = 0;
            m_active_share_user.store(0, std::memory_order_release);
            ++m_roster_revision;
        }
        send_roster();
    }

    void onUserJoin(ZOOMSDK::IList<unsigned int> *, const zchar_t *) override { rebuild_roster(); send_roster(); }
    void onUserLeft(ZOOMSDK::IList<unsigned int> *, const zchar_t *) override { rebuild_roster(); send_roster(); }
    void onUserNamesChanged(ZOOMSDK::IList<unsigned int> *) override { rebuild_roster(); send_roster(); }
    void onUserAudioStatusChange(ZOOMSDK::IList<ZOOMSDK::IUserAudioStatus *> *, const zchar_t *) override { rebuild_roster(); send_roster(); }

    void onUserActiveAudioChange(ZOOMSDK::IList<unsigned int> *lst) override
    {
        uint32_t active = 0;
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            active = (lst && lst->GetCount() > 0) ? lst->GetItem(0) : 0;
            m_active_speaker = active;
            for (auto &p : m_roster) p.is_talking = false;
            if (lst) {
                for (int i = 0; i < lst->GetCount(); ++i) {
                    const uint32_t uid = lst->GetItem(i);
                    const auto participant = std::find_if(
                        m_roster.begin(), m_roster.end(),
                        [uid](const ParticipantInfo &p) {
                            return p.user_id == uid;
                        });
                    if (participant != m_roster.end())
                        participant->is_talking = true;
                }
            }
            ++m_roster_revision;
        }
        EngineIpc::write( R"({"cmd":"active_speaker","participant_id":)" +
                       std::to_string(active) + "}");
        send_roster();
    }

    void onUserVideoStatusChange(unsigned int, ZOOMSDK::VideoStatus) override { rebuild_roster(); send_roster(); }
    void onActiveSpeakerVideoUserChanged(unsigned int userId) override
    {
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            if (m_active_speaker == 0) m_active_speaker = userId;
        }
        EngineIpc::write( R"({"cmd":"active_speaker","participant_id":)" +
                       std::to_string(userId) + "}");
    }

    void onActiveVideoUserChanged(unsigned int) override {}
    void onSpotlightedUserListChangeNotification(ZOOMSDK::IList<unsigned int> *) override {}
    void onHostRequestStartVideo(ZOOMSDK::IRequestStartVideoHandler *) override {}
    void onUserVideoQualityChanged(ZOOMSDK::VideoConnectionQuality, unsigned int) override {}
    void onHostVideoOrderUpdated(ZOOMSDK::IList<unsigned int> *) override {}
    void onLocalVideoOrderUpdated(ZOOMSDK::IList<unsigned int> *) override {}
    void onFollowHostVideoOrderChanged(bool) override {}
    void onVideoAlphaChannelStatusChanged(bool) override {}
    void onCameraControlRequestReceived(unsigned int, ZOOMSDK::CameraControlRequestType, ZOOMSDK::ICameraControlRequestHandler *) override {}
    void onCameraControlRequestResult(unsigned int, ZOOMSDK::CameraControlRequestResult) override {}
    void onHostChangeNotification(unsigned int) override {}
    void onLowOrRaiseHandStatusChanged(bool, unsigned int) override {}
    void onCoHostChangeNotification(unsigned int, bool) override {}
    void onInvalidReclaimHostkey() override {}
    void onAllHandsLowered() override {}
    void onLocalRecordingStatusChanged(unsigned int, ZOOMSDK::RecordingStatus) override {}
    void onAllowParticipantsRenameNotification(bool) override {}
    void onAllowParticipantsUnmuteSelfNotification(bool) override {}
    void onAllowParticipantsStartVideoNotification(bool) override {}
    void onAllowParticipantsShareWhiteBoardNotification(bool) override {}
    void onRequestLocalRecordingPrivilegeChanged(ZOOMSDK::LocalRecordingRequestPrivilegeStatus) override {}
    void onAllowParticipantsRequestCloudRecording(bool) override {}
    void onInMeetingUserAvatarPathUpdated(unsigned int) override {}
    void onParticipantProfilePictureStatusChange(bool) override {}
    void onFocusModeStateChanged(bool) override {}
    void onFocusModeShareTypeChanged(ZOOMSDK::FocusModeShareType) override {}
    void onBotAuthorizerRelationChanged(unsigned int) override {}
    void onVirtualNameTagStatusChanged(bool, unsigned int) override {}
    void onVirtualNameTagRosterInfoUpdated(unsigned int) override {}
#if defined(WIN32)
    void onCreateCompanionRelation(unsigned int, unsigned int) override {}
    void onRemoveCompanionRelation(unsigned int) override {}
#endif
    void onGrantCoOwnerPrivilegeChanged(bool) override {}
    void onHostRequestStartAudio(ZOOMSDK::IRequestStartAudioHandler *) override {}
    void onJoin3rdPartyTelephonyAudio(const zchar_t *) override {}
    void onMuteOnEntryStatusChange(bool) override {}

private:
    ParticipantInfo user_to_info(ZOOMSDK::IUserInfo *u)
    {
        ParticipantInfo info;
        if (!u) return info;
        info.user_id = u->GetUserID();
        info.display_name = zchar_to_utf8(u->GetUserName());
        info.persistent_id = zchar_to_utf8(u->GetPersistentId());
        info.has_video = u->IsVideoOn();
        info.is_talking = u->IsTalking();
        info.is_muted = u->IsAudioMuted();
        info.is_host = u->IsHost();
        info.is_me = u->IsMySelf();
        info.is_sharing_screen =
            info.user_id == m_active_share_user.load(std::memory_order_acquire);
        return info;
    }

public:
    // onUserNetworkStatusChanged relay (IMeetingServiceEvent lives on
    // EngineMeetingEvent). The SDK reports per component (audio/video/share)
    // and direction; the roster carries the WORST level reported for the user
    // so a guest whose video uplink is bad reads as bad even while audio is fine.
    void note_network_quality(unsigned int user_id, ZOOMSDK::MeetingComponentType component,
                              ZOOMSDK::ConnectionQuality level, bool uplink)
    {
        const std::string label = network_quality_label(level);
        if (label.empty()) return;
        bool changed = false;
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            auto &levels = m_network_levels[user_id];
            levels[std::make_pair(static_cast<int>(component), uplink)] = level;
            ZOOMSDK::ConnectionQuality worst = level;
            for (const auto &entry : levels)
                if (entry.second < worst) worst = entry.second;
            const std::string worst_label = network_quality_label(worst);
            for (auto &p : m_roster) {
                if (p.user_id == user_id && p.network_quality != worst_label) {
                    p.network_quality = worst_label;
                    changed = true;
                }
            }
            if (changed) ++m_roster_revision;
        }
        if (changed) send_roster();
    }

private:
    // Re-apply the remembered network levels after rebuild_roster() rebuilt the
    // entries from SDK getters (which carry no network quality). Caller holds m_mtx.
    void restore_network_quality_locked()
    {
        for (auto &p : m_roster) {
            const auto levels = m_network_levels.find(p.user_id);
            if (levels == m_network_levels.end() || levels->second.empty()) continue;
            ZOOMSDK::ConnectionQuality worst = levels->second.begin()->second;
            for (const auto &entry : levels->second)
                if (entry.second < worst) worst = entry.second;
            p.network_quality = network_quality_label(worst);
        }
    }

    void rebuild_roster()
    {
        // Call SDK getters outside our mutex to avoid re-entrant deadlock:
        // the SDK may fire a callback from within GetParticipantsList() on
        // some platforms, which would try to re-acquire m_mtx.
        if (!m_ctrl) return;
        auto *list = m_ctrl->GetParticipantsList();
        if (!list) return;
        std::vector<ParticipantInfo> new_roster;
        new_roster.reserve(static_cast<size_t>(list->GetCount()));
        for (int i = 0; i < list->GetCount(); ++i) {
            auto *user = m_ctrl->GetUserByUserID(list->GetItem(i));
            if (!user) continue;
            new_roster.push_back(user_to_info(user));
        }
        std::lock_guard<std::mutex> lk(m_mtx);
        m_roster = std::move(new_roster);
        // The roster was built outside m_mtx: the sharer may have changed
        // since user_to_info read it. Re-derive the flag under the lock so it
        // always agrees with m_share_generation sent beside it.
        const uint32_t share_user = m_active_share_user.load(std::memory_order_acquire);
        for (auto &p : m_roster)
            p.is_sharing_screen = share_user != 0 && p.user_id == share_user;
        restore_network_quality_locked();
        ++m_roster_revision;
        m_active_speaker = 0;
        const auto active = std::find_if(m_roster.begin(), m_roster.end(),
            [](const ParticipantInfo &p) { return p.is_talking; });
        if (active != m_roster.end())
            m_active_speaker = active->user_id;
    }

    void send_roster()
    {
        std::vector<ParticipantInfo> roster;
        uint32_t active = 0;
        uint64_t meeting_generation = 0;
        uint64_t roster_revision = 0;
        uint64_t share_generation = 0;
        {
            std::lock_guard<std::mutex> lk(m_mtx);
            roster = m_roster;
            active = m_active_speaker;
            meeting_generation = m_meeting_generation;
            roster_revision = m_roster_revision;
            share_generation = m_share_generation;
        }

        std::string msg = R"({"cmd":"participants","meeting_generation":)" +
            std::to_string(meeting_generation) + R"(,"roster_revision":)" +
            std::to_string(roster_revision) + R"(,"share_generation":)" +
            std::to_string(share_generation) + R"(,"active_speaker_id":)" +
            std::to_string(active) + R"(,"participants":[)";
        for (size_t i = 0; i < roster.size(); ++i) {
            const auto &p = roster[i];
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
                (p.is_sharing_screen ? "true" : "false");
            if (!p.network_quality.empty())
                msg += R"(,"network_quality":")" + p.network_quality + "\"";
            msg += "}";
        }
        msg += "]}";
        EngineIpc::write( msg);
    }

    IpcFd m_e2p;
    ZOOMSDK::IMeetingParticipantsController *m_ctrl = nullptr;
    ZOOMSDK::IMeetingAudioController *m_audio_ctrl = nullptr;
    ZOOMSDK::IMeetingVideoController *m_video_ctrl = nullptr;
    std::mutex m_mtx;
    std::vector<ParticipantInfo> m_roster;
    uint64_t m_meeting_generation = 0;
    uint64_t m_roster_revision = 0;
    uint32_t m_active_speaker = 0;
    std::atomic<uint32_t> m_active_share_user{0};
    uint64_t m_share_generation = 0;  // guarded by m_mtx; see EngineShare
    // user_id -> {(component, uplink) -> last SDK ConnectionQuality}. Guarded by m_mtx.
    std::map<uint32_t, std::map<std::pair<int, bool>, ZOOMSDK::ConnectionQuality>> m_network_levels;
};

// ── Auth event handler ────────────────────────────────────────────────────────

class EngineAuthEvent : public ZOOMSDK::IAuthServiceEvent {
public:
    explicit EngineAuthEvent(IpcFd e2p) : m_e2p(e2p) {}

    void onAuthenticationReturn(ZOOMSDK::AuthResult ret) override {
        if (ret == ZOOMSDK::AUTHRET_SUCCESS) {
            // Opt into HD video so the meeting negotiates Group HD / 1080p
            // streams when the account is entitled. Defaults to off on
            // many account tiers — without this the SDK may downgrade.
            // The process's one setting service (engine-settings.h): held,
            // not destroyed here, so later setting calls (the feed's audio
            // settings) use the same live service.
            if (auto *settings = engine_settings::get()) {
                if (auto *vs = settings->GetVideoSettings()) {
                    ZOOMSDK::SDKError h_err = vs->EnableHDVideo(true);
                    EngineIpc::write(
                        R"({"cmd":"debug","stage":"enable_hd_video","code":)" +
                        std::to_string(static_cast<int>(h_err)) +
                        R"(,"enabled":)" +
                        std::string(vs->IsHDVideoEnabled() ? "true" : "false") +
                        "}");
                }
            }
            EngineIpc::write( R"({"cmd":"auth_ok"})");
        } else
            EngineIpc::write( R"({"cmd":"auth_fail","code":)" +
                           std::to_string(static_cast<int>(ret)) +
                           R"(,"name":")" + auth_result_name(ret) +
                           R"(","auth_mode":")" +
                           json_escape(g_current_auth_mode) + "\"}");
    }
    void onLoginReturnWithReason(ZOOMSDK::LOGINSTATUS,
                                 ZOOMSDK::IAccountInfo *,
                                 ZOOMSDK::LoginFailReason) override {}
    void onLogout() override {}
    void onZoomIdentityExpired() override {
        EngineIpc::write( R"({"cmd":"error","msg":"identity_expired"})");
    }
    void onZoomAuthIdentityExpired() override {}
#if defined(WIN32)
    void onNotificationServiceStatus(ZOOMSDK::SDKNotificationServiceStatus,
                                     ZOOMSDK::SDKNotificationServiceError) override {}
#endif
private:
    IpcFd m_e2p;
};

// ── Meeting event handler ─────────────────────────────────────────────────────

// #475. The SDK asks the APP to resolve a handful of join-time prompts, and an
// unanswered prompt is not an error — the join simply hangs until our own
// timeout fires 52 s later, which is what the operator reported as "Zoom and
// Engine are both red". The prompt that actually bit is
// onEndOtherMeetingToJoinMeetingNotification: joining as the signed-in operator
// (ZAK) while that same account is already in the meeting — their own Zoom app,
// live 2026-09-11 — makes the SDK wait for an answer we never gave. Nothing in
// this engine implemented IMeetingConfigurationEvent at all, so every prompt in
// it was unanswered. The rest are answered the way ZComms answers them: named
// loudly, so a stuck join says why instead of dying as an opaque timeout.
class EngineConfigurationEvent : public ZOOMSDK::IMeetingConfigurationEvent {
 public:
    // Set from the join command. The operator's takeover is an EXPLICIT choice
    // per join (#475 owner ruling): ending their other session kicks their own
    // Zoom client out of the meeting, so it is never automatic and never sticky.
    void set_end_other_meeting(bool end_other) { m_end_other_meeting = end_other; }

    void onEndOtherMeetingToJoinMeetingNotification(
        ZOOMSDK::IEndOtherMeetingToJoinMeetingHandler* handler) override {
        // The SDK destroys this handler after either answer, so it cannot be
        // held open while a dialog is put to the operator. Answer NOW on the
        // callback thread; the choice was made before the join was sent.
        if (!handler) {
            EngineIpc::write(R"({"cmd":"debug","stage":"end_other_meeting","code":-1})");
            return;
        }
        if (m_end_other_meeting) {
            EngineIpc::write(R"({"cmd":"debug","stage":"end_other_meeting","action":"end"})");
            handler->EndOtherMeeting();
            return;
        }
        // Never end the operator's own meeting out from under them. Cancel and
        // fail the join with a reason the shell turns into operator language,
        // within a second instead of a 52 s timeout.
        handler->Cancel();
        EngineIpc::write(
            R"({"cmd":"error","stage":"join","msg":"join_failed","reason":"account-busy-elsewhere"})");
    }

    // The remaining prompts have no sane automatic answer. Name them loudly
    // rather than letting the join hang on silence.
    void onInputMeetingPasswordAndScreenNameNotification(
        ZOOMSDK::IMeetingPasswordAndScreenNameHandler* handler) override {
        if (handler) handler->Cancel();
        EngineIpc::write(
            R"({"cmd":"error","stage":"join","msg":"join_failed","reason":"passcode-or-name-required"})");
    }
    void onWebinarNeedRegisterNotification(ZOOMSDK::IWebinarNeedRegisterHandler*) override {
        EngineIpc::write(
            R"({"cmd":"error","stage":"join","msg":"join_failed","reason":"webinar-registration-required"})");
    }
    void onWebinarNeedInputScreenName(ZOOMSDK::IWebinarInputScreenNameHandler*) override {
        EngineIpc::write(
            R"({"cmd":"error","stage":"join","msg":"join_failed","reason":"webinar-screen-name-required"})");
    }
    void onJoinMeetingNeedUserInfo(ZOOMSDK::IMeetingInputUserInfoHandler*) override {
        EngineIpc::write(
            R"({"cmd":"error","stage":"join","msg":"join_failed","reason":"user-info-required"})");
    }
    void onUserConfirmToStartArchive(ZOOMSDK::IMeetingArchiveConfirmHandler*) override {
        EngineIpc::write(R"({"cmd":"debug","stage":"archive_confirm"})");
    }
    // A deleted or expired meeting the SDK offers to recover. Answering is
    // mandatory for the same reason as every prompt here: unanswered means the
    // join hangs. Decline — recovering someone's meeting is not a decision a
    // switcher should take silently — and say so.
    void onUserConfirmRecoverMeeting(ZOOMSDK::IMeetingConfirmRecoverHandler* handler) override {
        if (handler) handler->RecoverMeeting(false);
        EngineIpc::write(
            R"({"cmd":"error","stage":"join","msg":"join_failed","reason":"meeting-expired-or-deleted"})");
    }

    // IMeetingConfigurationFreeMeetingEvent (inherited; nothing to do).
    void onFreeMeetingRemainTime(unsigned int) override {}
    void onFreeMeetingNeedToUpgrade(
        ZOOMSDK::IMeetingConfigurationFreeMeetingEvent::FreeMeetingNeedUpgradeType,
        const zchar_t*) override {}
    void onFreeMeetingRemainTimeStopCountDown() override {}
    void onFreeMeetingUpgradeToGiftFreeTrialStart() override {}
    void onFreeMeetingUpgradeToGiftFreeTrialStop() override {}
    void onFreeMeetingUpgradeToProMeeting() override {}

 private:
    bool m_end_other_meeting = false;
};

class EngineMeetingEvent : public ZOOMSDK::IMeetingServiceEvent
#if defined(COREVIDEO_HAS_RECORDING_CTRL)
                         , public ZOOMSDK::IMeetingRecordingCtrlEvent
#endif
#if defined(COREVIDEO_HAS_LIVE_STREAM_CTRL)
                         , public ZOOMSDK::IMeetingLiveStreamCtrlEvent
#endif
{
public:
    EngineMeetingEvent(IpcFd e2p, ZOOMSDK::IMeetingService **meeting_svc,
                       EngineParticipants *participants,
                       EngineVideo *video_engine,
                       EngineShare *share_engine)
        : m_e2p(e2p), m_meeting_svc(meeting_svc),
          m_participants(participants), m_video_engine(video_engine),
          m_share_engine(share_engine) {}

    void resubscribe_raw_media(const char *reason)
    {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"raw_media_ready","reason":")" +
            std::string(reason ? reason : "unknown") + "\"}");
        m_raw_media_active = true;
        if (m_video_engine) {
            m_video_engine->set_raw_media_active(true);
            m_video_engine->resubscribe_all();
        }
        if (m_share_engine) {
            m_share_engine->set_raw_media_active(true);
            m_share_engine->resubscribe_all();
        }
        EngineAudio::instance().set_raw_media_active(true);
        EngineAudio::instance().retry_subscribe(reason ? reason : "raw_media_ready");
        emit_raw_media_status(true, reason ? reason : "raw_media_ready");
    }

    // First-class raw-media state event (IPC_EVT_RAW_MEDIA_STATUS): the core
    // mirrors this into its snapshot (`zoom.rawMediaActive`) so the shell's
    // Capture toggle reflects engine-reported truth, not command hope.
    static void emit_raw_media_status(bool active, const std::string &reason)
    {
        EngineIpc::write(
            std::string(R"({"cmd":")") + IPC_EVT_RAW_MEDIA_STATUS +
            R"(","active":)" + (active ? "true" : "false") +
            R"(,"reason":")" + json_escape(reason) + "\"}");
    }

    bool start_raw_media(const char *reason)
    {
        m_raw_media_requested = true;
#if defined(COREVIDEO_HAS_RECORDING_CTRL)
        if (!m_meeting_svc || !*m_meeting_svc) {
            EngineIpc::write(
                R"({"cmd":"error","msg":"raw_media_start_failed","reason":"not_in_meeting"})");
            return false;
        }

        auto *rec = (*m_meeting_svc)->GetMeetingRecordingController();
        if (!rec) {
            EngineIpc::write(
                R"({"cmd":"debug","stage":"recording_controller","code":-1})");
            return false;
        }

        const ZOOMSDK::SDKError set_event = rec->SetEvent(this);
        EngineIpc::write(
            R"({"cmd":"debug","stage":"recording_set_event","code":)" +
            std::to_string(static_cast<int>(set_event)) + "}");
        const ZOOMSDK::SDKError can_raw = rec->CanStartRawRecording();
        EngineIpc::write(
            R"({"cmd":"debug","stage":"can_start_raw_recording","code":)" +
            std::to_string(static_cast<int>(can_raw)) + "}");

        if (can_raw == ZOOMSDK::SDKERR_SUCCESS) {
            const ZOOMSDK::SDKError start_raw = rec->StartRawRecording();
            EngineIpc::write(
                R"({"cmd":"debug","stage":"start_raw_recording","code":)" +
                std::to_string(static_cast<int>(start_raw)) + "}");
            if (start_raw == ZOOMSDK::SDKERR_SUCCESS) {
                resubscribe_raw_media(reason ? reason : "manual_start");
                return true;
            }
            return false;
        }

        const ZOOMSDK::SDKError support_req =
            rec->IsSupportRequestLocalRecordingPrivilege();
        EngineIpc::write(
            R"({"cmd":"debug","stage":"support_recording_privilege_request","code":)" +
            std::to_string(static_cast<int>(support_req)) + "}");
        const ZOOMSDK::SDKError req = rec->RequestLocalRecordingPrivilege();
        EngineIpc::write(
            R"({"cmd":"debug","stage":"request_recording_privilege","code":)" +
            std::to_string(static_cast<int>(req)) + "}");
        return req == ZOOMSDK::SDKERR_SUCCESS;
#else
        EngineIpc::write(
            R"({"cmd":"error","msg":"raw_media_start_failed","reason":"recording_controller_unavailable"})");
        return false;
#endif
    }

    void set_host_start_fallback(uint64_t meeting_number,
                                 const std::string &display_name,
                                 const std::string &user_zak)
    {
        m_host_start_attempted = false;
        m_host_start_meeting_number = meeting_number;
        m_host_start_name = to_zstr(display_name);
        m_host_start_zak = to_zstr(user_zak);
    }

    void clear_host_start_fallback()
    {
        m_host_start_attempted = false;
        m_host_start_meeting_number = 0;
        m_host_start_name.clear();
        m_host_start_zak.clear();
    }

    bool try_host_start_after_external_join_failure()
    {
        if (m_host_start_attempted || m_host_start_meeting_number == 0 ||
            m_host_start_zak.empty() || !m_meeting_svc || !*m_meeting_svc) {
            return false;
        }
        m_host_start_attempted = true;

        ZOOMSDK::StartParam sp;
        sp.userType = ZOOMSDK::SDK_UT_WITHOUT_LOGIN;
        ZOOMSDK::StartParam4WithoutLogin &p = sp.param.withoutloginStart;
        p.meetingNumber = m_host_start_meeting_number;
        p.userZAK = m_host_start_zak.c_str();
        p.userName = m_host_start_name.empty() ? nullptr : m_host_start_name.c_str();
        p.zoomuserType = ZOOMSDK::ZoomUserType_APIUSER;
        p.isVideoOff = true;
        p.isAudioOff = false;
        p.isMyVoiceInMix = true;
        p.eAudioRawdataSamplingRate = ZOOMSDK::AudioRawdataSamplingRate_48K;
        p.eVideoRawdataColorspace = ZOOMSDK::VideoRawdataColorspace_BT709_F;

        const ZOOMSDK::SDKError err = (*m_meeting_svc)->Start(sp);
        EngineIpc::write(R"({"cmd":"debug","stage":"host_start_after_external_join_failure","code":)" +
                         std::to_string(static_cast<int>(err)) + "}");
        return err == ZOOMSDK::SDKERR_SUCCESS;
    }

    void stop_raw_media(const char *reason)
    {
        m_raw_media_requested = false;
#if defined(COREVIDEO_HAS_RECORDING_CTRL)
        if (m_meeting_svc && *m_meeting_svc) {
            auto *rec = (*m_meeting_svc)->GetMeetingRecordingController();
            if (rec) {
                const ZOOMSDK::SDKError err = rec->StopRawRecording();
                EngineIpc::write(
                    R"({"cmd":"debug","stage":"stop_raw_recording","code":)" +
                    std::to_string(static_cast<int>(err)) + "}");
            }
        }
#endif
        if (m_video_engine) {
            m_video_engine->set_raw_media_active(false);
            m_video_engine->unsubscribe_all();
        }
        if (m_share_engine)
            m_share_engine->set_raw_media_active(false);
        EngineAudio::instance().set_raw_media_active(false);
        EngineAudio::instance().reset_subscription(reason ? reason : "manual_stop");
        m_raw_media_active = false;
        EngineIpc::write(
            R"({"cmd":"debug","stage":"raw_media_stopped","reason":")" +
            std::string(reason ? reason : "manual_stop") + "\"}");
        emit_raw_media_status(false, reason ? reason : "manual_stop");
    }

#if defined(COREVIDEO_HAS_LIVE_STREAM_CTRL)
    bool start_raw_live_stream(const char *reason)
    {
        if (!m_meeting_svc || !*m_meeting_svc) return false;
        auto *stream = (*m_meeting_svc)->GetMeetingLiveStreamController();
        if (!stream) {
            EngineIpc::write(
                R"({"cmd":"debug","stage":"raw_live_stream_controller","code":-1})");
            return false;
        }

        const ZOOMSDK::SDKError set_event = stream->SetEvent(this);
        EngineIpc::write(
            R"({"cmd":"debug","stage":"raw_live_stream_set_event","code":)" +
            std::to_string(static_cast<int>(set_event)) + "}");

        const bool supported = stream->IsRawLiveStreamSupported();
        EngineIpc::write(
            R"({"cmd":"debug","stage":"raw_live_stream_supported","supported":)" +
            std::string(supported ? "true" : "false") + "}");
        if (!supported) return false;

        const ZOOMSDK::SDKError can_raw = stream->CanStartRawLiveStream();
        EngineIpc::write(
            R"({"cmd":"debug","stage":"can_start_raw_live_stream","code":)" +
            std::to_string(static_cast<int>(can_raw)) + "}");

#if defined(WIN32)
        const zchar_t *broadcast_url = L"https://corevideo.local/raw";
        const zchar_t *broadcast_name = L"CoreVideo Raw Media";
#else
        const zchar_t *broadcast_url = "https://corevideo.local/raw";
        const zchar_t *broadcast_name = "CoreVideo Raw Media";
#endif
        if (can_raw == ZOOMSDK::SDKERR_SUCCESS) {
            const ZOOMSDK::SDKError start_raw =
                stream->StartRawLiveStreaming(broadcast_url, broadcast_name);
            EngineIpc::write(
                R"({"cmd":"debug","stage":"start_raw_live_stream","code":)" +
                std::to_string(static_cast<int>(start_raw)) + "}");
            if (start_raw == ZOOMSDK::SDKERR_SUCCESS) {
                resubscribe_raw_media(reason ? reason : "raw_live_stream_started");
                return true;
            }
        }

        const ZOOMSDK::SDKError req =
            stream->RequestRawLiveStreaming(broadcast_url, broadcast_name);
        EngineIpc::write(
            R"({"cmd":"debug","stage":"request_raw_live_stream","code":)" +
            std::to_string(static_cast<int>(req)) + "}");
        return false;
    }
#endif

    void onMeetingStatusChanged(ZOOMSDK::MeetingStatus status, int iResult) override {
        // Comms: before anything below (resets mic ownership synchronously).
        if (!g_feed_mode) EngineComms::instance().on_meeting_status(static_cast<int>(status));
        EngineIpc::write(R"({"cmd":"debug","stage":"meeting_status","status":)" +
            std::to_string(static_cast<int>(status)) +
            R"(,"result":)" + std::to_string(iResult) + "}");
        switch (status) {
        case ZOOMSDK::MEETING_STATUS_IN_WAITING_ROOM:
            EngineIpc::write(R"({"cmd":"waiting_room"})");
            break;
        case ZOOMSDK::MEETING_STATUS_INMEETING:
            EngineIpc::write( R"({"cmd":"joined"})");
            if (g_feed_mode && m_meeting_svc && *m_meeting_svc)
                EngineFeed::instance().on_joined(*m_meeting_svc);
            if (m_participants && m_meeting_svc && *m_meeting_svc) {
                auto *part_ctrl = (*m_meeting_svc)->GetMeetingParticipantsController();
                if (!part_ctrl) {
                    // Without the participants controller we cannot build a
                    // roster (GetParticipantsList/GetUserByUserID live on it);
                    // surface it rather than silently attaching null.
                    EngineIpc::write(
                        R"({"cmd":"debug","stage":"participants_controller","code":-1})");
                }
                m_participants->attach(
                    part_ctrl,
                    (*m_meeting_svc)->GetMeetingAudioController(),
                    (*m_meeting_svc)->GetMeetingVideoController());
            }
            if (m_share_engine && m_meeting_svc && *m_meeting_svc) {
                auto *share_ctrl = (*m_meeting_svc)->GetMeetingShareController();
                if (!share_ctrl) {
                    EngineIpc::write(
                        R"({"cmd":"debug","stage":"share_controller","code":-1})");
                }
                m_share_engine->attach(share_ctrl);
            }
            break;
        case ZOOMSDK::MEETING_STATUS_DISCONNECTING:
        case ZOOMSDK::MEETING_STATUS_ENDED:
            stop_raw_media("meeting_left");
#if defined(COREVIDEO_HAS_LIVE_STREAM_CTRL)
            if (m_meeting_svc && *m_meeting_svc) {
                auto *stream = (*m_meeting_svc)->GetMeetingLiveStreamController();
                if (stream) {
                    stream->SetEvent(nullptr);
                    const ZOOMSDK::SDKError err = stream->StopRawLiveStream();
                    EngineIpc::write(
                        R"({"cmd":"debug","stage":"stop_raw_live_stream","code":)" +
                        std::to_string(static_cast<int>(err)) + "}");
                }
            }
#endif
#if defined(COREVIDEO_HAS_RAW_ARCHIVING)
            if (m_meeting_svc && *m_meeting_svc) {
                auto *raw = (*m_meeting_svc)->GetMeetingRawArchivingController();
                if (raw) {
                    const ZOOMSDK::SDKError err = raw->StopRawArchiving();
                    EngineIpc::write(
                        R"({"cmd":"debug","stage":"stop_raw_archiving","code":)" +
                        std::to_string(static_cast<int>(err)) + "}");
                }
            }
#endif
            if (m_participants) m_participants->detach();
            if (m_share_engine) m_share_engine->detach();
            EngineIpc::write( R"({"cmd":"left"})");
            break;
        case ZOOMSDK::MEETING_STATUS_FAILED:
            if (iResult == ZOOMSDK::MEETING_FAIL_UNABLE_TO_JOIN_EXTERNAL_MEETING &&
                try_host_start_after_external_join_failure()) {
                EngineIpc::write(
                    R"({"cmd":"debug","stage":"external_join_failed_retrying_host_start"})");
                break;
            }
            EngineAudio::instance().reset_subscription("meeting_failed");
            if (m_participants) m_participants->detach();
            if (m_share_engine) m_share_engine->detach();
            EngineIpc::write( R"({"cmd":"error","msg":"meeting_failed","code":)" +
                           std::to_string(iResult) + R"(,"reason":")" +
                           meeting_fail_name(iResult) + "\"}");
            break;
        default: break;
        }
    }
    void onMeetingStatisticsWarningNotification(ZOOMSDK::StatisticsWarningType) override {}
    void onMeetingParameterNotification(const ZOOMSDK::MeetingParameter *) override {}
    void onSuspendParticipantsActivities() override {}
    void onAICompanionActiveChangeNotice(bool) override {}
    void onMeetingTopicChanged(const zchar_t *) override {}
    void onMeetingFullToWatchLiveStream(const zchar_t *) override {}
    void onUserNetworkStatusChanged(ZOOMSDK::MeetingComponentType component,
                                    ZOOMSDK::ConnectionQuality level,
                                    unsigned int user_id, bool uplink) override
    {
        if (m_participants) m_participants->note_network_quality(user_id, component, level, uplink);
    }
#if defined(WIN32)
    void onAppSignalPanelUpdated(ZOOMSDK::IMeetingAppSignalHandler *) override {}
#endif

#if defined(COREVIDEO_HAS_RECORDING_CTRL)
    void onRecordingStatus(ZOOMSDK::RecordingStatus status) override
    {
        EngineIpc::write(R"({"cmd":"debug","stage":"recording_status","status":)" +
            std::to_string(static_cast<int>(status)) + "}");
    }
    void onCloudRecordingStatus(ZOOMSDK::RecordingStatus status) override
    {
        EngineIpc::write(R"({"cmd":"debug","stage":"cloud_recording_status","status":)" +
            std::to_string(static_cast<int>(status)) + "}");
    }
    void onRecordPrivilegeChanged(bool can_rec) override
    {
        EngineIpc::write(R"({"cmd":"debug","stage":"record_privilege_changed","can_record":)" +
            std::string(can_rec ? "true" : "false") + "}");
        // Zoom grants recording privilege through TWO paths: the request popup
        // (onLocalRecordingPrivilegeRequestStatus, handled below) and a direct
        // privilege change (host uses the participant "Allow record" menu, or a
        // role change). This handler used to only LOG the second path — so when
        // the host granted that way, every deferred video/audio subscription
        // just sat there and the operator stared at black tiles until they
        // toggled Capture off/on by hand (live meeting, 2026-08-09: 37 dark
        // seconds ended by a manual toggle). Same recipe as the granted-request
        // path, gated on "we want raw media and do not have it yet" so the two
        // paths cannot double-start.
        if (!can_rec || !m_raw_media_requested || m_raw_media_active ||
            !m_meeting_svc || !*m_meeting_svc)
            return;
        auto *rec = (*m_meeting_svc)->GetMeetingRecordingController();
        if (!rec) return;
        const ZOOMSDK::SDKError start_raw = rec->StartRawRecording();
        EngineIpc::write(
            R"({"cmd":"debug","stage":"start_raw_recording_after_privilege_change","code":)" +
            std::to_string(static_cast<int>(start_raw)) + "}");
        if (start_raw == ZOOMSDK::SDKERR_SUCCESS)
            resubscribe_raw_media("record_privilege_changed");
    }
    void onLocalRecordingPrivilegeRequestStatus(
        ZOOMSDK::RequestLocalRecordingStatus status) override
    {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"recording_privilege_request_status","status":)" +
            std::to_string(static_cast<int>(status)) + "}");
        if (status != ZOOMSDK::RequestLocalRecording_Granted ||
            !m_raw_media_requested || !m_meeting_svc || !*m_meeting_svc)
            return;

        auto *rec = (*m_meeting_svc)->GetMeetingRecordingController();
        if (!rec) return;
        const ZOOMSDK::SDKError start_raw = rec->StartRawRecording();
        EngineIpc::write(
            R"({"cmd":"debug","stage":"start_raw_recording_after_grant","code":)" +
            std::to_string(static_cast<int>(start_raw)) + "}");
        if (start_raw == ZOOMSDK::SDKERR_SUCCESS)
            resubscribe_raw_media("recording_privilege_granted");
#if defined(COREVIDEO_HAS_LIVE_STREAM_CTRL)
        else
            start_raw_live_stream("recording_grant_start_failed");
#endif
    }
    void onRequestCloudRecordingResponse(
        ZOOMSDK::RequestStartCloudRecordingStatus status) override
    {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"cloud_recording_request_status","status":)" +
            std::to_string(static_cast<int>(status)) + "}");
    }
    void onLocalRecordingPrivilegeRequested(
        ZOOMSDK::IRequestLocalRecordingPrivilegeHandler *) override {}
    void onStartCloudRecordingRequested(
        ZOOMSDK::IRequestStartCloudRecordingHandler *) override {}
#if defined(WIN32)
    void onRecording2MP4Done(bool, int, const zchar_t *) override {}
    void onRecording2MP4Processing(int) override {}
    void onCustomizedLocalRecordingSourceNotification(
        ZOOMSDK::ICustomizedLocalRecordingLayoutHelper *) override {}
#endif
    void onCloudRecordingStorageFull(time_t) override {}
    void onEnableAndStartSmartRecordingRequested(
        ZOOMSDK::IRequestEnableAndStartSmartRecordingHandler *) override {}
    void onSmartRecordingEnableActionCallback(
        ZOOMSDK::ISmartRecordingEnableActionHandler *) override {}
#if defined(__linux__)
    void onTranscodingStatusChanged(ZOOMSDK::TranscodingStatus, const zchar_t *) override {}
#endif
#endif
#if defined(COREVIDEO_HAS_LIVE_STREAM_CTRL)
    void onLiveStreamStatusChange(ZOOMSDK::LiveStreamStatus status) override
    {
        EngineIpc::write(R"({"cmd":"debug","stage":"live_stream_status","status":)" +
            std::to_string(static_cast<int>(status)) + "}");
    }
    void onRawLiveStreamPrivilegeChanged(bool has_privilege) override
    {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"raw_live_stream_privilege_changed","has_privilege":)" +
            std::string(has_privilege ? "true" : "false") + "}");
        if (has_privilege)
            start_raw_live_stream("raw_live_stream_privilege_granted");
    }
    void onRawLiveStreamPrivilegeRequestTimeout() override
    {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"raw_live_stream_privilege_timeout"})");
    }
    void onUserRawLiveStreamPrivilegeChanged(unsigned int userid,
                                             bool has_privilege) override
    {
        EngineIpc::write(
            R"({"cmd":"debug","stage":"user_raw_live_stream_privilege_changed","user_id":)" +
            std::to_string(userid) + R"(,"has_privilege":)" +
            std::string(has_privilege ? "true" : "false") + "}");
    }
    void onRawLiveStreamPrivilegeRequested(
        ZOOMSDK::IRequestRawLiveStreamPrivilegeHandler *) override {}
    void onUserRawLiveStreamingStatusChanged(
        ZOOMSDK::IList<ZOOMSDK::RawLiveStreamInfo> *) override {}
    void onLiveStreamReminderStatusChanged(bool) override {}
    void onLiveStreamReminderStatusChangeFailed() override {}
    void onUserThresholdReachedForLiveStream(int) override {}
#endif
private:
    IpcFd m_e2p;
    ZOOMSDK::IMeetingService **m_meeting_svc = nullptr;
    EngineParticipants *m_participants = nullptr;
    EngineVideo *m_video_engine = nullptr;
    EngineShare *m_share_engine = nullptr;
    bool m_raw_media_requested = false;
    bool m_raw_media_active = false;
    bool m_host_start_attempted = false;
    uint64_t m_host_start_meeting_number = 0;
    std::basic_string<zchar_t> m_host_start_name;
    std::basic_string<zchar_t> m_host_start_zak;
};

// ── Entry point ───────────────────────────────────────────────────────────────

int main(int argc, char **argv)
{
    // Per-instance IPC token from the parent (ZoomEngineProcessClient). Isolates
    // this engine's pipes / sockets / SHM regions from any other process on the
    // base "ZoomObsPlugin_" name — chiefly the OBS zoom plugin. Set the SHM
    // prefix before any pipe or SDK callback can create a region.
    const std::string ipc_token = ipc_token_from_args(argc, argv);
    EngineIpc::set_shm_prefix(ipc_token);
    for (int i = 1; i < argc && argv[i]; ++i)
        if (std::string(argv[i]) == "--feed") g_feed_mode = true;
    if (g_feed_mode) EngineFeed::instance().configure(ipc_token);
    trace_engine_stage("main:entered");
    IpcFd p2e = kIpcInvalidFd;
    IpcFd e2p = kIpcInvalidFd;
    if (!ipc_setup(p2e, e2p, ipc_token)) return 1;
    trace_engine_stage("main:ipc_ready");
    EngineIpc::init(e2p); // must be called before any SDK callbacks can fire

    EngineIpc::write(R"({"cmd":"ready"})");

    ZOOMSDK::IAuthService    *auth_svc    = nullptr;
    ZOOMSDK::IMeetingService *meeting_svc = nullptr;
    EngineAuthEvent    auth_event(e2p);
    EngineParticipants participants(e2p);
    EngineVideo        video_engine;
    EngineShare        share_engine(&participants);
    EngineMeetingEvent meeting_event(e2p, &meeting_svc, &participants,
                                     &video_engine, &share_engine);
    // #475. Lives as long as the meeting service it is registered on; the SDK
    // holds a raw pointer, so it must outlive every Join.
    EngineConfigurationEvent configuration_event;

    // Persistent wide-string storage for async SDK calls (JoinParam / AuthContext
    // hold raw pointers — these must outlive the Join/SDKAuth call).
#if defined(WIN32)
    std::wstring g_wide_jwt;
    std::wstring g_wide_public_app_key;
    std::wstring g_wide_name;
    std::wstring g_wide_psw;
    std::wstring g_wide_on_behalf_token;
    std::wstring g_wide_user_zak;
    std::wstring g_wide_app_privilege_token;
#else
    std::string g_wide_jwt;
    std::string g_wide_public_app_key;
    std::string g_wide_name;
    std::string g_wide_psw;
    std::string g_wide_on_behalf_token;
    std::string g_wide_user_zak;
    std::string g_wide_app_privilege_token;
#endif

    std::atomic<bool> running{true};
    std::string line;

    // Comms (Zoom talkback), ticked from this thread's message pump.
    if (!g_feed_mode) EngineComms::instance().start(&meeting_svc);

    // Heartbeat: emit a ping every ~2s so the plugin can detect a hung-but-alive
    // engine (process running, pipe silent). Stop the loop if a write fails.
    std::thread heartbeat([&running]() {
        while (running.load(std::memory_order_acquire)) {
            for (int i = 0; i < 20 && running.load(std::memory_order_acquire); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (!running.load(std::memory_order_acquire)) break;
            if (!EngineIpc::write(R"({"cmd":"ping"})")) break;
        }
    });

    while (running) {
#if defined(WIN32)
        if (!ipc_read_line_with_message_pump(p2e, line)) break;
#else
        if (!ipc_read_line(p2e, line)) break; // EOF or connection closed
#endif
        if (line.empty()) continue;

        // Comms: comms_* lines first -- the dispatch below matches "quit",
        // "join" and "leave" as substrings, and a device name may hold one.
        if (!g_feed_mode && EngineComms::instance().handle_line(line)) continue;

        if (line.find(IPC_CMD_QUIT) != std::string::npos) {
            running = false;

        } else if (line.find(IPC_CMD_INIT) != std::string::npos) {
            std::string jwt = json_str(line, "jwt");
            std::string public_app_key = json_str(line, "public_app_key");
            EngineIpc::write(R"({"cmd":"debug","stage":"init_received"})");

            ZOOMSDK::InitParam init_param;
#if defined(WIN32)
            init_param.strWebDomain = L"https://zoom.us";
            // #582: Zoom SDK team recommendation for the intermittent brightness
            // excursion. Set before InitSDK; the SDK otherwise defaults to Auto.
            init_param.renderOpts.renderPostProcessing = ZOOMSDK::ZoomSDKRenderPostProcessing_Disable;
            EngineIpc::write(R"({"cmd":"debug","stage":"sdk_render_options","renderPostProcessing":"disabled"})");
#else
            init_param.strWebDomain = "https://zoom.us";
#endif
            init_param.enableGenerateDump = true;
            init_param.enableLogByDefault = true;
            init_param.rawdataOpts.videoRawdataMemoryMode = ZOOMSDK::ZoomSDKRawDataMemoryModeHeap;
            init_param.rawdataOpts.audioRawdataMemoryMode = ZOOMSDK::ZoomSDKRawDataMemoryModeHeap;
            // #1538: the feed gets its own SDK user data path so it and the
            // main meeting's engine can both InitSDK (either one first); the
            // main engine keeps the default path (feed/feed_sdk_options.h).
            const feed::EngineRole role = g_feed_mode ? feed::EngineRole::Feed : feed::EngineRole::Main;
            feed::ApplyRoleInitOptions(init_param, role);
            EngineIpc::write(std::string(R"({"cmd":"debug","stage":"sdk_init_options","role":")") +
                             (g_feed_mode ? "feed" : "main") + R"(","sdk_path_postfix":")" +
                             (feed::SdkPathPostfix(role) ? feed::SdkPathPostfix(role) : "") + "\"}");
            EngineIpc::write(R"({"cmd":"debug","stage":"before_init_sdk"})");
            ZOOMSDK::SDKError err = ZOOMSDK::InitSDK(init_param);
            EngineIpc::write(R"({"cmd":"debug","stage":"after_init_sdk","code":)" +
                std::to_string(static_cast<int>(err)) + "}");
            if (err != ZOOMSDK::SDKERR_SUCCESS) {
                EngineIpc::write(R"({"cmd":"auth_fail","stage":"init","code":)" +
                    std::to_string(static_cast<int>(err)) + "}");
                continue;
            }

            EngineIpc::write(R"({"cmd":"debug","stage":"before_create_auth"})");
            err = ZOOMSDK::CreateAuthService(&auth_svc);
            EngineIpc::write(R"({"cmd":"debug","stage":"after_create_auth","code":)" +
                std::to_string(static_cast<int>(err)) + "}");
            if (err != ZOOMSDK::SDKERR_SUCCESS || !auth_svc) {
                EngineIpc::write(R"({"cmd":"auth_fail","stage":"create_auth","code":)" +
                    std::to_string(static_cast<int>(err)) + "}");
                continue;
            }
            auth_svc->SetEvent(&auth_event);
            ZOOMSDK::AuthContext ctx{};
            if (!public_app_key.empty()) {
                jwt.clear();
                g_wide_jwt.clear();
                g_wide_public_app_key = to_zstr(public_app_key);
                ctx.publicAppKey = g_wide_public_app_key.c_str();
                ctx.jwt_token = nullptr;
                g_current_auth_mode = "public_app_key";
            } else {
                g_wide_public_app_key.clear();
                g_wide_jwt = to_zstr(jwt); // persists for async SDKAuth call
                ctx.jwt_token = g_wide_jwt.c_str();
                g_current_auth_mode = "jwt";
            }
            EngineIpc::write(
                R"({"cmd":"debug","stage":"before_sdk_auth","auth_mode":")" +
                std::string(public_app_key.empty() ? "jwt" : "public_app_key") +
                R"(","jwt_present":)" +
                std::string(jwt.empty() ? "false" : "true") +
                R"(,"public_app_key_present":)" +
                std::string(public_app_key.empty() ? "false" : "true") +
                R"(,"public_app_key_tail":")" +
                json_escape(redacted_tail(public_app_key)) + "\"" +
                "}");
            err = auth_svc->SDKAuth(ctx);
            EngineIpc::write(R"({"cmd":"debug","stage":"after_sdk_auth","code":)" +
                std::to_string(static_cast<int>(err)) + "}");
            if (err != ZOOMSDK::SDKERR_SUCCESS) {
                EngineIpc::write(R"({"cmd":"auth_fail","stage":"sdk_auth","code":)" +
                    std::to_string(static_cast<int>(err)) + "}");
            }

        } else if (line.find(IPC_CMD_JOIN) != std::string::npos) {
            std::string meeting_id   = json_str(line, "meeting_id");
            std::string passcode     = json_str(line, "passcode");
            std::string display_name = json_str(line, "display_name");
            std::string on_behalf_token = json_str(line, "on_behalf_token");
            std::string user_zak = json_str(line, "user_zak");
            std::string app_privilege_token = json_str(line, "app_privilege_token");
            // #475: an EXPLICIT per-join choice, never a stored preference. It
            // is re-read on every join, so a takeover can never leak into the
            // next one and silently evict the operator's own Zoom client.
            const bool end_other_meeting =
                line.find("\"end_other_meeting\":true") != std::string::npos;
            configuration_event.set_end_other_meeting(end_other_meeting);
            // Comms: only a capture-only join (Edge) lets talkback install the
            // silent virtual mic and unmute. Pro's joins never carry the flag, so
            // the operator's meeting mic is left exactly as they set it.
            if (!g_feed_mode)
                EngineComms::instance().set_capture_only(
                    line.find("\"capture_only\":true") != std::string::npos);
            if (display_name.empty()) display_name = "CoreVideo Pro";
            EngineIpc::write(R"({"cmd":"debug","stage":"join_received","meeting_id":")" +
                json_escape(meeting_id) + R"(","has_on_behalf_token":)" +
                std::string(on_behalf_token.empty() ? "false" : "true") +
                R"(,"has_user_zak":)" +
                std::string(user_zak.empty() ? "false" : "true") +
                R"(,"has_app_privilege_token":)" +
                std::string(app_privilege_token.empty() ? "false" : "true") + "}");

            if (!meeting_svc) {
                ZOOMSDK::CreateMeetingService(&meeting_svc);
                if (meeting_svc) {
                    meeting_svc->SetEvent(&meeting_event);
                    // #475: without this the SDK's join-time prompts are never
                    // answered and a prompted join hangs until our timeout.
                    if (auto* configuration = meeting_svc->GetMeetingConfiguration()) {
                        configuration->SetEvent(&configuration_event);
                    } else {
                        EngineIpc::write(
                            R"({"cmd":"debug","stage":"meeting_configuration","code":-1})");
                    }
                }
            }
            if (meeting_svc && !meeting_id.empty()) {
                // Store as persistent variables so JoinParam raw pointers
                // remain valid for the duration of the async Join() call.
                g_wide_name = to_zstr(display_name);
                g_wide_psw  = to_zstr(passcode);
                g_wide_on_behalf_token = to_zstr(on_behalf_token);
                g_wide_user_zak = to_zstr(user_zak);
                g_wide_app_privilege_token = to_zstr(app_privilege_token);

                uint64_t meeting_number = 0;
                try {
                    meeting_number = std::stoull(meeting_id);
                } catch (...) {
                    EngineIpc::write( R"({"cmd":"error","msg":"invalid_meeting_id"})");
                    continue;
                }
                if (!user_zak.empty())
                    meeting_event.set_host_start_fallback(meeting_number, display_name, user_zak);
                else
                    meeting_event.clear_host_start_fallback();

                ZOOMSDK::JoinParam jp;
                jp.userType = ZOOMSDK::SDK_UT_WITHOUT_LOGIN;
                ZOOMSDK::JoinParam4WithoutLogin &p = jp.param.withoutloginuserJoin;
                p.meetingNumber             = meeting_number;
                p.userName                  = g_wide_name.c_str();
                p.psw                       = passcode.empty() ? nullptr : g_wide_psw.c_str();
                p.onBehalfToken             = on_behalf_token.empty() ? nullptr : g_wide_on_behalf_token.c_str();
                p.userZAK                   = user_zak.empty() ? nullptr : g_wide_user_zak.c_str();
                p.app_privilege_token       = app_privilege_token.empty() ? nullptr : g_wide_app_privilege_token.c_str();
                p.isVideoOff                = false;
                p.isAudioOff                = false;
                // The feed's own voice (Program-minus) must never come back in
                // the mixed audio it receives from meeting B.
                p.isMyVoiceInMix            = !g_feed_mode;
                p.eAudioRawdataSamplingRate = ZOOMSDK::AudioRawdataSamplingRate_48K;
                p.eVideoRawdataColorspace   = ZOOMSDK::VideoRawdataColorspace_BT709_F;
                // The feed's camera and mic are in place before Zoom opens them.
                if (g_feed_mode) EngineFeed::instance().install();
                ZOOMSDK::SDKError err = meeting_svc->Join(jp);
                EngineIpc::write(R"({"cmd":"debug","stage":"after_join","code":)" +
                    std::to_string(static_cast<int>(err)) + "}");
                if (err != ZOOMSDK::SDKERR_SUCCESS) {
                    EngineIpc::write(R"({"cmd":"error","stage":"join","msg":"join_failed","code":)" +
                        std::to_string(static_cast<int>(err)) + R"(,"reason":")" +
                        sdk_error_name(err) + "\"}");
                }
            }

        } else if (line.find(IPC_CMD_LEAVE) != std::string::npos) {
            if (meeting_svc)
                meeting_svc->Leave(ZOOMSDK::LEAVE_MEETING);

        } else if (line.find(IPC_CMD_START_MEDIA) != std::string::npos) {
            meeting_event.start_raw_media("manual_start");

        } else if (line.find(IPC_CMD_STOP_MEDIA) != std::string::npos) {
            meeting_event.stop_raw_media("manual_stop");

        } else if (ipc_command_is(line, IPC_CMD_SUBSCRIBE_AUDIO)) {
            std::string uuid = json_str(line, "source_uuid");
            uint32_t    pid  = json_uint(line, "participant_id");
            const bool isolate_audio =
                line.find(R"("isolate_audio":true)") != std::string::npos;
            const bool audience_audio =
                line.find(R"("audience_audio":true)") != std::string::npos;
            // #1460: the screen sharer's computer sound (the core sends it
            // for subscription screen-share-audio-0-program).
            const bool share_audio =
                line.find(R"("share_audio":true)") != std::string::npos;
            if (is_valid_source_uuid(uuid)) {
                EngineAudio::instance().init(e2p, uuid, pid,
                                             isolate_audio, audience_audio,
                                             share_audio);
            }

        } else if (ipc_command_is(line, "iso_video")) {
            const auto uuid = json_str(line, "source_uuid");
            const auto epoch = json_uint(line, "epoch");
            if (is_valid_source_uuid(uuid) && !IsoVideoDemand::instance().set(uuid, epoch))
                EngineIpc::write("{\"cmd\":\"error\",\"stage\":\"iso_video\",\"reason\":\"arrival_ring_capacity\"}");
        } else if (ipc_command_is(line, IPC_CMD_UNSUBSCRIBE)) {
            std::string uuid = json_str(line, "source_uuid");
            if (is_valid_source_uuid(uuid)) {
                video_engine.unsubscribe(uuid);
                share_engine.unsubscribe(uuid);
                EngineAudio::instance().remove(uuid);
            }

        } else if (ipc_command_is(line, IPC_CMD_SUBSCRIBE)) {
            std::string uuid = json_str(line, "source_uuid");
            uint32_t    pid  = json_uint(line, "participant_id");
            uint32_t    res  = json_uint(line, "resolution");
            if (res > 2) res = 1;
            const bool isolate_audio =
                line.find(R"("isolate_audio":true)") != std::string::npos;
            const bool audience_audio =
                line.find(R"("audience_audio":true)") != std::string::npos;
            if (is_valid_source_uuid(uuid)) {
                const std::string mode = json_str(line, "mode");
                if (mode == "screenshare") {
                    share_engine.subscribe(uuid, e2p);
                } else {
                    video_engine.subscribe(pid, uuid, e2p, res);
                }
            }

        }
    }

    // Stop the heartbeat before tearing down the SDK / IPC.
    running.store(false, std::memory_order_release);
    if (heartbeat.joinable()) heartbeat.join();

    // Comms: talkback threads (audio worker, TX pacer) are joined and any
    // silent mic removed while the SDK is still fully alive.
    if (!g_feed_mode) EngineComms::instance().shutdown();
    // Feed: the pacer and video threads stop and the sources are removed while
    // the SDK is still fully alive.
    if (g_feed_mode) EngineFeed::instance().shutdown();

    if (meeting_svc) meeting_svc->Leave(ZOOMSDK::LEAVE_MEETING);

    // ZoomISO teardown-order rule: stop raw media and destroy every
    // per-participant video renderer BEFORE CleanUPSDK(). EngineVideo is a
    // stack local, so without this its ParticipantSubscription destructors
    // (unSubscribe()/destroyRenderer()) would run AFTER the SDK teardown —
    // the exact destroy-renderers-after-stopping-the-SDK ordering that froze
    // the reference product in production. stop_raw_media() drops raw-media
    // active on video/share/audio and unsubscribes all video sources.
    meeting_event.stop_raw_media("shutdown");

#if defined(WIN32)
    // Bounded drain: the SDK delivers Leave/unsubscribe completions on this
    // STA thread's message pump. Give them a short, bounded window to land
    // before CleanUPSDK() rips the runtime down. Never wait unbounded here —
    // a hung SDK must not turn engine exit into a hang.
    for (int i = 0; i < 5; ++i) {
        pump_windows_messages();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    pump_windows_messages();
#endif

    share_engine.detach();
    EngineAudio::instance().shutdown();
    engine_settings::release();
    ZOOMSDK::CleanUPSDK();
    ipc_teardown(p2e, e2p, ipc_token);
    return 0;
}

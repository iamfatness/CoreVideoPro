// Offline SDK-boundary fixture. Only the controller lookup and retry clock are
// replaced. The production helper owns the targets, delegates and SHM writes.
#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>
#import <ZoomSDK/ZoomSDK.h>
#include <deque>
#include <iostream>
#include <map>
#include <vector>

static std::deque<dispatch_block_t> timers;
static std::deque<dispatch_block_t> mainQueue;
static void queueMain(dispatch_queue_t, dispatch_block_t block)
{
    mainQueue.push_back(Block_copy(block));
}
static std::vector<int64_t> delays;
static dispatch_time_t relativeDeadline(dispatch_time_t, int64_t delay) { return delay; }
static void queueRetry(dispatch_time_t delay, dispatch_queue_t, dispatch_block_t block)
{
    delays.push_back(delay);
    timers.push_back(Block_copy(block));
}
#define dispatch_time relativeDeadline
#define dispatch_after queueRetry
#define dispatch_async queueMain
#define main zoomHelperMain
#include "../zoom-engine/engine/main-macos.mm"
#undef main
#undef dispatch_time
#undef dispatch_after
#undef dispatch_async

static bool granted = false;
static bool camerasReady = false;
static ZoomSDKError createResult = ZoomSDKError_Success;
static bool controllerAvailable = true;
static FILE *events;
static unsigned starts = 0, prompts = 0;
static std::map<unsigned, unsigned> subscriptions;

@interface ScriptedRenderer : NSObject
@property(assign) id<ZoomSDKRendererDelegate> delegate;
@end
@implementation ScriptedRenderer
- (ZoomSDKError)setResolution:(ZoomSDKResolution)tier { return ZoomSDKError_Success; }
- (ZoomSDKError)subscribe:(unsigned)pid rawDataType:(ZoomSDKRawDataType)type
{
    ++subscriptions[pid];
    return camerasReady || pid == 1 ? ZoomSDKError_Success : ZoomSDKError_WrongUsage;
}
- (ZoomSDKError)unSubscribe { return ZoomSDKError_Success; }
@end

@interface ScriptedControllers : NSObject
@property(assign) id<ZoomSDKMeetingRecordDelegate> delegate;
@end
@implementation ScriptedControllers
- (id)getRawDataController { return controllerAvailable ? self : nil; }
- (id)getMeetingActionController { return nil; }
- (id)getMeetingService { return self; }
- (id)getRecordController { return self; }
- (ZoomSDKError)canStartRawRecording { return granted ? ZoomSDKError_Success : ZoomSDKError_NoPermission; }
- (ZoomSDKError)isSupportRequestLocalRecordingPrivilege { return ZoomSDKError_Success; }
- (ZoomSDKError)requestLocalRecordingPrivilege { ++prompts; return ZoomSDKError_Success; }
- (ZoomSDKError)startRawRecording { ++starts; return ZoomSDKError_Success; }
- (ZoomSDKError)stopRawRecording { return ZoomSDKError_Success; }
- (ZoomSDKError)createRender:(ZoomSDKRenderer **)renderer
{
    if (createResult != ZoomSDKError_Success) return createResult;
    *renderer = (ZoomSDKRenderer *)[[ScriptedRenderer alloc] init];
    return ZoomSDKError_Success;
}
- (ZoomSDKError)destroyRender:(ZoomSDKRenderer *)renderer
{
    [renderer release];
    return ZoomSDKError_Success;
}
@end

static ScriptedControllers *controllers;
static id scriptedSdk(id, SEL) { return controllers; }

static void check(bool condition, const char *claim)
{
    if (!condition) { std::cerr << "FAIL: " << claim << '\n'; std::exit(1); }
}

// A real 2x2 I420 packet, also able to rebind while the real normalizer has
// unlocked the camera map. This hits the second renderer identity check.
@interface Packet : NSObject {
    char _y[4], _u, _v;
    unsigned _uReads;
}
@property(assign) dispatch_block_t duringPrepare;
@end
@implementation Packet
- (unsigned)getStreamWidth { return 2; }
- (unsigned)getStreamHeight { return 2; }
- (char *)getYBuffer { return _y; }
- (char *)getUBuffer {
    if (++_uReads == 2 && self.duringPrepare) self.duringPrepare();
    return &_u;
}
- (char *)getVBuffer { return &_v; }
- (BOOL)isLimitedI420 { return self.duringPrepare != nil; }
@end

static void drain(std::deque<dispatch_block_t> &queue)
{
    unsigned turns = 0;
    while (!queue.empty()) {
        check(++turns <= 32, "retry and cleanup work terminates");
        dispatch_block_t task = queue.front();
        queue.pop_front();
        task();
        Block_release(task);
    }
}

static void sendFrame(CVRenderer *delegate, dispatch_block_t duringPrepare = nil)
{
    Packet *packet = [[Packet alloc] init];
    packet.duringPrepare = duringPrepare;
    [delegate onRawDataReceived:(ZoomSDKYUVRawDataI420 *)packet];
    [packet release];
}

static void repeatedJoined()
{
    CVMeetingDelegate *meeting = [[CVMeetingDelegate alloc] init];
    [meeting onMeetingStatusChange:ZoomSDKMeetingStatus_InMeeting
                      meetingError:ZoomSDKMeetingError_Success EndReason:EndMeetingReason_None];
    [meeting release];
}

static void latePrivilege()
{
    for (unsigned pid = 1; pid <= 6; ++pid)
        video_subscribe(pid, "camera" + std::to_string(pid), 2);
    video_subscribe(2, "second-view", 2);
    handle_start_media("manual_start");
    [controllers.delegate onLocalRecordingPrivilegeRequestStatus:ZoomSDKRequestLocalRecordingStatus_Denied];
    check(prompts == 1 && subscriptions.empty(), "pending permission makes no renderer calls");
    granted = true;
    [controllers.delegate onRecordPrivilegeChange:YES];
    check(g_video.size() == 6 && g_video.at(2).targets.size() == 2,
          "all six desired cameras and both fan-out targets survive the failed grant replay");
    repeatedJoined();
    [controllers.delegate onLocalRecordingPrivilegeRequestStatus:ZoomSDKRequestLocalRecordingStatus_Granted];
    check(starts == 1 && prompts == 1, "duplicate grant does not restart recording or prompt again");
    for (unsigned pid = 1; pid <= 6; ++pid)
        video_subscribe(pid, "camera" + std::to_string(pid), 2);
    check(timers.size() == 5, "only failed participants have a retry");
    camerasReady = true;
    drain(timers);
    check(subscriptions.at(1) == 1, "healthy participant keeps its renderer");
    for (const auto &entry : g_video) {
        check(entry.second.renderer != nil, "late privilege recovers every failed participant");
        sendFrame(entry.second.delegate);
        for (const auto &target : entry.second.targets) {
            auto *header = static_cast<ShmFrameHeader *>(target.second.shm.ptr);
            check(header && header->sequence == 2 && header->width == 2 && header->height == 2,
                  "first SDK frame reaches every camera and fan-out SHM target");
        }
    }
}

static NSDictionary *eventFor(unsigned pid, NSString *failure, NSString *stage)
{
    const auto size = lseek(fileno(events), 0, SEEK_CUR);
    std::string data(size, '\0');
    check(pread(fileno(events), data.data(), data.size(), 0) == size, "read helper IPC");
    for (NSString *line in [[NSString stringWithUTF8String:data.c_str()] componentsSeparatedByString:@"\n"]) {
        if (!line.length) continue;
        NSDictionary *event = [NSJSONSerialization JSONObjectWithData:
            [line dataUsingEncoding:NSUTF8StringEncoding] options:0 error:nullptr];
        check(event != nil, "helper IPC events are valid JSON");
        if ([event[@"participant_id"] unsignedIntValue] == pid &&
            [event[@"failed_stage"] isEqual:failure] &&
            ([event[@"stage"] isEqual:stage] || [event[@"msg"] isEqual:stage])) return event;
    }
    return nil;
}

static void boundedFailure()
{
    granted = true;
    handle_start_media("manual_start");
    video_subscribe(9, "stalled", 2);
    drain(timers);
    check(delays == std::vector<int64_t>({NSEC_PER_SEC, 2LL * NSEC_PER_SEC, 4LL * NSEC_PER_SEC}),
          "permanent failures back off between attempts");
    check(subscriptions[9] == 12 && g_video.count(9) == 1,
          "persistent rejection stops after four rounds and retains demand");
    repeatedJoined();
    [controllers.delegate onRecordPrivilegeChange:YES];
    video_subscribe(9, "stalled", 2);
    check(timers.empty() && subscriptions[9] == 12, "duplicate demand cannot restart exhausted retries");
    NSDictionary *rejection = eventFor(9, @"subscribe", @"video_subscribe_failed");
    check(rejection && [rejection[@"code"] intValue] == ZoomSDKError_WrongUsage &&
          [rejection[@"requested"] intValue] == 2 && [rejection[@"attempt"] intValue] == 4,
          "final camera error identifies the numeric subscribe result and requested tier");
    NSArray *failures = rejection[@"failures"];
    check(failures.count == 3 && [failures[0][@"resolution"] intValue] == 2 &&
          [failures[2][@"resolution"] intValue] == 0 &&
          [failures[0][@"code"] intValue] == ZoomSDKError_WrongUsage,
          "rejection retains the SDK result at each attempted resolution");
    camerasReady = true;
    video_subscribe(9, "stalled", 1);
    check(g_video.at(9).renderer && subscriptions[9] == 13,
          "a changed resolution can recover exhausted demand");
    createResult = ZoomSDKError_Uninit;
    video_subscribe(10, "create", 1);
    NSDictionary *creation = eventFor(10, @"create_renderer", @"video_subscribe_retry");
    check(creation && [creation[@"code"] intValue] == ZoomSDKError_Uninit,
          "creation failure preserves the distinct SDK result");
    controllerAvailable = false;
    video_subscribe(11, "controller", 1);
    NSDictionary *missing = eventFor(11, @"raw_data_controller_unavailable", @"video_subscribe_retry");
    check(missing && !missing[@"code"], "absent controller reports no fabricated SDK code");
    controllerAvailable = true;
    createResult = ZoomSDKError_Success;
    camerasReady = true;
    drain(timers);
    check(g_video.at(10).renderer && g_video.at(11).renderer, "both failure stages recover");
}

static void staleCallbacks()
{
    granted = true;
    handle_start_media("manual_start");
    video_subscribe(1, "live", 1);
    video_subscribe(2, "pending", 1);
    video_unsubscribe("pending");
    video_subscribe(2, "rebound", 1);
    video_subscribe(3, "rebound", 1);
    const unsigned reboundCalls = subscriptions[2];
    check(!timers.empty(), "failed binding has a pending retry to invalidate");
    dispatch_block_t retired = timers.front();
    timers.pop_front();
    retired();
    Block_release(retired);
    check(subscriptions[2] == reboundCalls, "retired source retry cannot recreate a removed binding");
    auto *oldRecord = [controllers.delegate retain];
    CVRenderer *oldRenderer = [g_video.at(1).delegate retain];
    handle_stop_media("fixture_stop");
    [oldRecord onRecordPrivilegeChange:YES];
    check(starts == 1, "an old grant cannot restart stopped capture");
    granted = false;
    handle_start_media("manual_start");
    granted = true;
    [oldRecord onRecordPrivilegeChange:YES];
    check(starts == 1, "prior generation grant cannot activate new capture");
    [controllers.delegate onRecordPrivilegeChange:YES];
    video_subscribe(1, "live", 1);
    const size_t oldTimers = timers.size();
    video_subscribe(2, "pending", 1);
    const auto afterStart = subscriptions;
    for (size_t i = 0; i < oldTimers; ++i) {
        dispatch_block_t retired = timers.front();
        timers.pop_front();
        retired();
        Block_release(retired);
    }
    check(subscriptions == afterStart, "stale work cannot subscribe a rebound or cancelled participant");
    camerasReady = true;
    drain(timers);
    check(subscriptions[2] == afterStart.at(2) + 1, "only the new capture retry attaches its camera");
    sendFrame(oldRenderer);
    [oldRenderer onRendererBeDestroyed];
    drain(mainQueue);
    check(g_video.at(1).renderer && g_video.at(1).targets.at("live").frame_count == 0,
          "old frame and destruction cannot modify the new camera");
    [oldRenderer release];
    [oldRecord release];

    // Replace this renderer while the limited-range frame is prepared outside
    // the lock. Its old pixels must not enter the replacement's SHM region.
    CVRenderer *during = [g_video.at(1).delegate retain];
    sendFrame(during, ^{
        video_unsubscribe("live");
        video_subscribe(1, "replacement", 1);
    });
    check(g_video.at(1).targets.at("replacement").frame_count == 0,
          "renderer is rechecked after unlocked frame normalization");
    sendFrame(g_video.at(1).delegate);
    check(g_video.at(1).targets.at("replacement").frame_count == 1, "fresh camera delivers its frame");
    [during release];
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        check(argc == 2, "specify the camera scenario");
        controllers = [[ScriptedControllers alloc] init];
        method_setImplementation(class_getClassMethod([ZoomSDK class], @selector(sharedSDK)),
                                 (IMP)scriptedSdk);
        events = tmpfile();
        check(events != nullptr, "open private IPC log");
        EngineIpc::init(fileno(events));
        EngineIpc::set_shm_prefix("fixture-" + std::to_string(getpid()));
        const std::string test = argv[1];
        if (test == "late-privilege") latePrivilege();
        else if (test == "bounded-failure") boundedFailure();
        else if (test == "stale-callbacks") staleCallbacks();
        else check(false, "unknown scenario");
        handle_stop_media("fixture");
        drain(timers);
        drain(mainQueue);
        fclose(events);
        [controllers release];
        std::cout << "PASS: " << test << '\n';
    }
}

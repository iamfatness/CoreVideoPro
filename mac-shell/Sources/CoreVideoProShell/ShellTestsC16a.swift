// Mac C16a (plan 2026-12-03-mac-c16a-lipsync-beds-audition): PR B, guest lip sync, and the audio beds and audition tests.
// Own file so parallel C16a branches do not collide line-for-line.

import Foundation

extension ShellTests {

    /// Appended to the main case list by runAndExit().
    @MainActor
    static var c16aCases: [(String, () -> Void)] {
        [
            ("c16a-bed/layer-kind", testSceneLayerKind),
            ("c16a-bed/bus-badge", testMediaBusBadge),
        ]
    }

    private static func testSceneLayerKind() {
        let assets = [bedAsset(), MediaAsset(id: "logo", name: "Logo", kind: "lower-third", relativePath: "lower-third/l.png",
                                             filePath: "/b/lower-third/l.png", naturalWidth: 0, naturalHeight: 0)]
        func kind(_ id: String?) -> SceneLayerKind {
            SceneLayerPresentation.kind(SceneLayer(id: "x", slotId: nil, mediaAssetId: id), assets: assets)
        }
        expectEqual(kind(nil), .source, "a slot or speaker layer")
        expectEqual(kind("logo"), .media(name: "Logo"), "a picture asset")
        expectEqual(kind("bed"), .audioBed(name: "Bed"), "an audio-only asset")
        expectEqual(kind("gone"), .missingMedia, "an asset no longer in the bin")
        expect(SceneLayerPresentation.drawsCanvasBox(.source) && SceneLayerPresentation.drawsCanvasBox(.media(name: "Logo")), "boxes")
        expect(!SceneLayerPresentation.drawsCanvasBox(.audioBed(name: "Bed")) && !SceneLayerPresentation.drawsCanvasBox(.missingMedia), "no box")
    }

    private static func testMediaBusBadge() {
        let on: [JSONObject] = [["mode": "fixed", "mediaAssetId": "bed"]]
        expectEqual(MediaBusBadge.badge(assetId: "bed", programRoutes: on, previewRoutes: on), "PGM", "Program wins")
        expectEqual(MediaBusBadge.badge(assetId: "bed", programRoutes: [], previewRoutes: on), "PVW", "cued")
        expectEqual(MediaBusBadge.badge(assetId: "bed", programRoutes: [], previewRoutes: []), nil, "neither")
    }

    /// Appended to the main case list by runAndExit().
    @MainActor
    static var c16aSyncCases: [(String, () -> Void)] {
        [
            ("c16a-sync/isolated-clamped-reset", testSyncIsolatedClampedReset),
            ("c16a-sync/program-mix-and-snapshot-repair", testSyncProgramMixAndRepair),
            ("c16a-sync/drag-coalesces-to-last", testSyncDragCoalesces),
            ("c16a-sync/two-nudges-before-ack", testSyncTwoNudgesBeforeAck),
            ("c16a-sync/new-core-clears-and-never-resends", testSyncNewCore),
            ("c16a-sync/only-live-zoom-guests", testSyncOnlyGuests),
            ("c16a-sync/wire-and-model-hooks", testSyncWireAndHooks),
            ("c16a-sync/popover-copy-and-slider-direction", testLipSyncCopy),
            ("c16a-sync/buttons-agree-with-slider", testLipSyncButtonsAgreeWithSlider),
            ("c16a-sync/stale-old-core-snapshot-ignored", testSyncStaleSnapshotAfterNewCore),
            ("c16a-sync/popover-closes-when-ineligible", testLipSyncPopoverClosesWhenIneligible),
            ("c16a-sync/popover-closes-on-model-changes", testLipSyncPopoverClosesOnModelChanges),
        ]
    }

    /// A controller over a fake send. The fake echoes the requested offset with
    /// a revision incremented per call; `holdFirst` suspends the first call
    /// until `release()`.
    @MainActor
    private final class SyncFixture {
        var sends: [(String, Int)] = []
        var selected: String? = "101"
        var perGuestIso = true
        var live = true
        var guests: Set<String> = ["101", "202"]
        var holdFirst = false
        var revision: Int64 = 0
        private var held: CheckedContinuation<Void, Never>?
        private(set) var heldWaiting = false
        lazy var controller = GuestAvSyncController(
            send: { [unowned self] id, ms in
                self.sends.append((id, ms))
                self.revision += 1
                let rev = self.revision
                if self.holdFirst {
                    self.holdFirst = false
                    self.heldWaiting = true
                    await withCheckedContinuation { self.held = $0 }
                }
                return GuestAvSyncAck(offsetMs: ms, revision: rev)
            },
            selectedId: { [unowned self] in self.selected },
            perGuestIso: { [unowned self] in self.perGuestIso },
            zoomLive: { [unowned self] in self.live },
            isZoomGuest: { [unowned self] in self.guests.contains($0) })

        func release() { heldWaiting = false; held?.resume(); held = nil }
        var wire: [String] { sends.map { "\($0.0):\($0.1)" } }
    }

    @MainActor
    private static func settle(_ f: SyncFixture, _ what: String) {
        spin(until: { f.controller.isIdle }, limit: 3)
        expect(f.controller.isIdle, "\(what): the controller went idle")
    }

    @MainActor
    private static func testSyncIsolatedClampedReset() {
        let f = SyncFixture(), c = f.controller
        c.nudge(-10); settle(f, "nudge")
        expectEqual(c.offsetMs, -10, "-10 applied")
        expect(c.label.contains("Video 10 ms"), "label names the video delay")
        f.selected = "202"
        expectEqual(c.offsetMs, 0, "another guest is untouched")
        c.set(250); settle(f, "clamp")
        expectEqual(c.offsetMs, 200, "clamped to +200")
        expect(c.label.contains("Audio +200 ms"), "label names the audio delay")
        f.selected = "101"
        expectEqual(c.offsetMs, -10, "101 kept its own trim")
        c.reset(); settle(f, "reset")
        expectEqual(c.offsetMs, 0, "reset")
        expectEqual(f.wire, ["101:-10", "202:200", "101:0"], "the wire")
    }

    @MainActor
    private static func testSyncProgramMixAndRepair() {
        let f = SyncFixture(), c = f.controller
        f.perGuestIso = false
        c.set(80); settle(f, "program mix")
        expectEqual(f.sends.count, 0, "program mix sends nothing")
        expect(c.explanation.contains("program mix"), "explains why")
        f.perGuestIso = true
        c.applySnapshot(revision: 1, settings: [("101", -70)])
        expectEqual(c.offsetMs, -70, "snapshot repairs")
        f.revision = 1                        // the next reply is revision 2
        c.nudge(10); settle(f, "nudge")
        expectEqual(c.offsetMs, -60, "nudge from the snapshot value")
        c.applySnapshot(revision: 1, settings: [("101", -70)])
        expectEqual(c.offsetMs, -60, "an older snapshot is ignored")
        c.applySnapshot(revision: 3, settings: [])
        expectEqual(c.offsetMs, 0, "a rejoin clears the trim")
        c.clearSession()
        expectEqual(c.offsetMs, 0, "clearSession")
        expectEqual(c.status, "", "status cleared")
    }

    @MainActor
    private static func testSyncDragCoalesces() {
        let f = SyncFixture(), c = f.controller
        f.holdFirst = true
        c.set(10)
        spin(until: { f.heldWaiting }, limit: 3)
        expect(f.heldWaiting, "the first request is in flight")
        c.set(20); c.set(30); c.set(40)
        expectEqual(c.targetMs, 40, "the slider shows the last value at once")
        f.release()
        settle(f, "drag")
        expectEqual(f.wire, ["101:10", "101:40"], "one request in flight; the guest ends on the last value")
        expectEqual(c.offsetMs, 40, "applied")
        // A burst that lands before the first request even starts collapses to one.
        let g = SyncFixture(), d = g.controller
        d.set(10); d.set(20); d.set(30)
        settle(g, "burst")
        expectEqual(g.wire, ["101:30"], "an unstarted burst sends only its last value")
    }

    @MainActor
    private static func testSyncTwoNudgesBeforeAck() {
        let f = SyncFixture(), c = f.controller
        f.holdFirst = true
        c.nudge(10)
        spin(until: { f.heldWaiting }, limit: 3)
        c.nudge(10)
        expectEqual(c.targetMs, 20, "the second nudge stacks on the pending target")
        f.release()
        settle(f, "nudges")
        expectEqual(f.wire, ["101:10", "101:20"], "both steps reach the core in order")
        expectEqual(c.offsetMs, 20, "applied")
    }

    @MainActor
    private static func testSyncNewCore() {
        let f = SyncFixture(), c = f.controller
        c.set(30); settle(f, "set")
        expectEqual(c.offsetMs, 30, "applied")
        let before = f.sends.count
        c.coreGenerationChanged()
        expectEqual(c.offsetMs, 0, "a new core clears the trim")
        expectEqual(f.sends.count, before, "and never re-sends it")
        c.applySnapshot(revision: 0, settings: [("101", 50)])
        expectEqual(c.offsetMs, 50, "the new core's revision 0 is adopted")
        // A held call that lands after the core changed is dropped.
        let g = SyncFixture(), d = g.controller
        g.holdFirst = true
        d.set(30)
        spin(until: { g.heldWaiting }, limit: 3)
        d.coreGenerationChanged()
        g.release()
        settle(g, "held")
        expectEqual(d.offsetMs, 0, "a late ack from the old core is ignored")
    }

    @MainActor
    private static func testSyncOnlyGuests() {
        for id in ["local-machine-audio", "media", "zoom-mix", "capture:cam", "303"] {
            let f = SyncFixture(), c = f.controller
            f.selected = id
            expect(!c.canAdjust, "\(id): cannot adjust")
            expectEqual(c.label, "Guest sync unavailable", "\(id): label")
            c.nudge(10); settle(f, id)
            expectEqual(f.sends.count, 0, "\(id): nothing sent")
        }
        let f = SyncFixture()
        f.live = false
        expectEqual(f.controller.explanation, "Join a Zoom meeting before adjusting a source.", "not in a meeting")
    }

    @MainActor
    private static func testSyncWireAndHooks() {
        let wire = CoreCommands.setZoomGuestAvSyncOffset(participantId: "101", offsetMs: 10)
        expectEqual(wire["type"] as? String, "set-zoom-guest-av-sync-offset", "type")
        let payload = wire["payload"] as? JSONObject
        expectEqual(payload?["participantId"] as? String, "101", "participantId")
        expectEqual(payload?["offsetMs"] as? Int, 10, "offsetMs")
        expect(!CoreCommands.payloadWrappedTypes.contains("set-zoom-guest-av-sync-offset"),
               "not in payloadWrappedTypes: the core's guard text is a bare-participant one")
        let ack = GuestAvSyncAck.decode(["setting": ["participantId": "101", "offsetMs": 10,
                                                      "revision": 3, "speakerEpoch": 1] as JSONObject])
        expectEqual(ack, GuestAvSyncAck(offsetMs: 10, revision: 3), "ack decode")

        let model = AppModel()
        var called = 0
        model.guestAvSyncSendForTesting = { _, ms in called += 1; return GuestAvSyncAck(offsetMs: ms, revision: 99) }
        model.meetingState = "in_meeting"
        model.zoomAudioSourceIds = ["101"]
        model.refreshStrips()
        model.selectAudioStrip("101")
        model.applySnapshotForTesting(["zoomGuestAvSyncRevision": 4,
                                       "zoomGuestAvSync": [["participantId": "101", "offsetMs": 30] as JSONObject]])
        expectEqual(model.guestAvSync.offsetMs, 30, "the snapshot feeds the controller")
        model.applyZoomForTesting(["meetingState": "ended"])
        expectEqual(model.guestAvSync.offsetMs, 0, "meeting end clears")
        model.meetingState = "in_meeting"
        model.zoomAudioSourceIds = ["101"]
        model.refreshStrips()
        model.selectAudioStrip("101")
        model.applySnapshotForTesting(["zoomGuestAvSyncRevision": 5,
                                       "zoomGuestAvSync": [["participantId": "101", "offsetMs": 30] as JSONObject]])
        expectEqual(model.guestAvSync.offsetMs, 30, "set again by a later snapshot")
        model.onConnected()
        expectEqual(model.guestAvSync.offsetMs, 0, "a new core clears")
        RunLoop.main.run(until: Date().addingTimeInterval(0.1))
        expectEqual(called, 0, "and nothing was sent")
    }

    @MainActor
    private static func testLipSyncCopy() {
        expectEqual(GuestLipSyncCopy.title(guestName: "Dana R."), "GUEST LIP SYNC · Dana R.", "title")
        expectEqual(GuestLipSyncCopy.sliderValue(targetMs: 40), -40, "audio later sits on the left")
        expectEqual(GuestLipSyncCopy.targetMs(sliderValue: -43), 40, "snaps to the 10 ms step")
        expectEqual(GuestLipSyncCopy.targetMs(sliderValue: 999), -200, "clamped")
        expectEqual(GuestLipSyncCopy.footnote, "Cleared when the guest rejoins.", "footnote")
    }

    @MainActor
    private static func testLipSyncButtonsAgreeWithSlider() {
        // Left button: the thumb goes left (audio later). Right: right (video later).
        let left = GuestLipSyncCopy.buttonDeltaMs(.left), right = GuestLipSyncCopy.buttonDeltaMs(.right)
        expect(GuestLipSyncCopy.sliderValue(targetMs: left) < 0, "the left button moves the thumb left")
        expect(GuestLipSyncCopy.sliderValue(targetMs: right) > 0, "the right button moves the thumb right")
        expectEqual(GuestLipSyncCopy.buttonAccessibilityLabel(.left), "Audio later 10 ms", "left label")
        expectEqual(GuestLipSyncCopy.buttonAccessibilityLabel(.right), "Video later 10 ms", "right label")
        let f = SyncFixture(), c = f.controller
        c.nudge(left); settle(f, "left")
        expectEqual(c.offsetMs, 10, "left delays the audio")
        expect(c.label.contains("Audio +10 ms"), "label agrees")
        c.nudge(right); c.nudge(right); settle(f, "right")
        expectEqual(c.offsetMs, -10, "right delays the video")
        expect(GuestLipSyncCopy.sliderValue(targetMs: c.targetMs) > 0, "and the thumb sits right of centre")
    }

    @MainActor
    private static func testSyncStaleSnapshotAfterNewCore() {
        let model = AppModel()
        var revision: Int64 = 0
        model.guestAvSyncSendForTesting = { _, ms in revision += 1; return GuestAvSyncAck(offsetMs: ms, revision: revision) }
        model.meetingState = "in_meeting"
        model.zoomAudioSourceIds = ["101"]
        model.refreshStrips()
        model.selectAudioStrip("101")
        let oldSeq = model.issueSnapshotRequest()      // a poll sent to the OLD core
        model.onConnected()                            // the core respawned
        model.applySnapshotForTesting(["zoomGuestAvSyncRevision": 9,
            "zoomGuestAvSync": [["participantId": "101", "offsetMs": 60] as JSONObject]], requestSeq: oldSeq)
        expectEqual(model.guestAvSync.offsetMs, 0, "the old core's late snapshot is ignored")
        let newSeq = model.issueSnapshotRequest()
        model.applySnapshotForTesting(["zoomGuestAvSyncRevision": 0,
            "zoomGuestAvSync": [["participantId": "101", "offsetMs": 20] as JSONObject]], requestSeq: newSeq)
        expectEqual(model.guestAvSync.offsetMs, 20, "the new core's revision 0 is adopted, not masked")
    }

    @MainActor
    private static func testLipSyncPopoverClosesWhenIneligible() {
        let model = AppModel()
        model.meetingState = "in_meeting"
        model.zoomAudioSourceIds = ["101"]
        model.refreshStrips()
        model.selectAudioStrip("101")
        model.guestLipSyncPopoverOpen = true
        model.setZoomAudioMode(.programMix)
        expect(!model.guestLipSyncPopoverOpen, "program mix closes the popover")
        model.setZoomAudioMode(.perGuestIso)
        expect(!model.guestLipSyncPopoverOpen, "and it does not reopen by itself")
        model.guestLipSyncPopoverOpen = true
        model.applyZoomForTesting(["meetingState": "ended"])
        expect(!model.guestLipSyncPopoverOpen, "the meeting ending closes it")
    }

    @MainActor
    private static func openedPopoverModel() -> AppModel {
        let model = AppModel()
        model.meetingState = "in_meeting"
        model.zoomAudioSourceIds = ["101"]
        model.refreshStrips()
        model.selectAudioStrip("101")
        model.guestLipSyncPopoverOpen = true
        expect(model.guestAvSync.canAdjust, "precondition: the guest is adjustable")
        return model
    }

    @MainActor
    private static func testLipSyncPopoverClosesOnModelChanges() {
        let a = openedPopoverModel()
        a.zoomAudioSourceIds = []
        expect(!a.guestLipSyncPopoverOpen, "the guest leaving the audio source set closes it")
        let b = openedPopoverModel()
        b.meetingState = "joining"
        expect(!b.guestLipSyncPopoverOpen, "a meeting state change that is not ended closes it")
        let c = openedPopoverModel()
        c.strips = []
        expect(!c.guestLipSyncPopoverOpen, "the selected strip disappearing closes it")
        // A bare AppModel's onConnected returns (no bridge to wait on).
        AppModel().onConnected()
    }
}

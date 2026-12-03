#!/usr/bin/env python3
"""fake-share-smoke: the fake engine's synthetic screen share reaches the core.

C03 Task 8. Starts the headless core with the fake Zoom engine sharing as
participant 101 (the first baseline participant; the fake's ids start at 101)
until 4 s after join, sends a spine sync with ONE screen-share subscription
for that participant, and asserts from snapshots:

  1. within 2 s the core's screenShare.liveFrameKey == "share:101";
  2. the sources[] node has a zoom-share row "share:101" sized 1728x1116;
  3. participant 101's CAMERA row keeps advancing framesIngested while the
     share is live (the share subscribe must not retire the camera target);
  4. after the stop the roster entry for 101 reports sharingScreen == false
     and screenShare.liveFrameKey is empty.

With --static the share is a STILL SLIDE (COREVIDEO_FAKE_SHARE_STATIC=1: one
frame, then nothing; stop at 6 s): step 1 must still hold 3 s after join, past
any frame-age window, with the zoom-share row's framesIngested still 1 — the
share is live because the ENGINE reports it active, not because pixels move.

With --switch the share moves from 101 to 102 at 2.5 s with NO stop in between
(stop at 5 s): within 1 s liveFrameKey must be "share:102" and the roster must
name 102 (not 101) as sharing.

With --frame-first every share start, restart and switch is FRAME BEFORE ROSTER
(COREVIDEO_FAKE_SHARE_ROSTER_DELAY_MS=400: the frame and its beacon go out, the
roster naming the sharer follows 400 ms later, the Mac engine's real order), and
the first share starts 1.5 s after join so it is exercised too. Combine it with
--static: the frame that beat the roster is the only one there will be.

With --restart the same sharer shares AGAIN 2 s after the stop (a new share
generation): within 1.5 s liveFrameKey must be the sharer's key again and, with
--static, still be 2 s later.

With --old-engine the fake omits share_generation (an older engine binary). The
roster-first modes (default, --static, --switch, --restart) must still pass.

Exit 0 on pass, 1 with the failed assertion named.

Usage:
  python3 scripts/qa/fake-share-smoke.py \
      --core native/build-metal/corevideo-native \
      --fake native/build-metal/corevideo-zoom-engine-fake
"""
import argparse, json, os, subprocess, sys, threading, time

SHARER = "101"


class Core:
    def __init__(self, path, env):
        self.proc = subprocess.Popen([path], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, text=True, bufsize=1,
                                     env={**os.environ, **env})
        self.responses, self.stderr = {}, []
        self.n = 1
        threading.Thread(target=self._out, daemon=True).start()
        threading.Thread(target=self._err, daemon=True).start()

    def _out(self):
        for line in self.proc.stdout:
            try:
                o = json.loads(line)
            except json.JSONDecodeError:
                continue
            if o.get("id"):
                self.responses[o["id"]] = o

    def _err(self):
        for line in self.proc.stderr:
            self.stderr.append(line.rstrip())

    def request(self, body, timeout=8.0):
        rid = f"share-{self.n}"
        self.n += 1
        self.proc.stdin.write(json.dumps(dict(body, id=rid), separators=(",", ":")) + "\n")
        self.proc.stdin.flush()
        deadline = time.time() + timeout
        while time.time() < deadline:
            if rid in self.responses:
                return self.responses.pop(rid)
            time.sleep(0.002)
        return None

    def sync(self, elapsed):
        r = self.request({"type": "media-core-sync", "elapsedMs": elapsed, "commands": []})
        return (r or {}).get("snapshot") or {}

    def spine(self, elapsed):
        payload = {"subscriptions": [{"participantId": SHARER, "kind": "screen-share",
                                      "purpose": "program", "priority": 5}],
                   "sourceParticipantIds": [SHARER], "summary": "fake-share-smoke"}
        return self.request({"type": "zoom-media-spine-sync", "elapsedMs": elapsed, "payload": payload})

    def kill(self):
        try:
            self.proc.kill()
        except Exception:
            pass


def find_participant(node, pid):
    """The roster entry for `pid` anywhere in a snapshot (userId or sdkUserId)."""
    if isinstance(node, dict):
        if "sharingScreen" in node and (node.get("userId") == pid or node.get("sdkUserId") == pid):
            return node
        for value in node.values():
            found = find_participant(value, pid)
            if found is not None:
                return found
    elif isinstance(node, list):
        for value in node:
            found = find_participant(value, pid)
            if found is not None:
                return found
    return None


def source_row(snap, source_id):
    for row in snap.get("sources") or []:
        if row.get("sourceId") == source_id:
            return row
    return None


def fail(core, message):
    print(f"FAIL: {message}")
    tail = [l for l in core.stderr if "share" in l.lower()][-10:]
    for line in tail:
        print(f"  core: {line}")
    core.kill()
    sys.exit(1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--fake", required=True)
    ap.add_argument("--static", action="store_true", help="the share is a still slide (one frame, then nothing)")
    ap.add_argument("--switch", action="store_true", help="the share moves from 101 to 102 at 2.5 s, no stop between")
    ap.add_argument("--frame-first", action="store_true",
                    help="every share start/restart/switch sends its frame 400 ms BEFORE the roster naming the sharer")
    ap.add_argument("--restart", action="store_true", help="the same sharer shares again 2 s after the stop")
    ap.add_argument("--old-engine", action="store_true",
                    help="the engine sends NO share_generation (an older engine); roster-first orders must still work")
    a = ap.parse_args()
    stop_ms = 6000 if a.static else 5000 if a.switch else 4000
    start_ms = 1500 if a.frame_first else 0
    switch_ms = 2500 + start_ms
    stop_ms += start_ms
    restart_ms = stop_ms + 2000
    env = {"COREVIDEO_ZOOM_ENGINE_PATH": os.path.abspath(a.fake),
           "COREVIDEO_FAKE_ENGINE_FPS": "30",
           "COREVIDEO_FAKE_ENGINE_PARTICIPANTS": "3",
           "COREVIDEO_FAKE_NO_CHURN": "1",
           "COREVIDEO_FAKE_SHARE_PARTICIPANT_ID": SHARER,
           "COREVIDEO_FAKE_SHARE_STOP_MS": str(stop_ms)}
    if a.static:
        env["COREVIDEO_FAKE_SHARE_STATIC"] = "1"
    if a.switch:
        env["COREVIDEO_FAKE_SHARE_SWITCH_MS"] = str(switch_ms)
        env["COREVIDEO_FAKE_SHARE_SWITCH_TO"] = "102"
    if a.frame_first:
        env["COREVIDEO_FAKE_SHARE_START_MS"] = str(start_ms)
        env["COREVIDEO_FAKE_SHARE_ROSTER_DELAY_MS"] = "400"
    if a.restart:
        env["COREVIDEO_FAKE_SHARE_RESTART_MS"] = str(restart_ms)
    if a.old_engine:
        if a.frame_first:
            ap.error("--old-engine cannot be combined with --frame-first: without a share generation a frame "
                     "that beats its roster is lost (the round-4 defect)")
        env["COREVIDEO_FAKE_SHARE_NO_GENERATION"] = "1"
        print("OLD ENGINE: no share_generation on the wire")
    print(f"fake engine fps pinned at {env['COREVIDEO_FAKE_ENGINE_FPS']}; sharer {SHARER}; "
          f"share starts at {start_ms} ms, stops at {stop_ms} ms{'; STATIC slide' if a.static else ''}"
          f"{f'; switch to 102 at {switch_ms} ms' if a.switch else ''}"
          f"{'; FRAME BEFORE ROSTER by 400 ms' if a.frame_first else ''}"
          f"{f'; restart at {restart_ms} ms' if a.restart else ''}")
    core = Core(a.core, env)
    t0 = time.time()

    def el():
        return int((time.time() - t0) * 1000) + 1000

    time.sleep(1.0)
    joined = core.request({"type": "zoom-join", "payload": {"meetingNumber": "1234567890",
                                                            "displayName": "share-smoke"}}, timeout=20)
    if joined is None:
        fail(core, "zoom-join timed out")
    joined_at = time.time()
    core.spine(el())

    # 1 + 2: the live share key and its bus row, within 2 s of the subscription.
    live_key, share_row, snap = "", None, {}
    deadline = time.time() + 2.0 + start_ms / 1000.0
    while time.time() < deadline:
        core.spine(el())
        snap = core.sync(el())
        live_key = (snap.get("screenShare") or {}).get("liveFrameKey", "")
        share_row = source_row(snap, "share:" + SHARER)
        if live_key == "share:" + SHARER and share_row and share_row.get("width") == 1728:
            break
        time.sleep(0.05)
    if live_key != "share:" + SHARER:
        fail(core, f"screenShare.liveFrameKey is {live_key!r} within 2 s of the share start, expected 'share:{SHARER}'")
    if not share_row or share_row.get("kind") != "zoom-share":
        fail(core, f"no zoom-share sources[] row for share:{SHARER}: {share_row}")
    if (share_row.get("width"), share_row.get("height")) != (1728, 1116):
        fail(core, f"zoom-share row is {share_row.get('width')}x{share_row.get('height')}, expected 1728x1116")
    print(f"PASS live share key {live_key}, zoom-share row 1728x1116")

    # 3: the sharer's camera keeps advancing while the share is live.
    camera = source_row(snap, SHARER)
    if not camera:
        fail(core, f"no camera sources[] row for participant {SHARER} while sharing")
    before = camera.get("framesIngested", 0)
    time.sleep(0.8)
    core.spine(el())
    snap = core.sync(el())
    camera = source_row(snap, SHARER)
    after = (camera or {}).get("framesIngested", 0)
    if after <= before:
        fail(core, f"camera {SHARER} framesIngested stalled at {before} -> {after} while sharing")
    print(f"PASS camera {SHARER} advanced {before} -> {after} while sharing")
    sharing = find_participant(snap, SHARER)
    if sharing is not None and sharing.get("sharingScreen") is not True:
        fail(core, f"roster says {SHARER} is not sharing while the share is live: {sharing}")

    if a.static:
        # A still slide: no new share frame since the first, still the live share.
        # (with --switch, checked just before the switch instead of at 3 s)
        static_check_s = (switch_ms / 1000.0 - 0.3) if a.switch else 3.0 + start_ms / 1000.0
        while time.time() - joined_at < static_check_s:
            core.spine(el())
            core.sync(el())
            time.sleep(0.1)
        snap = core.sync(el())
        live_key = (snap.get("screenShare") or {}).get("liveFrameKey", "")
        row = source_row(snap, "share:" + SHARER) or {}
        if live_key != "share:" + SHARER:
            fail(core, f"a static share stopped counting as live at {static_check_s:.1f} s: liveFrameKey={live_key!r}")
        if row.get("framesIngested") != 1:
            fail(core, f"static share delivered {row.get('framesIngested')} frames, expected exactly 1")
        print(f"PASS static slide still live at {static_check_s:.1f} s after ONE frame (framesIngested=1)")

    if a.switch:
        # The share moves 101 -> 102 with no stop between: 102 is live at once.
        while time.time() - joined_at < switch_ms / 1000.0:
            core.spine(el())
            core.sync(el())
            time.sleep(0.05)
        live_key, deadline = "", time.time() + 1.0
        while time.time() < deadline:
            core.spine(el())
            snap = core.sync(el())
            live_key = (snap.get("screenShare") or {}).get("liveFrameKey", "")
            if live_key == "share:102":
                break
            time.sleep(0.05)
        if live_key != "share:102":
            fail(core, f"after the sharer switch liveFrameKey is {live_key!r} within 1 s, expected 'share:102'")
        new_sharer, old_sharer = find_participant(snap, "102"), find_participant(snap, SHARER)
        if not new_sharer or new_sharer.get("sharingScreen") is not True or \
                (old_sharer and old_sharer.get("sharingScreen") is not False):
            fail(core, f"roster after the switch: 102={new_sharer} 101={old_sharer}")
        print("PASS sharer switch 101 -> 102: share:102 live, roster names 102")
        if a.static:
            # The new sharer's slide is static too: ONE frame, and it stays live.
            hold_until = time.time() + 1.2
            while time.time() < hold_until:
                core.spine(el())
                snap = core.sync(el())
                time.sleep(0.1)
            live_key = (snap.get("screenShare") or {}).get("liveFrameKey", "")
            row = source_row(snap, "share:102") or {}
            if live_key != "share:102" or row.get("framesIngested") != 1:
                fail(core, f"the switched static share is not live on its one frame: liveFrameKey={live_key!r} "
                           f"framesIngested={row.get('framesIngested')}")
            print("PASS switched static slide still live 1.2 s later on ONE frame")
        SHARER_AFTER = "102"
    else:
        SHARER_AFTER = SHARER

    # 4: after the share stops, the roster says so.
    while time.time() - joined_at < stop_ms / 1000.0 + 1.0:
        core.spine(el())
        core.sync(el())
        time.sleep(0.1)
    snap = core.sync(el())
    participant = find_participant(snap, SHARER_AFTER)
    if participant is None:
        spine = core.spine(el()) or {}
        participant = find_participant(spine, SHARER_AFTER)
    if participant is None:
        fail(core, f"no roster entry for {SHARER_AFTER} in the snapshot or spine response")
    if participant.get("sharingScreen") is not False:
        fail(core, f"roster entry for {SHARER_AFTER} has sharingScreen={participant.get('sharingScreen')!r} after the stop")
    if (snap.get("screenShare") or {}).get("liveFrameKey", ""):
        fail(core, f"liveFrameKey still {(snap.get('screenShare') or {}).get('liveFrameKey')!r} after the engine reported the share stopped")
    print(f"PASS roster reports {SHARER_AFTER} sharingScreen=false and no live share after the share stopped")

    if a.restart:
        # The same sharer shares again (a new share generation): live again, and
        # on a static slide it stays live on the one frame the restart delivered.
        key = "share:" + SHARER_AFTER
        while time.time() - joined_at < restart_ms / 1000.0:
            core.spine(el())
            core.sync(el())
            time.sleep(0.05)
        live_key, deadline = "", time.time() + 1.5
        while time.time() < deadline:
            core.spine(el())
            snap = core.sync(el())
            live_key = (snap.get("screenShare") or {}).get("liveFrameKey", "")
            if live_key == key:
                break
            time.sleep(0.05)
        if live_key != key:
            fail(core, f"after the restart liveFrameKey is {live_key!r} within 1.5 s, expected {key!r}")
        if a.static:
            hold_until = time.time() + 2.0
            while time.time() < hold_until:
                core.spine(el())
                snap = core.sync(el())
                time.sleep(0.1)
            live_key = (snap.get("screenShare") or {}).get("liveFrameKey", "")
            if live_key != key:
                fail(core, f"the restarted static share stopped being live: liveFrameKey={live_key!r}")
        print(f"PASS restart: {key} live again{' and still live 2 s later on one frame' if a.static else ''}")

    core.request({"type": "zoom-leave", "payload": {}}, timeout=5)
    core.kill()
    print("fake-share-smoke: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())

"""Exercise the Windows core's speaker controls with deterministic Zoom media."""
import argparse
from pathlib import Path
import runpy
import tempfile
import time

Core = runpy.run_path(str(Path(__file__).with_name("fake-share-smoke.py")))["Core"]


def exercise(core, speaker_file, program_folder):
    start = time.monotonic()
    subscriptions = [
        {"participantId": str(pid), "kind": "participant-video", "purpose": "program", "priority": 1}
        for pid in (101, 102)
    ]
    subscriptions.append({"participantId": "101", "kind": "screen-share", "purpose": "program", "priority": 5})
    base = {"sourceParticipantIds": ["101", "102"], "subscriptions": subscriptions}
    core.request({"type": "zoom-join", "payload": {"meetingNumber": "1234567890", "displayName": "director-probe"}})
    def poll(label, check, control=None):
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            elapsed = int((time.monotonic() - start) * 1000) + 1000
            payload = dict(base)
            if control:
                payload["speakerControl"] = control
            core.request({"type": "zoom-media-spine-sync", "elapsedMs": elapsed, "payload": payload})
            snap = core.sync(elapsed)
            if check(snap, snap.get("speakerControl", {})):
                print("PASS", label, flush=True)
                return snap
            time.sleep(0.05)
        raise RuntimeError(f"{label}: director={snap.get('speakerControl')}, meeting={snap.get('meetingState')}")
    speaker_file.write_text("101")
    snap = poll("initial automatic shot", lambda s, d: d.get("directedSpeaker") == "101" and s.get("rosterEpoch"))
    def sync(commands):
        elapsed = int((time.monotonic() - start) * 1000) + 1000
        return core.request({"type": "media-core-sync", "elapsedMs": elapsed, "commands": commands})

    if program_folder:
        program_folder.mkdir(parents=True, exist_ok=False)
        routes = [{"routeId": name, "mode": mode, "fitMode": "fit", "opacity": 1, "zIndex": index,
                   "workspaceAuthored": True, "audioRole": "mix",
                   "rect": {"x": index * 0.5, "y": 0, "width": 0.5, "height": 1}}
                  for index, (name, mode) in enumerate([("guest", "active-speaker"), ("slides", "screen-share")])]
        record_start = time.monotonic()
        sync([{"type": "load-scene-graph", "sceneId": "guest-and-slides", "routes": routes},
              {"type": "start-program-output", "destinations": ["recording"], "isoSourceIds": []},
              {"type": "set-recording-targets", "targetFolder": str(program_folder.resolve()),
               "filenamePrefix": "speaker-slides", "format": "mp4", "quality": "high", "isoSourceIds": []},
              {"type": "start-recording-session", "sessionId": "offline-zoom"}])
    epoch = snap["rosterEpoch"]
    serial = int(time.time() * 1000)
    def command(action, **fields):
        nonlocal serial
        serial += 1
        return dict(action=action, serial=serial, rosterEpoch=epoch,
                    expiresAtMs=int(time.time()*1000)+8000, **fields)
    timing = command("timing", sensitivityMs=250, holdMs=750)
    poll("director acknowledges timing", lambda s, d: d.get("serial") == timing["serial"] and
         d.get("sensitivityMs") == 250 and d.get("holdMs") == 750, timing)
    speaker_file.write_text("102")
    snap = poll("new speaker cuts after a fresh camera frame", lambda s, d: d.get("directedSpeaker") == "102")
    guest = next(p for p in snap["participants"] if str(p.get("userId",p.get("sdkUserId"))) == "101")
    hold = command("hold", participant=101, sourceGeneration=guest["sourceGeneration"])
    poll("manual hold takes guest 101 while 102 is speaking", lambda s, d: d.get("heldGuest") == "101"
         and d.get("directedSpeaker") == "101" and d.get("rawSpeaker") == "102", hold)
    def program_has_sources(snapshot, guest_id):
        rows = snapshot.get("programSourceAdmission", {}).get("sources", [])
        present = {row["sourceId"] for row in rows if row.get("actualFrameId") is not None}
        return {guest_id, "share:101"}.issubset(present)

    if program_folder:
        poll("Program admits held camera and static slides", lambda s, d: program_has_sources(s, "101"))
        time.sleep(2)
    resume = command("follow")
    poll("release returns to speaking guest 102", lambda s, d: d.get("serial") == resume["serial"]
         and not d.get("heldGuest") and d.get("directedSpeaker") == "102", resume)
    if program_folder:
        poll("Program admits the new speaker while retaining slides", lambda s, d: program_has_sources(s, "102"))
        time.sleep(2)
        snap = core.sync(int((time.monotonic() - start) * 1000) + 1000)
        admissions = [(row["sourceId"], row.get("actualFrameId")) for row in
                      snap.get("programSourceAdmission", {}).get("sources", [])]
        print("Program source admissions:", admissions, flush=True)
        host, follower = (dict(route) for route in routes)
        host.update(routeId="host", mode="fixed", participantId="101")
        follower.update(routeId="guest", mode="active-speaker")
        sync([{"type": "load-scene-graph", "sceneId": "host-and-speaker", "routes": [host, follower]}])
        exclude = command("exclude", participant=101, sourceGeneration=guest["sourceGeneration"])
        poll("presenter excluded from automatic shots", lambda s, d: d.get("serial") == exclude["serial"] and
             any(p.get("userId") == "101" and p.get("directorExcluded") for p in s["participants"]), exclude)
        speaker_file.write_text("101")

        def camera_ids(snapshot):
            return {row["sourceId"] for row in snapshot["programSourceAdmission"]["sources"]
                    if row.get("actualFrameId") is not None}

        snap = poll("host speaking, fixed host and different guest both on Program", lambda s, d:
                    d.get("rawSpeaker") == "101" and d.get("directedSpeaker") == "102" and camera_ids(s) == {"101", "102"})
        print(f"Host and guest sample at {time.monotonic() - record_start + 1:.2f}s", flush=True)
        time.sleep(2)
        other = next(p for p in snap["participants"] if p["userId"] == "102")
        exclude_other = command("exclude", participant=102, sourceGeneration=other["sourceGeneration"])
        poll("all candidates excluded, only fixed host on Program", lambda s, d:
             d.get("serial") == exclude_other["serial"] and not d.get("directedSpeaker") and camera_ids(s) == {"101"}, exclude_other)
        print(f"Empty guest box sample at {time.monotonic() - record_start + 1:.2f}s", flush=True)
        time.sleep(2)
        allow = command("include", participant=102, sourceGeneration=other["sourceGeneration"])
        poll("allowing the guest restores the second box while the host talks", lambda s, d:
             d.get("serial") == allow["serial"] and d.get("directedSpeaker") == "102" and camera_ids(s) == {"101", "102"}, allow)
        time.sleep(1)
        sync([{"type": "stop-recording-session", "sessionId": "offline-zoom"}])
        sync([{"type": "stop-encoder-session", "reason": "probe complete"}])
        if not any(file.stat().st_size > 0 for file in program_folder.rglob("*.mp4")):
            raise RuntimeError("Missing Program recording.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--core", required=True)
    parser.add_argument("--fake", required=True)
    parser.add_argument("--program-folder", type=Path, help="Record the speaker-and-slides scene in a new directory")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        speaker_file = Path(temp) / "speaker.txt"
        core = Core(args.core, {"COREVIDEO_ZOOM_ENGINE_PATH": str(Path(args.fake).resolve()),
                                "COREVIDEO_FAKE_ENGINE_FPS": "30",
                                "COREVIDEO_FAKE_ENGINE_PARTICIPANTS": "3",
                                "COREVIDEO_FAKE_NO_CHURN": "1",
                                "COREVIDEO_FAKE_SHARE_PARTICIPANT_ID": "101",
                                "COREVIDEO_FAKE_SHARE_STATIC": "1",
                                "COREVIDEO_FAKE_ACTIVE_SPEAKER_FILE": str(speaker_file)})
        try:
            exercise(core, speaker_file, args.program_folder)
        finally:
            core.kill()
            core.proc.wait(timeout=10)

#!/usr/bin/env python3
"""pack-motion-ab: render cost of pack motion (#1420) in the spec 6.6 worst case.

Side A is origin/main's core playing a pack at its v1 motion; side B is this
branch's core playing the same pack with its pack motion style (focus pull on
the lower third's name and the Q&A's question). Run each side with its own
core and its own packs folder; this script drives ONE run and writes a summary
that `--compare` judges.

Method (the one `media-take-ab.py` and `zoom-gap-hold-ab.py` use): the Release
media core driven headless over its stdin JSON-line protocol, the synthetic
Zoom engine via `COREVIDEO_ZOOM_ENGINE_PATH` (nothing swapped), a fresh
`COREVIDEO_APP_DATA_DIR` per run and `COREVIDEO_GRAPHICS_PACKS_DIR` pointing at
the side's own repo packs. No shell runs, so nothing touches
`%LOCALAPPDATA%\\CoreVideoPro`.

Workload (spec 6.6):
  * a full-frame Tiles wall of `--participants` fake Zoom participants
    (1080p60 each) on Program, with a Tile names plate bound to every member
    (one slot group, `tile-names` slot), entering and leaving together;
  * the pack's lower third and its Q&A question, both entering with the plates;
  * `--width`x`--height` at `--fps`, the 3-frame Program buffer
    (`COREVIDEO_PROGRAM_BUFFER_FRAMES=3`) and a Program recording at the same
    size and rate.
  `--cycles` show/hide cycles: Show all (one sync), hold `--hold-s`, Hide all,
  rest `--rest-s`.

Instrument: the core's own `realtimeEvidence.render` (render-thread CPU time
per slot: `workTotalNs / completedSlots` for the mean and the 1 us
`workDistribution` histogram, `COREVIDEO_QA_RENDER_WORK_DISTRIBUTION=1`, for
the quantiles), differenced from the snapshot after the recording starts to
the last one before it stops; `programBuffer` underruns / deadlineMisses /
gpuNotReady over the same window and over the whole process. GPU execution
time is NOT measured here (`gpuCompletionVerified: false`); see
docs/reference/backdrop-blur.md "Frame budget" for the isolated GPU bench.

Usage:
  python scripts/qa/pack-motion-ab.py --core <exe> --fake <fake exe> --packs <dir>
      --out <dir> --label b-1080-1 --side B [--width 3840 --height 2160 --fps 30]
  python scripts/qa/pack-motion-ab.py --compare <out dir>
"""
import argparse, glob, json, math, os, shutil, subprocess, sys, threading, time

TEXT = {
    "lower": "Avery Quinn",
    "question": "How much does the new pack motion cost the render thread at 4K?",
    "asker": "from Jordan, Leeds",
}


class Core:
    def __init__(self, path, env):
        self.proc = subprocess.Popen([path], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, text=True, bufsize=1,
                                     encoding="utf-8", errors="replace", env={**os.environ, **env})
        self.responses, self.stderr, self.n = {}, [], 1
        self.lock = threading.Lock()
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
            self.stderr.append((time.time(), line.rstrip()))

    def request(self, body, timeout=10.0):
        with self.lock:
            rid = "pm-%d" % self.n
            self.n += 1
            self.proc.stdin.write(json.dumps(dict(body, id=rid), separators=(",", ":")) + "\n")
            self.proc.stdin.flush()
        dl = time.time() + timeout
        while time.time() < dl:
            r = self.responses.pop(rid, None)
            if r is not None:
                return r
            time.sleep(0.001)
        return None


def template(packs, pack, name):
    path = os.path.join(packs, pack, "templates", name + ".json")
    with open(path, encoding="utf-8") as f:
        d = json.load(f)
    return d


def own_motion(tpl):
    """What the shell sends for a pack row with no Motion set (GraphicsBuilder.EffectiveMotion):
    the template's own in/out with `layers: own`. Identical on main and this branch."""
    a = tpl.get("animations") or {}
    out = {"layers": "own"}
    if "in" in a:
        out["in"] = a["in"]
    if "out" in a:
        out["out"] = a["out"]
    return out


def stats(first, last):
    ra, rb = first["render"], last["render"]
    slots = rb["completedSlots"] - ra["completedSlots"]
    mean_us = (rb["workTotalNs"] - ra["workTotalNs"]) / max(1, slots) / 1000
    da = {k: v for k, v in (first.get("dist") or {}).get("bins", [])}
    db = {k: v for k, v in (last.get("dist") or {}).get("bins", [])}
    cnt = {k: db.get(k, 0) - da.get(k, 0) for k in set(da) | set(db)}
    n = sum(cnt.values())

    def q(p):
        if n <= 0:
            return None
        tgt = math.ceil(p * n)
        acc = 0
        for k in sorted(cnt):
            acc += cnt[k]
            if acc >= tgt:
                return k + 1  # bucket upper edge, us (1 us buckets)
    pa, pb = first["pb"] or {}, last["pb"] or {}
    d = lambda key: (pb.get(key) or 0) - (pa.get(key) or 0)
    return {"slots": slots, "histSamples": n, "meanUs": round(mean_us, 1), "p50Us": q(.5), "p95Us": q(.95),
            "p99Us": q(.99), "renderDeadlineMissesWindow": rb["deadlineMisses"] - ra["deadlineMisses"],
            "renderDeadlineMissesProcess": rb["deadlineMisses"],
            "skippedSlotsWindow": rb["skippedSlots"] - ra["skippedSlots"],
            "underrunsWindow": d("underruns"), "underrunsProcess": pb.get("underruns"),
            "outputDeadlineMissesWindow": d("deadlineMisses"), "outputDeadlineMissesProcess": pb.get("deadlineMisses"),
            "gpuNotReadyWindow": d("gpuNotReady"), "gpuNotReadyProcess": pb.get("gpuNotReady"),
            "overflowsWindow": d("overflows"), "outputSequenceGapsWindow": d("outputSequenceGaps"),
            "maxPreparationMs": pb.get("maxPreparationMs"), "activeFrames": pb.get("activeFrames"),
            "requestedFrames": pb.get("requestedFrames")}


def ffprobe_frames(path):
    exe = shutil.which("ffprobe") or os.path.join(os.environ.get("COREVIDEO_FFMPEG_BIN_DIR", ""), "ffprobe.exe")
    if not exe or not os.path.isfile(exe):
        return {"error": "ffprobe not found"}
    p = subprocess.run([exe, "-v", "error", "-select_streams", "v:0", "-show_entries",
                        "stream=width,height,r_frame_rate:packet=pts_time", "-of", "json", path],
                       capture_output=True, text=True)
    if p.returncode != 0:
        return {"error": p.stderr[-400:]}
    j = json.loads(p.stdout)
    st = (j.get("streams") or [{}])[0]
    pts = sorted(float(x["pts_time"]) for x in j.get("packets", []) if "pts_time" in x)
    steps = [round(b - a, 6) for a, b in zip(pts, pts[1:])]
    uniq = sorted(set(steps))
    return {"width": st.get("width"), "height": st.get("height"), "rate": st.get("r_frame_rate"),
            "packets": len(pts), "durationS": round(pts[-1] - pts[0], 3) if pts else 0,
            "distinctSteps": uniq[:8], "distinctStepCount": len(uniq)}


def run(a):
    for name in ("core", "fake"):
        v = os.path.abspath(getattr(a, name))
        if not os.path.isfile(v):
            raise SystemExit("FAIL: --%s not found: %s" % (name, v))
        setattr(a, name, v)
    a.packs = os.path.abspath(a.packs)
    os.makedirs(a.out, exist_ok=True)
    appdata = os.path.join(os.path.abspath(a.out), "appdata-" + a.label)
    shutil.rmtree(appdata, ignore_errors=True)
    os.makedirs(appdata)
    lt = template(a.packs, a.pack, "lower-third")
    qa = template(a.packs, a.pack, "qa-question")
    tn = template(a.packs, a.pack, "tile-name")
    tnc = template(a.packs, a.pack, "tile-name-compact")
    n = a.participants
    env = {"COREVIDEO_ZOOM_ENGINE_PATH": a.fake, "COREVIDEO_FAKE_ENGINE_PARTICIPANTS": str(n),
           "COREVIDEO_FAKE_ENGINE_RES": "2", "COREVIDEO_FAKE_ENGINE_FPS": "60", "COREVIDEO_FAKE_NO_CHURN": "1",
           "COREVIDEO_FAKE_ENGINE_AUTOSUBSCRIBE": "0", "COREVIDEO_QA_RENDER_WORK_DISTRIBUTION": "1",
           "COREVIDEO_PROGRAM_BUFFER_FRAMES": "3", "COREVIDEO_APP_DATA_DIR": appdata,
           "COREVIDEO_GRAPHICS_PACKS_DIR": a.packs}
    if a.counter:
        # The QA pixel counter (top and bottom rows of Program) so recording-pixel-verdict.py can judge every
        # recorded frame. Both sides carry it, so it costs A and B the same.
        env["COREVIDEO_QA_PROGRAM_COUNTER"] = "1"
    core = Core(a.core, env)
    time.sleep(1.5)
    t0 = time.time()
    el = lambda: int((time.time() - t0) * 1000) + 1000
    log = open(os.path.join(a.out, a.label + ".jsonl"), "w")
    ids = [str(101 + i) for i in range(n)]

    def spine():
        payload = {"subscriptions": [{"participantId": p, "kind": "participant-video", "purpose": "program",
                                      "priority": i} for i, p in enumerate(ids)],
                   "sourceParticipantIds": ids, "summary": "pack-motion-ab"}
        return core.request({"type": "zoom-media-spine-sync", "elapsedMs": el(), "payload": payload})

    def sync(cmds, phase, keep=True):
        r = core.request({"type": "media-core-sync", "elapsedMs": el(), "commands": cmds})
        if r is None:
            print("[%s] %s: TIMEOUT" % (a.label, phase), flush=True)
            return {}
        s = r.get("snapshot") or {}
        if keep:
            g = s.get("graphics") or {}
            pb = s.get("programBuffer") or {}
            rr = (s.get("realtimeEvidence") or {}).get("render") or {}
            pf = s.get("programFrame") or {}
            vis = {}
            for i in g.get("instances") or []:
                vis[i.get("visibility")] = vis.get(i.get("visibility"), 0) + 1
            log.write(json.dumps({"t": round(time.time() - t0, 4), "phase": phase, "vis": vis,
                                  "warnings": pf.get("warnings"), "w": pf.get("width"), "h": pf.get("height"),
                                  "pb": {k: pb.get(k) for k in ("status", "activeFrames", "produced", "delivered",
                                         "underruns", "deadlineMisses", "gpuNotReady", "overflows",
                                         "outputSequenceGaps")},
                                  "render": {k: rr.get(k) for k in ("completedSlots", "skippedSlots",
                                             "deadlineMisses", "workTotalNs", "workMaximumNs")}}) + "\n")
        return s

    def gresult(s, rid):
        for op in ((s.get("graphics") or {}).get("operations") or []):
            if op.get("requestId") == rid:
                return op
        return None

    sync([{"type": "set-output-profile", "width": a.width, "height": a.height, "fps": a.fps,
           "resolution": "%dx%d" % (a.width, a.height)}], "profile")
    j = core.request({"type": "zoom-join", "payload": {"meetingNumber": "1234567890",
                                                       "displayName": "pack-motion-ab"}}, timeout=25)
    print("[%s] join: %s" % (a.label, "ok" if j else "TIMEOUT"), flush=True)
    time.sleep(3.0)
    spine()
    wall = {"sceneId": "wall16", "routes": [], "tiles": {"layerId": "tiles:wall16",
            "members": ["zoom:%s" % m for m in ids], "style": {"backgroundColor": "#101820"}}}
    other = {"sceneId": "wall16-b", "routes": [], "tiles": {"layerId": "tiles:wall16-b",
             "members": ["zoom:%s" % m for m in ids[:4]], "style": {"backgroundColor": "#101820"}}}
    s = sync([dict(wall, type="load-scene-graph"), dict(other, type="set-preview-scene")], "configure")
    # Wait for the epoch, the pack's templates and a bound identity for every member.
    want = {(lt["templateId"], lt["templateVersion"]), (qa["templateId"], qa["templateVersion"]),
            (tn["templateId"], tn["templateVersion"]), (tnc["templateId"], tnc["templateVersion"])}
    epoch, sources = None, []
    deadline = time.time() + 40
    while time.time() < deadline:
        spine()
        s = sync([], "wait-ready", keep=False)
        g = s.get("graphics") or {}
        epoch = g.get("coreEpoch")
        have = {(t.get("templateId"), t.get("templateVersion")) for t in (g.get("templates") or [])}
        sources = [r for r in (g.get("sources") or []) if (r.get("identity") or {}).get("sourceId", "").startswith("zoom:")]
        if epoch and want <= have and len(sources) >= n:
            break
        time.sleep(0.1)
    else:
        raise SystemExit("FAIL (harness): not ready: epoch=%s templates missing=%s sources=%d"
                         % (epoch, sorted(want - have), len(sources)))
    print("[%s] epoch %s, %d sources, templates %s" % (a.label, epoch, len(sources), sorted(want)), flush=True)

    req = [0]

    def g(kind, body):
        req[0] += 1
        rid = "r%d" % req[0]
        full = dict(body, schemaVersion=1, clientId="pack-motion-ab", requestId=rid, coreEpoch=epoch)
        return {"type": kind, "graphics": full}, rid

    style = {"motionStyle": a.pack} if a.side == "B" else {}
    creates = []
    c, _ = g("graphics-instance-create", dict({"instanceId": "pm-lower", "templateId": lt["templateId"],
             "templateVersion": lt["templateVersion"], "scope": "global", "sceneId": "",
             "fields": {"name": TEXT["lower"]}, "animations": own_motion(lt),
             "placement": lt.get("defaultPlacement")}, **style))
    creates.append(c)
    c, _ = g("graphics-instance-create", dict({"instanceId": "pm-qa", "templateId": qa["templateId"],
             "templateVersion": qa["templateVersion"], "scope": "global", "sceneId": "",
             "fields": {"label": "Your questions", "name": TEXT["question"], "title": TEXT["asker"]},
             "animations": own_motion(qa), "placement": qa.get("defaultPlacement")}, **style))
    creates.append(c)
    for i, src in enumerate(sorted(sources, key=lambda r: r["identity"]["sourceId"])[:n]):
        c, _ = g("graphics-instance-create", dict({"instanceId": "pm-tn-%d" % i, "templateId": tn["templateId"],
                 "templateVersion": tn["templateVersion"], "scope": "global", "sceneId": "",
                 "fields": {"name": src.get("displayName") or ("Guest %d" % (i + 1)), "title": ""},
                 "animations": own_motion(tn), "placement": tn.get("defaultPlacement"),
                 "binding": src["identity"], "slot": "tile-names", "stack": False, "slotGroup": "pm-names",
                 "tile": {"compactTemplateId": tnc["templateId"],
                          "compactTemplateVersion": tnc["templateVersion"]}}, **style))
        creates.append(c)
    for c in creates:  # one per sync, as the shell sends them
        r = sync([c], "create")
        if r.get("commandProtocolFailures"):
            print("[%s] commandProtocolFailures: %s" % (a.label, r.get("commandProtocolFailures")), flush=True)
    # Every create must be accepted (operations are published on a later snapshot).
    deadline = time.time() + 20
    while time.time() < deadline:
        spine()
        s = sync([], "created", keep=False)
        ops = {o.get("requestId"): o for o in ((s.get("graphics") or {}).get("operations") or [])
               if o.get("clientId") == "pack-motion-ab"}
        inst = [i for i in (s.get("graphics") or {}).get("instances") or [] if i.get("instanceId", "").startswith("pm-")]
        refused = [o for o in ops.values() if o.get("accepted") is False]
        if refused:
            raise SystemExit("FAIL (harness): create refused: %s" % json.dumps(refused)[:1500])
        if len(inst) == n + 2 and not any(i.get("motionStylePending") for i in inst):
            break
        time.sleep(0.1)
    else:
        raise SystemExit("FAIL (harness): %d of %d instances created; operations %s" % (
            len(inst), n + 2, json.dumps(list(ops.values()))[:1500]))
    styles = sorted({str(i.get("motionStyle")) for i in inst})
    print("[%s] %d instances ready; motionStyle %s; lower animations %s" % (
        a.label, len(inst), styles,
        json.dumps(next(i for i in inst if i["instanceId"] == "pm-lower").get("animations"))), flush=True)
    for _ in range(40):
        spine()
        sync([], "steady")
        time.sleep(0.05)

    cycles, warnings_seen = [], {}

    def current():
        s = sync([], "poll")
        inst = {i["instanceId"]: i for i in (s.get("graphics") or {}).get("instances") or []
                if i.get("instanceId", "").startswith("pm-")}
        for w in ((s.get("programFrame") or {}).get("warnings") or []):
            warnings_seen[w] = warnings_seen.get(w, 0) + 1
        return s, inst

    def trigger(action, inst, tag):
        cmds, rids = [], []
        for iid in ("pm-lower", "pm-qa"):
            c, rid = g("graphics-instance-trigger", {"instanceId": iid, "expectedRevision": inst[iid]["revision"],
                                                     "action": action})
            cmds.append(c); rids.append(rid)
        c, rid = g("graphics-group-trigger", {"slotGroup": "pm-names", "action": action})
        cmds.append(c); rids.append(rid)
        sync(cmds, "%s:%s" % (action, tag))
        return rids

    def wait_phase(started, seconds, done):
        reached, n_poll, s = None, 0, {}
        while time.time() < started + seconds:
            if n_poll % 8 == 0:
                spine()
            s, inst = current()
            n_poll += 1
            if reached is None and done(inst):
                reached = time.time() - started
            time.sleep(0.02)
        return reached, s

    def cycle(tag):
        _, inst = current()
        ts = time.time()
        rids = trigger("show", inst, tag)
        on_air_at, _ = wait_phase(ts, a.hold_s, lambda inst: all(i.get("visibility") == "on-air" for i in inst.values()))
        _, inst = current()
        plates = sum(1 for i in inst.values() if (i.get("tile") or {}).get("state") == "shown" and (i.get("tile") or {}).get("drawn"))
        th = time.time()
        rids += trigger("hide", inst, tag)
        hidden_at, s = wait_phase(th, a.rest_s, lambda inst: all(i.get("visibility") == "hidden" for i in inst.values()))
        ops = {o.get("requestId"): o for o in ((s.get("graphics") or {}).get("operations") or [])
               if o.get("clientId") == "pack-motion-ab"}
        bad = [ops[r] for r in rids if r in ops and ops[r].get("accepted") is False]
        missing = [r for r in rids if r not in ops]
        row = {"cycle": tag, "onAirS": on_air_at and round(on_air_at, 3), "hiddenS": hidden_at and round(hidden_at, 3),
               "platesDrawn": plates, "refused": bad, "unanswered": missing}
        print("[%s] cycle %s: all on air after %s s (%d plates drawn), all hidden after %s s%s%s" % (
            a.label, tag, row["onAirS"], plates, row["hiddenS"], (" REFUSED %s" % json.dumps(bad)[:300]) if bad else "",
            (" UNANSWERED %s" % missing) if missing else ""), flush=True)
        return row

    # One warm-up cycle before the recording: first-show preparation (atlas, styled definitions) is not measured.
    warmup = cycle("warmup")

    rec_dir = os.path.join(os.path.abspath(a.out), "rec-" + a.label)
    shutil.rmtree(rec_dir, ignore_errors=True)
    os.makedirs(rec_dir)
    profile = {"width": a.width, "height": a.height, "fps": a.fps}
    sync([{"type": "start-program-output", "destinations": ["recording"], "isoSourceIds": [], "isoParticipantIds": [],
           "streamOutputProfile": profile, "recordingOutputProfile": profile},
          {"type": "set-recording-targets", "targetFolder": rec_dir, "filenamePrefix": a.label, "format": "mp4",
           "quality": "high", "isoSourceIds": [], "isoParticipantIds": []},
          {"type": "start-recording-session", "sessionId": a.label}], "record-start")
    for _ in range(30):
        sync([], "recording")
        time.sleep(0.05)

    def evidence(s):
        rr = (s.get("realtimeEvidence") or {}).get("render") or {}
        return {"pb": s.get("programBuffer"), "render": {k: v for k, v in rr.items() if k != "workDistribution"},
                "dist": rr.get("workDistribution"), "programFrame": {k: (s.get("programFrame") or {}).get(k)
                                                                    for k in ("width", "height", "health", "warnings")}}

    first = sync([], "baseline")
    for k in range(a.cycles):
        cycles.append(cycle(str(k + 1)))
    last = sync([], "final")
    sync([{"type": "stop-recording-session", "reason": "qa done"}], "record-stop")
    time.sleep(1.5)
    sync([{"type": "stop-encoder-session", "reason": "qa done"}], "encoder-stop")
    time.sleep(2.0)
    final = sync([], "after-stop")
    log.close()
    core.request({"type": "zoom-leave", "payload": {}}, timeout=5)
    time.sleep(0.5)
    core.proc.kill()
    with open(os.path.join(a.out, a.label + ".stderr.log"), "w", encoding="utf-8") as f:
        for t, line in core.stderr:
            f.write("%9.4f %s\n" % (t - t0, line))
    prog = sorted(glob.glob(os.path.join(rec_dir, "*", "Program.mp4")))
    summary = {"label": a.label, "side": a.side, "pack": a.pack, "core": a.core, "packs": a.packs,
               "participants": n, "width": a.width, "height": a.height, "fps": a.fps, "cycles": cycles, "warmup": warmup,
               "templates": sorted("%s@%s" % w for w in want), "motionStyles": styles,
               "first": evidence(first), "last": evidence(last), "programWarningsSeen": warnings_seen,
               "recording": (final.get("recording") or {}), "program": prog[-1] if prog else None,
               "programProbe": ffprobe_frames(prog[-1]) if prog else None}
    summary["stats"] = stats(summary["first"], summary["last"])
    with open(os.path.join(a.out, a.label + ".summary.json"), "w") as f:
        json.dump(summary, f, indent=1)
    st = summary["stats"]
    print("[%s] mean %.1f us p95 %s us p99 %s us over %d slots | window underruns %s outputDeadlineMisses %s "
          "gpuNotReady %s | process underruns %s outputDeadlineMisses %s renderDeadlineMisses %s | rec %s"
          % (a.label, st["meanUs"], st["p95Us"], st["p99Us"], st["slots"], st["underrunsWindow"],
             st["outputDeadlineMissesWindow"], st["gpuNotReadyWindow"], st["underrunsProcess"],
             st["outputDeadlineMissesProcess"], st["renderDeadlineMissesProcess"],
             json.dumps(summary["programProbe"])), flush=True)


def compare(out):
    rows = {}
    for path in sorted(glob.glob(os.path.join(out, "*.summary.json"))):
        s = json.load(open(path))
        rows[s["label"]] = s
    groups = {}
    for label, s in rows.items():
        groups.setdefault(("%dx%d@%d" % (s["width"], s["height"], s["fps"]), s["side"]), []).append(s)
    verdict = True
    for res in sorted({k[0] for k in groups}):
        A, B = groups.get((res, "A"), []), groups.get((res, "B"), [])
        def agg(runs):
            slots = sum(r["stats"]["slots"] for r in runs)
            mean = sum(r["stats"]["meanUs"] * r["stats"]["slots"] for r in runs) / max(1, slots)
            return {"n": len(runs), "slots": slots, "meanUs": round(mean, 1),
                    "p95Us": [r["stats"]["p95Us"] for r in runs], "p95Median": sorted(r["stats"]["p95Us"] for r in runs)[len(runs) // 2] if runs else None,
                    "underruns": sum(r["stats"]["underrunsWindow"] or 0 for r in runs),
                    "outputDeadlineMisses": sum(r["stats"]["outputDeadlineMissesWindow"] or 0 for r in runs),
                    "underrunsProcess": sum(r["stats"]["underrunsProcess"] or 0 for r in runs),
                    "outputDeadlineMissesProcess": sum(r["stats"]["outputDeadlineMissesProcess"] or 0 for r in runs)}
        a, b = agg(A), agg(B)
        print("%s A %s" % (res, json.dumps(a)))
        print("%s B %s" % (res, json.dumps(b)))
        if A and B:
            dm = b["meanUs"] / a["meanUs"] * 100 - 100
            dp = b["p95Median"] / a["p95Median"] * 100 - 100
            ok = dm <= 10 and dp <= 10 and b["underruns"] == 0 and b["outputDeadlineMisses"] == 0 \
                and b["underrunsProcess"] == 0 and b["outputDeadlineMissesProcess"] == 0
            verdict &= ok
            print("%s B vs A: mean %+.1f %%, p95 (median of runs) %+.1f %% -> %s" % (res, dm, dp, "PASS" if ok else "FAIL"))
    print("VERDICT:", "PASS" if verdict else "FAIL")
    return 0 if verdict else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--compare", default=None, help="judge every <label>.summary.json in this folder")
    ap.add_argument("--core"); ap.add_argument("--fake"); ap.add_argument("--packs")
    ap.add_argument("--out"); ap.add_argument("--label"); ap.add_argument("--side", choices=("A", "B"))
    ap.add_argument("--pack", default="studio-hour")
    ap.add_argument("--participants", type=int, default=16)
    ap.add_argument("--width", type=int, default=1920); ap.add_argument("--height", type=int, default=1080)
    ap.add_argument("--fps", type=int, default=60)
    ap.add_argument("--cycles", type=int, default=20)
    ap.add_argument("--counter", type=int, default=1, help="paint the QA Program counter (default 1)")
    ap.add_argument("--hold-s", type=float, default=2.5); ap.add_argument("--rest-s", type=float, default=2.0)
    a = ap.parse_args()
    if a.compare:
        sys.exit(compare(a.compare))
    for k in ("core", "fake", "packs", "out", "label", "side"):
        if not getattr(a, k):
            raise SystemExit("--%s is required" % k)
    run(a)


if __name__ == "__main__":
    main()

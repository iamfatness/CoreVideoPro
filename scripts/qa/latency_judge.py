"""Glass-to-glass latency judge (#1572, docs/reference/latency-measurement.md).

Pure functions, no processes: the harness (latency-harness.py) records what it
saw and when; this module joins those observations with the core's delivery
trace and reports p50/p95/max per path.

One clock domain. Every time here is QueryPerformanceCounter on this PC,
converted to nanoseconds with the trace header's frequency:
  - the trace's Program events are raw QPC ticks;
  - the engine's capture stamps, the trace's source observations and the vcam
    sidecar are MSVC std::chrono::steady_clock, which is QPC scaled to 100 ns;
  - the harness stamps its own observations with QueryPerformanceCounter.

Identity, not timing guesses: each Program frame carries the QA counter
(COREVIDEO_QA_PROGRAM_COUNTER=1, the Program frame number), decoded from the
pixels where they are observed, and joined to the trace by that number.
"""
import importlib.util
import json
import math
import pathlib
import re
import struct

HERE = pathlib.Path(__file__).resolve().parent


def _load(name, file):
    spec = importlib.util.spec_from_file_location(name, HERE / file)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


_recording = _load("recording_pixel_verdict", "recording-pixel-verdict.py")
_trace = _load("delivery_trace", "delivery-trace.py")
decode_rows = _recording.decode_rows

# The counter is painted in the top and bottom 32 rows of a 1080-line Program.
COUNTER_BAND_ROWS = 32
PROGRAM_SUBMITTED, PROGRAM_DELIVERED, SOURCE_REQUESTED = 3, 5, 7
MINIMUM_SAMPLES = 20


def counter_rows(height):
    """(top row, bottom row) to sample for the counter in a picture `height` lines tall
    (the middle of each 32-row band, scaled when the picture is smaller than Program)."""
    if height < 64:
        raise ValueError("picture too small to carry the counter")
    middle = max(0, int(COUNTER_BAND_ROWS / 2 * height / 1080))
    return middle, height - 1 - middle


def decode_luma(y_plane, width, height, stride=None):
    """Program identity from a Y plane (bytes-like, `stride` bytes per row), or None."""
    stride = stride or width
    top, bottom = counter_rows(height)
    rows = bytes(y_plane[top * stride: top * stride + width]) + bytes(y_plane[bottom * stride: bottom * stride + width])
    return decode_rows(rows, width)


def percentiles(values):
    """p50 / p95 / max / min / count of a list of milliseconds (nearest-rank)."""
    ordered = sorted(values)
    if not ordered:
        return {"count": 0, "p50": None, "p95": None, "max": None, "min": None}

    def rank(p):
        return ordered[min(len(ordered) - 1, max(0, math.ceil(p * len(ordered)) - 1))]

    return {"count": len(ordered), "p50": round(rank(0.50), 2), "p95": round(rank(0.95), 2),
            "max": round(ordered[-1], 2), "min": round(ordered[0], 2)}


class Clock:
    """QPC ticks and steady-clock 100 ns stamps to nanoseconds on one axis."""

    def __init__(self, frequency):
        if frequency <= 0:
            raise ValueError("invalid QPC frequency")
        self.frequency = frequency

    def qpc_ns(self, ticks):
        return ticks * 1_000_000_000 / self.frequency

    @staticmethod
    def steady_ns(value_100ns):
        return value_100ns * 100


def read_trace(path):
    """The finalized delivery trace: Program submit/deliver times by Program number,
    and every source request (Program number, source tag, frame id, observation).
    Refuses an unfinalized, truncated or lossy capture."""
    path = pathlib.Path(path)
    with path.open("rb") as source:
        raw = source.read(_trace.HEADER.size)
        if len(raw) != _trace.HEADER.size:
            raise ValueError("delivery trace: partial header")
        magic, version, size, frequency, epoch, count, lost, failures, complete, started, ended = _trace.HEADER.unpack(raw)
        event = _trace.EVENT if (magic, version) == (b"CVTRACE1", 1) else _trace.EVENT_V2 if (magic, version) == (b"CVTRACE2", 2) else None
        if event is None or size != event.size:
            raise ValueError("delivery trace: unknown format")
        if complete != 1 or frequency <= 0:
            raise ValueError("delivery trace: not finalized (the core did not stop cleanly)")
        if path.stat().st_size != _trace.HEADER.size + count * event.size:
            raise ValueError("delivery trace: partial or trailing capture")
        submitted, delivered, requests, epochs = {}, {}, [], set()
        for _ in range(count):
            values = event.unpack(source.read(event.size))
            _session, tag, source_epoch, program, frame, timestamp, observed, _layout, stage, _reason = values[:10]
            if stage == PROGRAM_SUBMITTED:
                epochs.add(source_epoch)
                submitted[program] = timestamp
            elif stage == PROGRAM_DELIVERED:
                delivered[program] = timestamp
            elif stage == SOURCE_REQUESTED and observed > 0:
                requests.append((program, tag, frame, observed))
    return {"frequency": frequency, "lost": lost, "failures": failures, "started": started, "ended": ended,
            "programBufferEpochs": len(epochs), "submitted": submitted, "delivered": delivered, "requests": requests}


def first_draws(requests):
    """For each source picture (tag, frame id): the first Program number that drew it and its observation."""
    first = {}
    for program, tag, frame, observed in requests:
        key = (tag, frame)
        if key not in first or program < first[key][0]:
            first[key] = (program, observed)
    return first


def judge(trace, samples, scope, poll_gaps=()):
    """Report every measured path. `samples` are the harness records (dicts, kind vcam / arrival);
    `poll_gaps` the harness's poll intervals in ms (its time resolution)."""
    clock = Clock(trace["frequency"])
    errors = []
    if trace["lost"] or trace["failures"]:
        errors.append(f"delivery trace lost {trace['lost']} events ({trace['failures']} export failures)")
    if trace["programBufferEpochs"] > 1:
        errors.append("the Program buffer was recreated during the run; Program numbers are ambiguous")
    submitted, delivered = trace["submitted"], trace["delivered"]

    vcam = [s for s in samples if s["kind"] == "vcam"]
    arrivals = [s for s in samples if s["kind"] == "arrival"]

    # 1. Program -> virtual camera: composed (Program submitted) -> visible in the vcam mapping.
    program_to_vcam, buffer_hold, publish, seen = [], [], [], set()
    vcam_visible = {}
    undecoded = mismatched = unmatched = 0
    for row in vcam:
        identity = row.get("identity")
        if identity is None:
            undecoded += 1
            continue
        if row.get("sidecarSequence") is not None and row["sidecarSequence"] != identity:
            mismatched += 1
        if identity in seen:
            continue
        seen.add(identity)
        if identity not in submitted:
            unmatched += 1
            continue
        visible = clock.qpc_ns(row["qpc"])
        vcam_visible[identity] = visible
        program_to_vcam.append((visible - clock.qpc_ns(submitted[identity])) / 1e6)
        if identity in delivered:
            buffer_hold.append((clock.qpc_ns(delivered[identity]) - clock.qpc_ns(submitted[identity])) / 1e6)
        if row.get("sidecarSequence") == identity and row.get("sidecarPublished100ns"):
            publish.append((visible - clock.steady_ns(row["sidecarPublished100ns"])) / 1e6)
    if mismatched:
        errors.append(f"{mismatched} vcam pictures decoded a Program number different from the sidecar's")

    # 3. Program -> Zoom feed -> Zoom -> CVP receive (the engine's raw-frame callback stamp).
    round_trip, observe_lag, arrival_seen = [], [], set()
    arrival_undecoded = arrival_unmatched = 0
    for row in arrivals:
        identity = row.get("identity")
        if identity is None:
            arrival_undecoded += 1
            continue
        if identity in arrival_seen:
            continue  # a repeated picture (Zoom resends a still frame) is not a new sample
        arrival_seen.add(identity)
        if identity not in submitted:
            arrival_unmatched += 1
            continue
        captured = clock.steady_ns(row["captured100ns"])
        round_trip.append((captured - clock.qpc_ns(submitted[identity])) / 1e6)
        observe_lag.append((clock.qpc_ns(row["qpc"]) - captured) / 1e6)

    # 4. CVP-internal total for the Program source: Zoom arrival -> first Program frame that
    # draws it (includes the 60 ms lip-sync hold) -> that frame visible in the vcam.
    arrival_to_render, arrival_to_vcam = [], []
    window = scope.get("window") or {}
    for (_tag, _frame), (program, observed) in first_draws(trace["requests"]).items():
        if program not in submitted:
            continue
        if window and not window["startQpc"] <= submitted[program] <= window["endQpc"]:
            continue  # warm-up and shutdown are not measured
        observed_ns = clock.steady_ns(observed)
        arrival_to_render.append((clock.qpc_ns(submitted[program]) - observed_ns) / 1e6)
        if program in vcam_visible:
            arrival_to_vcam.append((vcam_visible[program] - observed_ns) / 1e6)

    paths = {
        "programToVcam": {**percentiles(program_to_vcam), "undecoded": undecoded, "unmatched": unmatched,
                          "includes": "Program composed (render-thread submit) -> Program buffer -> NV12 tap -> vcam publisher -> "
                                      "visible in the vcam mapping (harness poll)",
                          "excludes": "Frame Server, the consuming app (Zoom, OBS, a browser), its display"},
        "programBufferHold": {**percentiles(buffer_hold), "includes": "Program submitted -> Program buffer scheduled delivery"},
        "vcamPublishToVisible": {**percentiles(publish), "includes": "vcam publisher stamp -> harness saw it (poll resolution)"},
        "zoomRoundTrip": {**percentiles(round_trip), "undecoded": arrival_undecoded, "unmatched": arrival_unmatched,
                          "includes": scope.get("roundTripIncludes", ""),
                          "excludes": "CVP render of the received picture (the feed participant is not on Program)"},
        "arrivalObserveLag": {**percentiles(observe_lag), "includes": "engine capture stamp -> harness read the ISO ring"},
        "zoomArrivalToRender": {**percentiles(arrival_to_render),
                                "includes": "Zoom raw-frame arrival (engine stamp, or core read + <=2 ms poll) -> first Program "
                                            "frame that draws it (render-thread submit); the 60 ms Zoom lip-sync hold is here"},
        "zoomArrivalToVcam": {**percentiles(arrival_to_vcam),
                              "includes": "zoomArrivalToRender + programToVcam, per frame, same run: the CVP-internal total"},
    }
    for name in ("programToVcam", "zoomArrivalToVcam") + (("zoomRoundTrip",) if scope.get("expectRoundTrip") else ()):
        if paths[name]["count"] < MINIMUM_SAMPLES:
            errors.append(f"{name}: {paths[name]['count']} samples (need {MINIMUM_SAMPLES})")
    return {"schema": "cvp-latency-v1", "clock": "QueryPerformanceCounter (steady_clock = QPC/100 ns), "
                                                 f"{trace['frequency']} Hz",
            "paths": paths, "pollGapMs": percentiles(list(poll_gaps)), "errors": errors, "passed": not errors, "scope": scope}


TABLE_ROWS = [
    ("programToVcam", "Program -> virtual camera"),
    ("programBufferHold", "  of which Program buffer"),
    ("zoomArrivalToRender", "Zoom arrival -> Program render"),
    ("zoomArrivalToVcam", "Zoom arrival -> virtual camera (CVP total)"),
    ("zoomRoundTrip", "Program -> Zoom feed -> Zoom -> CVP receive"),
    ("arrivalObserveLag", "  harness ISO-ring read lag"),
    ("vcamPublishToVisible", "  harness vcam poll lag"),
]


def table(report):
    lines = [f"{'path':46} {'n':>5} {'p50 ms':>8} {'p95 ms':>8} {'max ms':>8}"]
    for key, label in TABLE_ROWS:
        row = report["paths"][key]
        fmt = lambda v: f"{v:8.1f}" if v is not None else f"{'-':>8}"
        lines.append(f"{label:46} {row['count']:5d} {fmt(row['p50'])} {fmt(row['p95'])} {fmt(row['max'])}")
    poll = report["pollGapMs"]
    if poll["count"]:
        lines.append(f"harness poll gap p50 {poll['p50']} ms, p95 {poll['p95']} ms, max {poll['max']} ms")
    for error in report["errors"]:
        lines.append("FAIL: " + error)
    return "\n".join(lines)


def read_samples(path):
    with open(path, encoding="utf-8") as source:
        return [json.loads(line) for line in source if line.strip()]


SAMPLE = struct.Struct("<Bqqqqqiii")  # kind, qpc, a, b, c, d, width, height, row bytes (latency-probe.cs)
KIND_VCAM, KIND_ARRIVAL = 1, 2


def read_samples_bin(path):
    """samples.bin from the probe: each picture's QPC stamp, its fields and its two counter rows, decoded here."""
    rows = []
    with open(path, "rb") as source:
        if source.read(8) != b"CVLAT1\0\0":
            raise ValueError("samples.bin: unknown format")
        frequency = struct.unpack("<q", source.read(8))[0]
        while True:
            head = source.read(SAMPLE.size)
            if not head:
                break
            if len(head) != SAMPLE.size:
                raise ValueError("samples.bin: truncated record")
            kind, qpc, a, b, c, d, width, height, length = SAMPLE.unpack(head)
            pixels = source.read(length)
            if len(pixels) != length or length != 2 * width:
                raise ValueError("samples.bin: truncated rows")
            identity = decode_rows(pixels, width)
            if kind == KIND_VCAM:
                row = {"kind": "vcam", "qpc": qpc, "frameNumber": a, "identity": identity, "w": width, "h": height}
                if b >= 0:
                    row.update(sidecarSequence=b, sidecarDelivered100ns=c, sidecarPublished100ns=d)
            elif kind == KIND_ARRIVAL:
                row = {"kind": "arrival", "qpc": qpc, "captured100ns": a, "index": b, "identity": identity,
                       "w": width, "h": height}
            else:
                raise ValueError(f"samples.bin: unknown record kind {kind}")
            rows.append(row)
    return frequency, rows


ZOOM_LATENCY_LINE = re.compile(r"\[zoom-latency\] ingest->render p50=([\d.]+)ms p99=([\d.]+)ms max=([\d.]+)ms \(n=(\d+)")


def core_zoom_latency(log_path):
    """The core's own [zoom-latency] ingest->render windows (2 s each, verbose log), as a cross-check: it
    stamps the render tick that takes the frame, one Program frame before the trace's Program submit."""
    windows = []
    path = pathlib.Path(log_path)
    if path.is_file():
        for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
            match = ZOOM_LATENCY_LINE.search(line)
            if match:
                windows.append([float(match.group(i)) for i in (1, 2, 3)] + [int(match.group(4))])
    if not windows:
        return {"windows": 0}
    return {"windows": len(windows), "medianOfP50": round(sorted(w[0] for w in windows)[len(windows) // 2], 2),
            "maxP99": max(w[1] for w in windows), "max": max(w[2] for w in windows)}


def read_poll_gaps(path):
    data = pathlib.Path(path).read_bytes()
    return list(struct.unpack(f"<{len(data) // 4}f", data))


def main(argv=None):
    import argparse
    parser = argparse.ArgumentParser(description="Judge a latency-harness.ps1 evidence folder.")
    parser.add_argument("folder", type=pathlib.Path)
    a = parser.parse_args(argv)
    run = json.loads((a.folder / "run.json").read_text(encoding="utf-8-sig"))
    trace = read_trace(a.folder / "delivery-trace.bin")
    frequency, samples = read_samples_bin(a.folder / "samples.bin")
    if frequency != trace["frequency"]:
        raise ValueError(f"the probe's QPC frequency {frequency} differs from the trace's {trace['frequency']}")
    with (a.folder / "samples.ndjson").open("w", encoding="utf-8") as sink:
        for row in samples:
            sink.write(json.dumps(row) + "\n")
    scope = {**run.get("scope", {}), "window": run.get("window")}
    report = judge(trace, samples, scope, poll_gaps=read_poll_gaps(a.folder / "poll-gaps.bin"))
    report["coreZoomLatencyCounter"] = core_zoom_latency(a.folder / "core.stderr.log")
    run.update(report)
    path = a.folder / f"latency-{run['runId']}.json"
    path.write_text(json.dumps(run, indent=2), encoding="utf-8")
    print(table(report))
    counter = report["coreZoomLatencyCounter"]
    if counter["windows"]:
        print(f"core [zoom-latency] ingest->render tick: median p50 {counter['medianOfP50']} ms, "
              f"max p99 {counter['maxP99']} ms ({counter['windows']} windows, whole run)")
    print(f"report: {path}")
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    import sys
    try:
        sys.exit(main())
    except (OSError, ValueError) as error:
        print(f"FAILED: {error}", file=sys.stderr)
        sys.exit(2)

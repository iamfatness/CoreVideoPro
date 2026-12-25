"""Tests for the glass-to-glass latency judge (#1572): counter decode, the probe's sample file, trace parsing,
the joins and their refusals. Run: python -m unittest discover -s scripts/qa -p test_latency_judge.py"""
import pathlib
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import latency_judge as lj  # noqa: E402

FREQ = 10_000_000  # QPC at 10 MHz: one tick = 100 ns, as on this PC
MS = 10_000        # ticks (and 100 ns units) per millisecond at 10 MHz
HEADER = struct.Struct("<8sIIQQQQQQqq")
EVENT = struct.Struct("<QQQqqqqQIIqq")


def counter_bit(identity, cell):
    if cell in (0, 35):
        return True
    if cell in (1, 34):
        return False
    return bool(identity >> (cell - 2) & 1)


def paint(identity, width, height, scaled=False):
    """A Y plane carrying the QA counter as the compositor paints it (or the 1080p one scaled down)."""
    plane = bytearray([128]) * (width * height)
    band = 32 if not scaled else max(1, 32 * height // 1080)
    for cell in range(36):
        if scaled:
            start, size = int(cell * 52 * width / 1920), int(52 * width / 1920)
        else:
            size = (width // 36) & ~1
            start = cell * size
        top = 235 if counter_bit(identity, cell) else 16
        bottom = 16 if top == 235 else 235
        for row in range(band):
            plane[row * width + start: row * width + start + size] = bytes([top]) * size
            r = height - 1 - row
            plane[r * width + start: r * width + start + size] = bytes([bottom]) * size
    return plane


def write_trace(path, events, complete=1, lost=0, frequency=FREQ):
    with open(path, "wb") as sink:
        started = min(e[5] for e in events) - 1
        ended = max(e[5] for e in events) + 1
        sink.write(HEADER.pack(b"CVTRACE2", 2, EVENT.size, frequency, 7, len(events), lost, 0, complete, started, ended))
        for e in events:
            sink.write(EVENT.pack(*e))


def program_event(stage, program, ticks, epoch=11):
    return (7, 0, epoch, program, -1, ticks, 0, 0, stage, 0, 0, 0)


def request_event(program, frame, observed100ns, ticks):
    return (7, 99, 5, program, frame, ticks, observed100ns, 0, lj.SOURCE_REQUESTED, 1, 0, 0)


def fixture(folder, frames=30, vcam_ms=40, buffer_ms=33, trip_ms=180, hold_ms=60):
    """Program n is submitted every 16.7 ms; the vcam shows it `vcam_ms` later; the feed brings it back
    `trip_ms` later; Program source frame k arrives `hold_ms` before the first Program frame that draws it."""
    events, samples = [], []
    for n in range(1000, 1000 + frames):
        submitted = 1_000_000_000 + (n - 1000) * 167 * MS // 10
        events.append(program_event(lj.PROGRAM_SUBMITTED, n, submitted))
        events.append(program_event(lj.PROGRAM_DELIVERED, n, submitted + buffer_ms * MS))
        events.append(request_event(n, n // 2, submitted - hold_ms * MS, submitted))
        samples.append({"kind": "vcam", "qpc": submitted + vcam_ms * MS, "identity": n, "sidecarSequence": n,
                        "sidecarPublished100ns": submitted + (vcam_ms - 1) * MS})
        if n % 2 == 0:
            samples.append({"kind": "arrival", "qpc": submitted + (trip_ms + 1) * MS,
                            "captured100ns": submitted + trip_ms * MS, "identity": n})
    path = pathlib.Path(folder) / "trace.bin"
    write_trace(path, events)
    return path, samples


class Decode(unittest.TestCase):
    def test_decodes_the_counter_at_program_size(self):
        for identity in (0, 1, 0x1234, 0xFFFFFFFF, 987654):
            self.assertEqual(lj.decode_luma(paint(identity, 1920, 1080), 1920, 1080), identity)

    def test_decodes_the_counter_in_a_smaller_received_picture(self):
        for width, height in ((1280, 720), (640, 360)):
            self.assertEqual(lj.decode_luma(paint(4242, width, height, scaled=True), width, height), 4242)

    def test_a_picture_without_the_counter_decodes_to_nothing(self):
        self.assertIsNone(lj.decode_luma(bytearray([128]) * (1920 * 1080), 1920, 1080))

    def test_counter_rows_scale_with_the_picture(self):
        self.assertEqual(lj.counter_rows(1080), (16, 1063))
        self.assertEqual(lj.counter_rows(720), (10, 709))
        with self.assertRaises(ValueError):
            lj.counter_rows(32)

    def test_percentiles_are_nearest_rank(self):
        stats = lj.percentiles([float(v) for v in range(1, 101)])
        self.assertEqual((stats["count"], stats["p50"], stats["p95"], stats["max"], stats["min"]), (100, 50.0, 95.0, 100.0, 1.0))
        self.assertIsNone(lj.percentiles([])["p50"])


class SampleFile(unittest.TestCase):
    def test_reads_the_probe_records_and_decodes_their_rows(self):
        plane = paint(777, 1920, 1080)
        top, bottom = lj.counter_rows(1080)
        rows = bytes(plane[top * 1920:(top + 1) * 1920]) + bytes(plane[bottom * 1920:(bottom + 1) * 1920])
        with tempfile.TemporaryDirectory() as folder:
            path = pathlib.Path(folder) / "samples.bin"
            with open(path, "wb") as sink:
                sink.write(b"CVLAT1\0\0" + struct.pack("<q", FREQ))
                sink.write(lj.SAMPLE.pack(lj.KIND_VCAM, 5000, 42, 777, 11, 22, 1920, 1080, len(rows)) + rows)
                sink.write(lj.SAMPLE.pack(lj.KIND_VCAM, 5001, 43, -1, 0, 0, 1920, 1080, len(rows)) + rows)
                sink.write(lj.SAMPLE.pack(lj.KIND_ARRIVAL, 6000, 123456, 9, 0, 0, 1920, 1080, len(rows)) + rows)
            frequency, samples = lj.read_samples_bin(path)
        self.assertEqual(frequency, FREQ)
        self.assertEqual(samples[0], {"kind": "vcam", "qpc": 5000, "frameNumber": 42, "identity": 777, "w": 1920,
                                      "h": 1080, "sidecarSequence": 777, "sidecarDelivered100ns": 11,
                                      "sidecarPublished100ns": 22})
        self.assertNotIn("sidecarSequence", samples[1])
        self.assertEqual((samples[2]["kind"], samples[2]["captured100ns"], samples[2]["identity"]), ("arrival", 123456, 777))

    def test_a_truncated_file_is_refused(self):
        with tempfile.TemporaryDirectory() as folder:
            path = pathlib.Path(folder) / "samples.bin"
            path.write_bytes(b"CVLAT1\0\0" + struct.pack("<q", FREQ) + lj.SAMPLE.pack(1, 1, 1, 1, 1, 1, 1920, 1080, 3840) + b"\0" * 10)
            with self.assertRaisesRegex(ValueError, "truncated"):
                lj.read_samples_bin(path)


class CoreCounter(unittest.TestCase):
    def test_reads_the_cores_zoom_latency_windows(self):
        with tempfile.TemporaryDirectory() as folder:
            log = pathlib.Path(folder) / "core.stderr.log"
            log.write_text("noise\n[zoom-latency] ingest->render p50=68.3ms p99=70.4ms max=70.7ms (n=182, +<=2ms upstream poll)\n"
                           "[zoom-latency] ingest->render p50=68.9ms p99=72.0ms max=75.1ms (n=180, +<=2ms upstream poll)\n")
            counter = lj.core_zoom_latency(log)
            self.assertEqual(counter, {"windows": 2, "medianOfP50": 68.9, "maxP99": 72.0, "max": 75.1})
            self.assertEqual(lj.core_zoom_latency(pathlib.Path(folder) / "absent.log"), {"windows": 0})


class Judge(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.folder.cleanup()

    def test_joins_every_path_by_program_number_in_one_clock(self):
        path, samples = fixture(self.folder.name, frames=60)
        report = lj.judge(lj.read_trace(path), samples, {"expectRoundTrip": True}, poll_gaps=[0.5, 0.6])
        paths = report["paths"]
        self.assertTrue(report["passed"], report["errors"])
        self.assertEqual(paths["programToVcam"]["count"], 60)
        self.assertAlmostEqual(paths["programToVcam"]["p50"], 40, places=1)
        self.assertAlmostEqual(paths["programBufferHold"]["p50"], 33, places=1)
        self.assertAlmostEqual(paths["vcamPublishToVisible"]["p50"], 1, places=1)
        self.assertEqual(paths["zoomRoundTrip"]["count"], 30)
        self.assertAlmostEqual(paths["zoomRoundTrip"]["p95"], 180, places=1)
        self.assertAlmostEqual(paths["arrivalObserveLag"]["max"], 1, places=1)
        # Each source frame is drawn by two Program frames; the first one counts: the 60 ms hold.
        self.assertEqual(paths["zoomArrivalToRender"]["count"], 30)
        self.assertAlmostEqual(paths["zoomArrivalToRender"]["p50"], 60, places=1)
        self.assertAlmostEqual(paths["zoomArrivalToVcam"]["p50"], 100, places=1)
        self.assertEqual(report["pollGapMs"]["count"], 2)
        self.assertNotIn("FAIL", lj.table(report))

    def test_source_arrivals_outside_the_measured_window_are_not_counted(self):
        path, samples = fixture(self.folder.name, frames=60)
        trace = lj.read_trace(path)
        first = min(trace["submitted"].values())
        window = {"startQpc": first + 500 * MS, "endQpc": first + 10_000 * MS}  # Program 1030.. only
        report = lj.judge(trace, samples, {"window": window})
        self.assertEqual(report["paths"]["zoomArrivalToRender"]["count"], 15)
        self.assertEqual(report["paths"]["programToVcam"]["count"], 60)  # the probe recorded only the window

    def test_too_few_samples_fail_loudly(self):
        path, samples = fixture(self.folder.name, frames=10)
        report = lj.judge(lj.read_trace(path), samples, {"expectRoundTrip": True})
        self.assertFalse(report["passed"])
        self.assertTrue(any(e.startswith("programToVcam: 10 samples") for e in report["errors"]))
        self.assertTrue(any(e.startswith("zoomRoundTrip: 5 samples") for e in report["errors"]))

    def test_a_repeated_or_undecoded_picture_is_not_a_sample(self):
        path, samples = fixture(self.folder.name, frames=40)
        samples.append({**samples[0], "qpc": samples[0]["qpc"] + 500 * MS})  # the same Program frame seen again
        samples.append({"kind": "vcam", "qpc": 1, "identity": None})
        report = lj.judge(lj.read_trace(path), samples, {})
        self.assertEqual(report["paths"]["programToVcam"]["count"], 40)
        self.assertAlmostEqual(report["paths"]["programToVcam"]["max"], 40, places=1)
        self.assertEqual(report["paths"]["programToVcam"]["undecoded"], 1)

    def test_a_decode_that_disagrees_with_the_sidecar_fails(self):
        path, samples = fixture(self.folder.name, frames=30)
        samples[0]["sidecarSequence"] = samples[0]["identity"] + 1
        report = lj.judge(lj.read_trace(path), samples, {})
        self.assertTrue(any("different from the sidecar" in e for e in report["errors"]))

    def test_an_unfinalized_trace_is_refused(self):
        path = pathlib.Path(self.folder.name) / "trace.bin"
        write_trace(path, [program_event(lj.PROGRAM_SUBMITTED, 1, 100)], complete=0)
        with self.assertRaisesRegex(ValueError, "not finalized"):
            lj.read_trace(path)

    def test_a_lossy_trace_or_a_recreated_buffer_fails(self):
        path = pathlib.Path(self.folder.name) / "trace.bin"
        events = [program_event(lj.PROGRAM_SUBMITTED, n, 1000 + n, epoch=11 if n < 5 else 12) for n in range(10)]
        write_trace(path, events, lost=3)
        report = lj.judge(lj.read_trace(path), [], {})
        self.assertTrue(any("lost 3 events" in e for e in report["errors"]))
        self.assertTrue(any("recreated" in e for e in report["errors"]))


if __name__ == "__main__":
    unittest.main()

"""Tests for browser-frame-verdict.py (OGraf lane 1, Task 8, #1571).

Every frame here is synthetic: either a counter sequence fed straight to the
judge, or a grey picture painted the way scripts/qa/assets/frame-counter.html
paints its code (row 0: 32 blocks, bit b at x = 8b, LSB first, white = 1;
row 1: even blocks white, odd blocks black). The video file case needs ffmpeg
and ffprobe on PATH and is skipped without them.
"""
import importlib.util
import json
import pathlib
import shutil
import subprocess
import tempfile
import unittest

import numpy as np

HERE = pathlib.Path(__file__).resolve().parent


def load():
    spec = importlib.util.spec_from_file_location("browser_frame_verdict", HERE / "browser-frame-verdict.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


verdict = load()


def paint(value, width=320, height=32, x=0, y=0, block=8, background=40):
    """A grey frame with the page's code at (x, y), the way frame-counter.html draws it."""
    frame = np.full((height, width), background, dtype=np.uint8)
    frame[y:y + 2 * block, x:x + 32 * block] = 16
    for b in range(32):
        if (value >> b) & 1:
            frame[y:y + block, x + b * block:x + (b + 1) * block] = 235
        if b % 2 == 0:
            frame[y + block:y + 2 * block, x + b * block:x + (b + 1) * block] = 235
    return frame


class JudgeStrict(unittest.TestCase):
    def test_plus_one_each_frame_passes(self):
        result = verdict.judge(list(range(100, 400)))
        self.assertEqual(result["verdict"], "PASS")
        self.assertEqual(result["frames"], 300)
        self.assertEqual(result["repeats"], 0)
        self.assertEqual(result["skips"], 0)
        self.assertEqual(result["missing"], 0)

    def test_one_repeat_fails_naming_the_frame(self):
        values = list(range(10, 20)) + [19] + list(range(20, 30))
        result = verdict.judge(values)
        self.assertEqual(result["verdict"], "FAIL")
        self.assertEqual(result["firstDefect"], "repeat at frame 10")
        self.assertEqual(result["repeats"], 1)

    def test_one_skip_fails_naming_the_frame_and_the_missing_count(self):
        values = list(range(10, 20)) + list(range(22, 30))
        result = verdict.judge(values)
        self.assertEqual(result["verdict"], "FAIL")
        self.assertEqual(result["firstDefect"], "skip at frame 10")
        self.assertEqual(result["skips"], 1)
        self.assertEqual(result["missing"], 2)

    def test_reorder_fails(self):
        values = [1, 2, 3, 5, 4, 6, 7]
        result = verdict.judge(values)
        self.assertEqual(result["verdict"], "FAIL")
        self.assertEqual(result["firstDefect"], "skip at frame 3")
        self.assertGreaterEqual(result["reorders"], 1)

    def test_pure_backwards_step_is_a_reorder(self):
        result = verdict.judge([1, 2, 3, 2, 3, 4])
        self.assertEqual(result["verdict"], "FAIL")
        self.assertEqual(result["firstDefect"], "reorder at frame 3")

    def test_an_undecodable_frame_inside_the_run_fails(self):
        result = verdict.judge([1, 2, None, 4, 5])
        self.assertEqual(result["verdict"], "FAIL")
        self.assertEqual(result["firstDefect"], "invalid at frame 2")
        self.assertEqual(result["invalid"], 1)

    def test_leading_and_trailing_undecodable_frames_are_trimmed_and_counted(self):
        result = verdict.judge([None, None, 7, 8, 9, None])
        self.assertEqual(result["verdict"], "PASS")
        self.assertEqual(result["leadingInvalid"], 2)
        self.assertEqual(result["trailingInvalid"], 1)
        self.assertEqual(result["frames"], 3)

    def test_nothing_decoded_fails(self):
        result = verdict.judge([None, None])
        self.assertEqual(result["verdict"], "FAIL")
        self.assertEqual(result["firstDefect"], "no decodable frame")

    def test_counter_wraps_at_32_bits(self):
        top = (1 << 32) - 1
        self.assertEqual(verdict.judge([top - 1, top, 0, 1])["verdict"], "PASS")


class JudgeGaps(unittest.TestCase):
    """Rig run C: a host kill shows as hold, then slate, then a restarted counter."""

    def kill(self, before_end=500, hold=120, slate=300, restart_at=200, after=400):
        return (list(range(before_end - 200, before_end)) + [before_end - 1] * hold + [None] * slate
                + list(range(restart_at, restart_at + after)))

    @staticmethod
    def held_then_slate(last, hold=120, slate=300):
        return [last] * hold + [None] * slate

    def test_one_expected_gap_passes_and_is_described(self):
        result = verdict.judge(self.kill(), expect_gaps=1)
        self.assertEqual(result["verdict"], "PASS", result)
        self.assertEqual(len(result["gaps"]), 1)
        gap = result["gaps"][0]
        self.assertEqual(gap["heldFrames"], 120)
        self.assertEqual(gap["invalidFrames"], 300)
        self.assertTrue(gap["restarted"])
        self.assertEqual(gap["startFrame"], 200)

    def test_gap_counted_against_expectation(self):
        values = (list(range(100, 500)) + self.held_then_slate(499) + list(range(200, 600))
                  + self.held_then_slate(599) + list(range(150, 550)))
        self.assertEqual(verdict.judge(values, expect_gaps=1)["verdict"], "FAIL")
        result = verdict.judge(values, expect_gaps=2)
        self.assertEqual(result["verdict"], "PASS", result)
        self.assertEqual(len(result["gaps"]), 2)

    def test_a_defect_outside_the_gaps_still_fails(self):
        values = self.kill()
        values[50] = values[49]  # a repeat long before the kill
        result = verdict.judge(values, expect_gaps=1)
        self.assertEqual(result["verdict"], "FAIL")

    def test_a_hold_longer_than_the_limit_fails(self):
        result = verdict.judge(self.kill(hold=400), expect_gaps=1, max_hold_frames=150)
        self.assertEqual(result["verdict"], "FAIL")
        self.assertIn("held 400 frames", result["firstDefect"])

    def test_a_gap_that_recovers_without_a_restart_is_reported(self):
        # The host survives (for example CEF brings its GPU process back): the counter
        # holds, then jumps forward. Reported as a gap with restarted false.
        values = list(range(0, 300)) + [299] * 30 + list(range(310, 800))
        result = verdict.judge(values, expect_gaps=1)
        self.assertEqual(result["verdict"], "PASS", result)
        gap = result["gaps"][0]
        self.assertFalse(gap["restarted"])
        self.assertEqual(gap["heldFrames"], 30)
        self.assertEqual(gap["missing"], 10)


class Decode(unittest.TestCase):
    def test_decodes_the_painted_code(self):
        for value in (0, 1, 2, 255, 123456, (1 << 32) - 1):
            frame = paint(value)
            self.assertEqual(verdict.decode(frame, verdict.Region("a", 0, 0, 8)), value)

    def test_decodes_at_an_offset(self):
        frame = paint(98765, width=900, x=544)
        self.assertEqual(verdict.decode(frame, verdict.Region("c", 544, 0, 8)), 98765)

    def test_missing_validity_row_is_undecodable(self):
        frame = paint(5)
        frame[8:16, :] = 16
        self.assertIsNone(verdict.decode(frame, verdict.Region("a", 0, 0, 8)))

    def test_mid_grey_block_is_undecodable(self):
        frame = paint(5)
        frame[0:8, 8:16] = 128
        self.assertIsNone(verdict.decode(frame, verdict.Region("a", 0, 0, 8)))

    def test_slate_or_black_is_undecodable(self):
        self.assertIsNone(verdict.decode(np.zeros((32, 320), np.uint8), verdict.Region("a", 0, 0, 8)))

    def test_parse_region(self):
        region = verdict.parse_region("b2:272,0")
        self.assertEqual((region.name, region.x, region.y, region.block), ("b2", 272, 0, 8))
        self.assertEqual(verdict.parse_region("x:0,16,4").block, 4)
        with self.assertRaises(ValueError):
            verdict.parse_region("nope")


@unittest.skipUnless(shutil.which("ffmpeg") and shutil.which("ffprobe"), "needs ffmpeg and ffprobe")
class VideoFile(unittest.TestCase):
    def test_a_lossless_clip_passes_end_to_end_and_a_dropped_frame_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = pathlib.Path(tmp)

            def write(values, name):
                raw = tmp / (name + ".gray")
                with raw.open("wb") as handle:
                    for value in values:
                        handle.write(paint(value, width=640, height=64).tobytes())
                out = tmp / (name + ".mkv")
                subprocess.run(["ffmpeg", "-v", "error", "-f", "rawvideo", "-pix_fmt", "gray", "-s", "640x64",
                                "-r", "60", "-i", str(raw), "-c:v", "ffv1", str(out)], check=True)
                return out

            good = write(range(1000, 1120), "good")
            report = tmp / "good.json"
            code = verdict.main(["--recording", str(good), "--region", "a:0,0", "--json", str(report)])
            self.assertEqual(code, 0)
            data = json.loads(report.read_text())
            self.assertEqual(data["verdict"], "PASS")
            self.assertEqual(data["regions"]["a"]["frames"], 120)

            bad = write([v for v in range(1000, 1120) if v != 1050], "bad")
            self.assertEqual(verdict.main(["--recording", str(bad), "--region", "a:0,0"]), 1)


if __name__ == "__main__":
    unittest.main()

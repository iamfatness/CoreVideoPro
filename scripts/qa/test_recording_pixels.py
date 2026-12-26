import importlib.util
from pathlib import Path
import unittest
from unittest.mock import patch, Mock
import io
import inspect

spec = importlib.util.spec_from_file_location("recording_pixels", Path(__file__).with_name("recording-pixel-verdict.py"))
pixels = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pixels)


class RecordingPixelDecoderTests(unittest.TestCase):
    def pattern(self, payload):
        result = bytearray(3840)
        for i, bit in enumerate("10" + payload + "01"):
            x = i * 52 + 26
            result[x] = 220 if bit == "1" else 24
            result[1920 + x] = 24 if bit == "1" else 220
        return result

    def test_known_little_endian_identity_and_compressed_luma(self):
        # Payload is the low bit of each byte, in least-significant-bit order.
        self.assertEqual(pixels.decode_rows(self.pattern("10000000" * 4)), 0x01010101)
        self.assertEqual(pixels.decode_rows(self.pattern("0" * 32)), 0)
        self.assertEqual(pixels.decode_rows(self.pattern("1" * 32)), 0xffffffff)

    def test_torn_guard_or_payload_is_rejected(self):
        for cell in (0, 1, 9, 34, 35):
            sample = self.pattern("10000000" * 4)
            x = cell * 52 + 26
            sample[1920 + x] = sample[x]
            self.assertIsNone(pixels.decode_rows(sample))

    def test_partial_or_ambiguous_frame_is_rejected(self):
        self.assertIsNone(pixels.decode_rows(bytes(3839)))
        self.assertIsNone(pixels.decode_rows(bytes([128]) * 3840))

    def test_invalid_interval_cannot_be_qualified(self):
        for first, last in ((1, None), (None, 1), (-1, 20), (20, 19)):
            with self.assertRaises(ValueError):
                pixels.judge("unused.mp4", first_identity=first, last_identity=last)

    def test_missing_or_invalid_source_time_base_is_rejected(self):
        for clock in ('0', '-1/60000'):
            probe = Mock(stdout='{"streams":[{"width":1920,"height":1080,"r_frame_rate":"60/1","time_base":"'+clock+'"}]}')
            with patch.object(pixels.subprocess, "run", return_value=probe):
                with self.assertRaises(ValueError):
                    pixels.judge("unused.mp4")

    def verdict(self, identities):
        data = b"".join(self.pattern("".join(str((n >> bit) & 1) for bit in range(32)))
            if n is not None else bytes([128]) * 3840 for n in identities)
        decoder = Mock(stdout=io.BytesIO(data))
        decoder.wait.return_value = 0
        decoder.poll.return_value = 0
        probe = Mock(stdout='{"streams":[{"width":1920,"height":1080,"r_frame_rate":"60/1","time_base":"1/10000000"}]}')
        with patch.object(pixels.subprocess, "run", return_value=probe), \
             patch.object(pixels.subprocess, "Popen", return_value=decoder):
            return pixels.judge("test.mp4", minimum_seconds=1, first_identity=100, last_identity=159)

    def test_actual_bounded_interval_passes_with_prefix_and_suffix(self):
        self.assertTrue(self.verdict(range(95, 165))["recordedPixelContinuityPassed"])

    def test_interval_cannot_hide_out_of_range_or_repeated_pixels(self):
        for bad in (99, 160, 120, None):
            frames = list(range(100, 160))
            frames.insert(30, bad)
            self.assertFalse(self.verdict(frames)["recordedPixelContinuityPassed"])
        self.assertFalse(self.verdict(list(range(100, 160)) + [159])["recordedPixelContinuityPassed"])

    def test_missing_boundary_or_middle_fails(self):
        for removed in (100, 130, 159):
            self.assertFalse(self.verdict([n for n in range(100, 160) if n != removed])["recordedPixelContinuityPassed"])


class StepGeometryContainerTests(unittest.TestCase):
    """Mac Program-buffer judge parameters. The existing callers (outputs-drill-judge.py
    imports judge() as a module) must keep their behaviour: no container check, 60/1."""

    def pattern(self, identity, width=1920):
        cell = (width // 36) & ~1
        bits = "10" + "".join(str((identity >> b) & 1) for b in range(32)) + "01"
        result = bytearray(width * 2)
        for i, bit in enumerate(bits):
            x = i * cell + cell // 2
            result[x] = 220 if bit == "1" else 24
            result[width + x] = 24 if bit == "1" else 220
        return bytes(result)

    def run_judge(self, identities, rate="60/1", width=1920, height=1080, fmt=None, **kwargs):
        data = b"".join(self.pattern(n, width) for n in identities)
        decoder = Mock(stdout=io.BytesIO(data))
        decoder.wait.return_value = 0
        decoder.poll.return_value = 0
        body = '{"streams":[{"width":%d,"height":%d,"r_frame_rate":"%s","time_base":"1/90000"}]' % (width, height, rate)
        if fmt:
            body += ',"format":{"format_name":"%s"}' % fmt
        probe = Mock(stdout=body + "}")
        with patch.object(pixels.subprocess, "run", return_value=probe) as run, \
             patch.object(pixels.subprocess, "Popen", return_value=decoder) as popen:
            verdict = pixels.judge("x.ts", minimum_seconds=1, width=width, height=height, **kwargs)
        return verdict, run, popen

    def test_step_two_counts_gaps_in_strides_and_flags_off_grid_identities(self):
        verdict, _, _ = self.run_judge([2, 4, 6, 10, 11] + list(range(13, 13 + 2 * 30, 2)), rate="30/1", step=2)
        self.assertEqual((verdict["missing"], verdict["invalid"], verdict["repeated"], verdict["reordered"]), (1, 1, 0, 0))

    def test_expected_frame_rate_follows_step_not_a_hard_coded_60(self):
        ids = list(range(0, 120, 2))
        self.assertTrue(self.run_judge(ids, rate="30/1", step=2)[0]["recordedPixelContinuityPassed"])
        with self.assertRaises(ValueError):
            self.run_judge(ids, rate="30/1", step=1)  # a 30 fps file is not a 60/1 Program recording
        with self.assertRaises(ValueError):
            self.run_judge(ids, rate="60/1", step=2)

    def test_geometry_parameters_drive_crop_rows_and_read_size(self):
        verdict, _, popen = self.run_judge(list(range(60)), width=1280, height=720)
        self.assertTrue(verdict["recordedPixelContinuityPassed"])
        args = popen.call_args[0][0]
        joined = " ".join(args)
        # rows scale with the height (round(16 * H / 1080) from each edge): 11 and 709 at 720
        self.assertIn("crop=1280:1:0:11", joined)
        self.assertIn("crop=1280:1:0:709", joined)

    def test_defaults_keep_the_historical_probe_call_and_have_no_container_check(self):
        verdict, run, _ = self.run_judge(list(range(60)), fmt="anything-at-all")
        self.assertTrue(verdict["recordedPixelContinuityPassed"])
        self.assertIn("stream=width,height,r_frame_rate,time_base", run.call_args[0][0])
        self.assertIsNone(inspect.signature(pixels.judge).parameters["allow_container"].default)

    def test_container_is_checked_only_when_asked_and_the_mock_carries_a_format_key(self):
        ok, run, _ = self.run_judge(list(range(60)), fmt="mpegts", allow_container="ts")
        self.assertTrue(ok["recordedPixelContinuityPassed"])
        self.assertIn("stream=width,height,r_frame_rate,time_base:format=format_name", run.call_args[0][0])
        with self.assertRaises(ValueError):
            self.run_judge(list(range(60)), fmt="flv", allow_container="ts")
        with self.assertRaises(ValueError):  # no format reported at all: refused, not assumed
            self.run_judge(list(range(60)), fmt=None, allow_container="mp4")

    def test_cli_defaults_to_mp4_while_judge_callers_default_to_no_check(self):
        args = pixels.build_parser().parse_args(["a.mp4"])
        self.assertEqual((args.allow_container, args.step, args.width, args.height), ("mp4", 1, 1920, 1080))

    def test_frame_rate_any_accepts_a_variable_rate_mp4_but_the_default_still_refuses_it(self):
        ids = list(range(60))
        self.assertTrue(self.run_judge(ids, rate="600/1", frame_rate="any")[0]["recordedPixelContinuityPassed"])
        with self.assertRaises(ValueError):
            self.run_judge(ids, rate="600/1")

    def test_samples_out_receives_every_decoded_identity(self):
        out = []
        self.run_judge([5, 6, 7], samples_out=out)
        self.assertEqual(out, [5, 6, 7])


class ScaledCounterTests(unittest.TestCase):
    """The counter painted at 1920x1080 and scaled down (an output encoded smaller than
    Program) must still decode: cell centres are fractions of the 1080p layout. A
    native small Program paints its own integer cells and must decode too. The painted
    pattern is untouched; 1920x1080 sampling is identical to before."""

    CELL = 52

    def base_rows(self, identity):
        bits = "10" + "".join(str((identity >> b) & 1) for b in range(32)) + "01"
        top, bottom = bytearray([40]) * 1920, bytearray([40]) * 1920
        for i, bit in enumerate(bits):
            for x in range(i * self.CELL, (i + 1) * self.CELL):
                top[x] = 235 if bit == "1" else 16
                bottom[x] = 16 if bit == "1" else 235
        return top, bottom

    def scaled(self, identity, width):
        top, bottom = self.base_rows(identity)
        xs = [min(1919, int((x + 0.5) * 1920 / width)) for x in range(width)]
        return bytes(top[x] for x in xs) + bytes(bottom[x] for x in xs)

    def native(self, identity, width):
        cell = (width // 36) & ~1
        bits = "10" + "".join(str((identity >> b) & 1) for b in range(32)) + "01"
        top, bottom = bytearray([40]) * width, bytearray([40]) * width
        for i, bit in enumerate(bits):
            for x in range(i * cell, (i + 1) * cell):
                top[x] = 235 if bit == "1" else 16
                bottom[x] = 16 if bit == "1" else 235
        return bytes(top) + bytes(bottom)

    IDS = (0, 1, 0x01010101, 0xffffffff, 0x80000001, 123456789, 0x7fffffff)

    def test_scaled_1080p_counter_decodes_at_1280_and_854(self):
        for width in (1280, 854):
            for identity in self.IDS:
                self.assertEqual(pixels.decode_rows(self.scaled(identity, width), width), identity, (width, identity))

    def test_native_small_program_counter_still_decodes(self):
        for width in (1280, 854):
            for identity in self.IDS:
                self.assertEqual(pixels.decode_rows(self.native(identity, width), width), identity, (width, identity))

    def test_a_sweep_of_widths_decodes_scaled_and_native_pictures(self):
        import random
        rng = random.Random(7)
        for width in (320, 426, 640, 854, 960, 1024, 1280, 1366, 1600, 1792):
            for _ in range(40):
                identity = rng.getrandbits(32)
                self.assertEqual(pixels.decode_rows(self.scaled(identity, width), width), identity, ("scaled", width, identity))
                self.assertEqual(pixels.decode_rows(self.native(identity, width), width), identity, ("native", width, identity))

    def test_1080p_is_unchanged_and_a_torn_scaled_frame_is_still_rejected(self):
        top, bottom = self.base_rows(0xdeadbeef)
        self.assertEqual(pixels.decode_rows(bytes(top) + bytes(bottom), 1920), 0xdeadbeef)
        sample = bytearray(self.scaled(0xdeadbeef, 1280))
        x = int((35 * 52 + 26) * 1280 / 1920)
        sample[1280 + x] = sample[x]  # the complement row agrees with the top row: torn
        self.assertIsNone(pixels.decode_rows(bytes(sample), 1280))
        self.assertIsNone(pixels.decode_rows(bytes([128]) * 2560, 1280))

    def test_the_judge_samples_the_scaled_geometry_end_to_end(self):
        frames = [self.scaled(n, 1280) for n in range(60)]
        decoder = Mock(stdout=io.BytesIO(b"".join(frames)))
        decoder.wait.return_value = 0
        decoder.poll.return_value = 0
        probe = Mock(stdout='{"streams":[{"width":1280,"height":720,"r_frame_rate":"60/1","time_base":"1/90000"}]}')
        with patch.object(pixels.subprocess, "run", return_value=probe), \
             patch.object(pixels.subprocess, "Popen", return_value=decoder):
            verdict = pixels.judge("x.mp4", minimum_seconds=1, width=1280, height=720)
        self.assertEqual((verdict["invalid"], verdict["missing"], verdict["samples"]), (0, 0, 60))

    def judge_frames(self, frames, width, height):
        decoder = Mock(stdout=io.BytesIO(b"".join(frames)))
        decoder.wait.return_value = 0
        decoder.poll.return_value = 0
        probe = Mock(stdout='{"streams":[{"width":%d,"height":%d,"r_frame_rate":"60/1","time_base":"1/90000"}]}' % (width, height))
        with patch.object(pixels.subprocess, "run", return_value=probe), \
             patch.object(pixels.subprocess, "Popen", return_value=decoder):
            out = []
            verdict = pixels.judge("x.mp4", minimum_seconds=1, width=width, height=height, samples_out=out)
        return verdict, out

    def native_only_identity(self, width):
        """An identity whose NATIVE picture at this width does not decode under the scaled layout."""
        for identity in range(1000, 1000 + 4096):
            if pixels.decode_rows(self.native(identity, width), width) == identity and \
                    pixels._decode_at(self.native(identity, width), width,
                                      pixels._centres(pixels.layout_geometry("scaled", width), width)) is None:
                return identity
        self.fail("no native-only identity found")

    def test_round2_the_layout_is_locked_and_a_later_frame_in_the_other_layout_fails(self):
        # Review round 2, defect 7: the layout used to be chosen PER FRAME, so a file whose
        # counter switched layout mid-way decoded clean. 60 scaled frames lock "scaled"; one
        # native-only frame after them is a layout flip, not a readable identity.
        width = 854
        flip = self.native_only_identity(width)
        frames = [self.scaled(n, width) for n in range(flip - 60, flip)] + [self.native(flip, width)]
        verdict, out = self.judge_frames(frames, width, 480)
        self.assertEqual(verdict["counterLayout"], "scaled")
        self.assertEqual(verdict["layoutFlips"], 1)
        self.assertIsNone(out[-1])
        self.assertFalse(verdict["recordedPixelContinuityPassed"])

    def test_round2_a_flip_inside_the_lock_window_is_also_a_flip(self):
        width = 854
        flip = self.native_only_identity(width)
        frames = [self.scaled(n, width) for n in range(flip - 3, flip)] + [self.native(flip, width)] + \
                 [self.scaled(n, width) for n in range(flip + 1, flip + 40)]
        verdict, out = self.judge_frames(frames, width, 480)
        self.assertEqual((verdict["counterLayout"], verdict["layoutFlips"]), ("scaled", 1))
        self.assertIsNone(out[3])
        self.assertEqual(len(out), len(frames))  # every frame is still reported, in order

    def test_round2_a_constant_layout_locks_and_decodes_clean(self):
        for width, painter, layout in ((854, self.scaled, "scaled"), (854, self.native, "native"),
                                       (1280, self.scaled, "scaled")):
            verdict, out = self.judge_frames([painter(n, width) for n in range(1000, 1060)], width, 480 if width == 854 else 720)
            self.assertEqual((verdict["counterLayout"], verdict["layoutFlips"], verdict["invalid"]), (layout, 0, 0), (width, layout))
            self.assertEqual(out, list(range(1000, 1060)))

    def test_round2_1080p_is_always_the_native_layout(self):
        verdict, out = self.judge_frames([self.scaled(n, 1920) for n in range(5)], 1920, 1080)
        self.assertEqual((verdict["counterLayout"], verdict["layoutFlips"]), ("native", 0))
        self.assertEqual(out, list(range(5)))


class ProgramScaledCounterTests(unittest.TestCase):
    """#1612: every output scales from Program, up or down. A 4K Program's counter (106 px
    cells) reaches a 1080p stream scaled down, a 1080p Program's (52 px) a 4K stream scaled
    up. Given the Program width, both decode; the 1920 default is unchanged."""

    def painted(self, identity, program_width, width):
        cell = (program_width // 36) & ~1
        bits = "10" + "".join(str((identity >> b) & 1) for b in range(32)) + "01"
        top, bottom = bytearray([40]) * program_width, bytearray([40]) * program_width
        for i, bit in enumerate(bits):
            for x in range(i * cell, (i + 1) * cell):
                top[x] = 235 if bit == "1" else 16
                bottom[x] = 16 if bit == "1" else 235
        xs = [min(program_width - 1, int((x + 0.5) * program_width / width)) for x in range(width)]
        return bytes(top[x] for x in xs) + bytes(bottom[x] for x in xs)

    IDS = (0, 1, 0x01010101, 0xffffffff, 0x80000001, 123456789, 0x7fffffff)

    def test_a_4k_program_counter_decodes_on_a_1080p_and_720p_output(self):
        for width in (1920, 1280):
            for identity in self.IDS:
                self.assertEqual(pixels.decode_rows(self.painted(identity, 3840, width), width, 3840), identity,
                                 (width, identity))

    def test_a_1080p_program_counter_decodes_on_a_4k_output(self):
        for identity in self.IDS:
            self.assertEqual(pixels.decode_rows(self.painted(identity, 1920, 3840), 3840, 1920), identity)

    def test_the_layout_lock_uses_the_program_width(self):
        lock = pixels.CounterLayoutLock(1920, 3840)
        self.assertIsNone(lock.layout, "a 1080p output of a 4K Program must choose its layout from the frames")
        self.assertEqual(pixels.layout_geometry("scaled", 1920, 3840)[1][1], 53.0)
        self.assertEqual(pixels.layout_geometry("scaled", 1280), pixels.layout_geometry("scaled", 1280, 1920))


class MultiCanvasDecoderTests(unittest.TestCase):
    """#1612: a live canvas change mid-file; frames painted at 1920 and at 3840 both decode."""

    def test_frames_from_both_canvases_decode_per_frame(self):
        painted = ProgramScaledCounterTests().painted
        decoder = pixels.MultiCanvasDecoder(1920, [1920, 3840])
        for identity in ProgramScaledCounterTests.IDS:
            self.assertEqual(decoder.feed(painted(identity, 1920, 1920)), [identity])
            self.assertEqual(decoder.feed(painted(identity, 3840, 1920)), [identity])
        self.assertEqual(decoder.feed(bytes(1920 * 2)), [None])  # black: invalid, never guessed

if __name__ == "__main__":
    unittest.main()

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
        self.assertIn("crop=1280:1:0:16", joined)
        self.assertIn("crop=1280:1:0:704", joined)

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


if __name__ == "__main__":
    unittest.main()

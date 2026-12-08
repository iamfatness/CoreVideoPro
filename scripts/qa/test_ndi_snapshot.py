"""Offline tests for ndi-snapshot.py: the PNG writer and the luma measure (no NDI runtime needed).

    python scripts/qa/test_ndi_snapshot.py
"""
import importlib.util
import pathlib
import struct
import sys
import tempfile
import unittest
import zlib

import numpy as np

HERE = pathlib.Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('ndi_snapshot', HERE / 'ndi-snapshot.py')
snap = importlib.util.module_from_spec(spec)
spec.loader.exec_module(snap)


def read_png(data):
    """Minimal reader for the writer's own output: (width, height, rgb rows)."""
    assert data[:8] == snap.PNG_SIGNATURE
    pos, idat, header = 8, b'', None
    while pos < len(data):
        (length,) = struct.unpack('>I', data[pos:pos + 4])
        tag = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + length]
        (crc,) = struct.unpack('>I', data[pos + 8 + length:pos + 12 + length])
        assert crc == zlib.crc32(tag + body) & 0xFFFFFFFF, f'bad CRC on {tag}'
        if tag == b'IHDR':
            header = struct.unpack('>IIBBBBB', body)
        elif tag == b'IDAT':
            idat += body
        pos += 12 + length
    width, height, depth, colour, _, _, _ = header
    assert (depth, colour) == (8, 2)
    raw = np.frombuffer(zlib.decompress(idat), dtype=np.uint8).reshape(height, 1 + width * 3)
    assert (raw[:, 0] == 0).all(), 'every row uses filter 0'
    return width, height, raw[:, 1:].reshape(height, width, 3)


class PngWriter(unittest.TestCase):
    def test_round_trip_keeps_every_pixel_and_swaps_bgra_to_rgb(self):
        rng = np.random.default_rng(7)
        bgra = rng.integers(0, 256, size=(9, 13, 4), dtype=np.uint8)
        width, height, rgb = read_png(snap.png_bytes(snap.bgra_to_rgb(bgra)))
        self.assertEqual((width, height), (13, 9))
        self.assertTrue((rgb[:, :, 0] == bgra[:, :, 2]).all())
        self.assertTrue((rgb[:, :, 1] == bgra[:, :, 1]).all())
        self.assertTrue((rgb[:, :, 2] == bgra[:, :, 0]).all())

    def test_refuses_a_frame_that_is_not_rgb_bytes(self):
        with self.assertRaises(ValueError):
            snap.png_bytes(np.zeros((2, 2, 4), dtype=np.uint8))
        with self.assertRaises(ValueError):
            snap.png_bytes(np.zeros((2, 2, 3), dtype=np.float32))


class Luma(unittest.TestCase):
    def test_black_is_16_and_white_is_235(self):
        black = np.zeros((4, 4, 4), dtype=np.uint8)
        white = np.full((4, 4, 4), 255, dtype=np.uint8)
        self.assertAlmostEqual(snap.luma_stats(black)[0], 16.0, places=3)
        self.assertAlmostEqual(snap.luma_stats(white)[0], 235.0, places=3)

    def test_one_bright_pixel_raises_the_max_above_the_black_limit(self):
        frame = np.zeros((8, 8, 4), dtype=np.uint8)
        frame[3, 5] = (255, 255, 255, 255)
        max_luma, mean_luma = snap.luma_stats(frame)
        self.assertGreater(max_luma, snap.BLACK_MAX_LUMA)
        self.assertLess(mean_luma, 20.0)


class Main(unittest.TestCase):
    def test_refuses_to_overwrite_and_reports_in_the_json_line(self):
        with tempfile.TemporaryDirectory() as folder:
            target = pathlib.Path(folder) / 'x.png'
            target.write_bytes(b'keep')
            self.assertEqual(snap.main(['--source', 'NOBODY (none)', '--out', str(target)]), 1)
            self.assertEqual(target.read_bytes(), b'keep')


if __name__ == '__main__':
    unittest.main(verbosity=1)

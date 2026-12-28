"""ndi-receive.py decode_counter: the Program QA counter at NDI's own size, and a
larger Program's counter scaled down to it (#1674)."""
import importlib.util
import pathlib
import unittest

import numpy as np

HERE = pathlib.Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location('ndi_receive_for_test', HERE / 'ndi-receive.py')
ndi = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ndi)


def painted(width, height, identity):
    """A BGRA frame carrying the Program counter painted at width x height."""
    frame = np.full((height, width, 4), 128, np.uint8)
    frame[:, :, 3] = 255
    cell = (width // 36) & ~1
    for c in range(36):
        bit = True if c in (0, 35) else False if c in (1, 34) else bool((identity >> (c - 2)) & 1)
        frame[0:32, c * cell:(c + 1) * cell, :3] = 255 if bit else 0
        frame[height - 32:height, c * cell:(c + 1) * cell, :3] = 0 if bit else 255
    return frame


class CounterDecode(unittest.TestCase):
    def test_a_native_counter_decodes(self):
        self.assertEqual(ndi.decode_counter(painted(1920, 1080, 0x1234)), 0x1234)

    def test_a_four_k_counter_scaled_to_ten_eighty_decodes(self):
        big = painted(3840, 2160, 0xabcdef)
        small = big.reshape(1080, 2, 1920, 2, 4).mean(axis=(1, 3)).astype(np.uint8)
        self.assertIsNone(ndi._decode_counter_at(small, None), 'the native geometry cannot read it')
        self.assertEqual(ndi.decode_counter(small), 0xabcdef)

    def test_a_frame_without_a_counter_is_none(self):
        frame = np.full((1080, 1920, 4), 128, np.uint8)
        self.assertIsNone(ndi.decode_counter(frame))


if __name__ == '__main__':
    unittest.main()

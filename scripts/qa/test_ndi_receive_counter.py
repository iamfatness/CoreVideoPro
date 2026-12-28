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

    @staticmethod
    def downscaled(identity, program=(3840, 2160)):
        width, height = program
        big = painted(width, height, identity)
        fx, fy = width // 1920, height // 1080
        return big.reshape(1080, fy, 1920, fx, 4).mean(axis=(1, 3)).astype(np.uint8)

    def test_a_broken_native_counter_never_reads_as_a_scaled_one(self):
        # The FTB verdict's case: one sample pixel of cell 0 neither light nor dark.
        broken = painted(1920, 1080, 77)
        broken[16, (1920 // 36 & ~1) // 2, :3] = 128
        self.assertIsNone(ndi.decode_counter(broken))
        # Guard cell 0 inverted.
        guard = painted(1920, 1080, 77)
        cell = (1920 // 36) & ~1
        guard[0:32, 0:cell, :3] = 0
        guard[1048:1080, 0:cell, :3] = 255
        self.assertIsNone(ndi.decode_counter(guard))
        # No bands at all, and a frame too short for bands.
        self.assertIsNone(ndi.decode_counter(np.zeros((1080, 1920, 4), np.uint8)))
        self.assertIsNone(ndi.decode_counter(np.zeros((40, 1920, 4), np.uint8)))

    def test_a_broken_scaled_counter_is_none(self):
        for identity in (77, 0xabcdef):
            small = self.downscaled(identity)
            self.assertEqual(ndi.decode_counter(small), identity)
            # A wrong value anywhere inside one cell (not at its sample point).
            hit = small.copy()
            x = int(20 * 53 + 10)
            hit[4, x, :3] = 255 - hit[4, x, 0]
            self.assertIsNone(ndi.decode_counter(hit))
            # A bottom band that does not mirror the top.
            mirror = small.copy()
            mirror[1080 - 16:1080, 10 * 53:11 * 53, :3] = mirror[0:16, 10 * 53:11 * 53, :3]
            self.assertIsNone(ndi.decode_counter(mirror))

    def test_a_qhd_counter_scaled_to_ten_eighty_decodes(self):
        small = painted(2560, 1440, 0x5a5a5)
        # Nearest-neighbour downscale of a 2560x1440 counter to 1920x1080.
        ys = (np.arange(1080) * 1440 // 1080)
        xs = (np.arange(1920) * 2560 // 1920)
        nearest = small[ys][:, xs]
        self.assertEqual(ndi.decode_counter(nearest), 0x5a5a5)


if __name__ == '__main__':
    unittest.main()

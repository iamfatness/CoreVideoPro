"""Tests for watermark-verdict.py (platform phase 2, Task 12; docs/reference/cvp-licence.md "QA tools").

Every frame is synthetic: a clean picture, and the same picture marked with the
script's own blendI420 (the numpy port of native/src/compositor/OutputWatermark.cpp),
which is pinned here to the core's generated image header and placement. The
video, image and render cases need ffmpeg and ffprobe on PATH and are skipped
without them. numpy and Pillow are required.

Run: python -m unittest discover -s scripts/qa -p test_watermark_verdict.py -v
(pytest collects the same tests.)
"""
import contextlib
import importlib.util
import io
import json
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

import numpy as np

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parent.parent
PNG = REPO / 'native' / 'resources' / 'watermark' / 'trial-watermark.png'
HEADER = REPO / 'native' / 'src' / 'compositor' / 'TrialWatermarkImage.generated.h'


def load(name, file):
    spec = importlib.util.spec_from_file_location(name, HERE / file)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


wv = load('watermark_verdict', 'watermark-verdict.py')
HAVE_FFMPEG = bool(shutil.which('ffmpeg') and shutil.which('ffprobe'))


def picture(width, height, kind='scene'):
    """A clean I420 frame (BT.709 limited range): a moving-picture-like scene, flat black or flat white."""
    if kind == 'black':
        return (np.full((height, width), 16, np.uint8), np.full((height // 2, width // 2), 128, np.uint8),
                np.full((height // 2, width // 2), 128, np.uint8))
    if kind == 'white':
        return (np.full((height, width), 235, np.uint8), np.full((height // 2, width // 2), 128, np.uint8),
                np.full((height // 2, width // 2), 128, np.uint8))
    rng = np.random.default_rng(1234)
    yy, xx = np.mgrid[0:height, 0:width].astype(float)
    y = 126 + 80 * np.sin(xx / 37.0) * np.cos(yy / 23.0) + 20 * np.sin((xx + yy) / 11.0) + rng.normal(0, 4, (height, width))
    cy, cx = np.mgrid[0:height // 2, 0:width // 2].astype(float)
    u = 128 + 40 * np.sin(cx / 19.0)
    v = 128 + 40 * np.cos(cy / 13.0)
    clip = lambda a, lo, hi: np.clip(np.floor(a + 0.5), lo, hi).astype(np.uint8)
    return clip(y, 16, 235), clip(u, 16, 240), clip(v, 16, 240)


def marked(planes, image):
    y, u, v = (p.copy() for p in planes)
    h, w = y.shape
    rect = wv.placement(w, h, image.width, image.height)
    wv.blend_i420(image, rect, y, u, v)
    return y, u, v


def partial_region(image, rw, rh):
    """A rect that half resembles the mark: letters 200, plate 130 (contrast 70), the rest a texture."""
    _, _, letters, plate = wv._masks(image, rw, rh)
    rng = np.random.default_rng(7)
    region = np.clip(120 + rng.normal(0, 20, (rh, rw)), 16, 235)
    region[letters] = 200
    region[plate] = 130
    return region.astype(np.uint8)


def write_y4m(path, frames):
    h, w = frames[0][0].shape
    with open(path, 'wb') as f:
        f.write(f'YUV4MPEG2 W{w} H{h} F30:1 Ip A1:1 C420jpeg XCOLORRANGE=LIMITED\n'.encode())
        for y, u, v in frames:
            f.write(b'FRAME\n')
            f.write(y.tobytes() + u.tobytes() + v.tobytes())


def run(argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        code = wv.main(argv)
    lines = [json.loads(line) for line in out.getvalue().splitlines() if line.strip()]
    return code, lines, err.getvalue()


class CoreEquivalence(unittest.TestCase):
    def test_premultiplied_texels_match_the_core_header(self):
        image = wv.load_watermark(PNG)
        text = HEADER.read_text(encoding='utf-8')
        width = int(re.search(r'kTrialWatermarkWidth\s*=\s*(\d+)', text).group(1))
        height = int(re.search(r'kTrialWatermarkHeight\s*=\s*(\d+)', text).group(1))
        body = text[text.index('kTrialWatermarkBgraPremultiplied'):]
        body = body[body.index('{') + 1:body.index('}')]
        bgra = np.array([int(t, 0) for t in re.findall(r'0x[0-9a-fA-F]+|\d+', body)], dtype=np.uint8)
        self.assertEqual((image.width, image.height), (width, height))
        self.assertTrue(np.array_equal(image.bgra.reshape(-1), bgra), 'premultiplied texels differ from the core header')

    def test_placement_matches_the_core(self):
        # native/tests/OutputWatermarkTest.cpp pins 400x100 at 1080p / 720p / 2160p; the approved image at 1080p is the vcam rect.
        self.assertEqual(wv.placement(1920, 1080, 400, 100), (1920 - 32 - 280, 1080 - 32 - 70, 280, 70))
        self.assertEqual(wv.placement(1280, 720, 400, 100), (1280 - 22 - 184, 720 - 22 - 46, 184, 46))
        self.assertEqual(wv.placement(3840, 2160, 400, 100), (3840 - 64 - 560, 2160 - 64 - 140, 560, 140))
        self.assertEqual(wv.placement(1920, 1080, 590, 156), (1624, 978, 264, 70))
        self.assertIsNone(wv.placement(63, 1080, 590, 156))

    def test_blend_is_premultiplied_over_in_limited_range(self):
        # One opaque white texel and one fully transparent texel, hand-computed through the core's formula.
        image = wv.WatermarkImage(np.array([[[255, 255, 255, 255]]], np.uint8))
        y = np.full((4, 4), 100, np.uint8)
        u = np.full((2, 2), 90, np.uint8)
        v = np.full((2, 2), 160, np.uint8)
        wv.blend_i420(image, (0, 0, 2, 2), y, u, v)
        self.assertTrue((y[:2, :2] == 235).all())
        self.assertTrue((y[2:, :] == 100).all() and (y[:, 2:] == 100).all(), 'pixels outside the rect were written')
        self.assertEqual((u[0, 0], v[0, 0]), (128, 128))
        clear = wv.WatermarkImage(np.zeros((1, 1, 4), np.uint8))
        y2 = np.full((4, 4), 100, np.uint8)
        wv.blend_i420(clear, (0, 0, 2, 2), y2, u.copy(), v.copy())
        self.assertTrue((y2 == 100).all())


class Verdicts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.image = wv.load_watermark(PNG)

    def judge(self, planes):
        return wv.judge_luma(planes[0], self.image)

    def test_marked_and_clean_frames_classified(self):
        for (w, h) in ((1920, 1080), (1280, 720)):
            for kind in ('scene', 'white', 'black'):
                with self.subTest(size=(w, h), background=kind):
                    clean = picture(w, h, kind)
                    self.assertEqual(self.judge(marked(clean, self.image))['verdict'], 'marked')
                    if kind == 'scene':
                        self.assertEqual(self.judge(clean)['verdict'], 'clean')

    def test_black_rect_is_clean_and_flat(self):
        # Fix round 1: a flat rect cannot be the mark, so it is clean, flagged flat (a marked frame on black is still marked, above).
        for kind in ('black', 'white'):
            with self.subTest(background=kind):
                result = self.judge(picture(1920, 1080, kind))
                self.assertEqual(result['verdict'], 'clean')
                self.assertTrue(result['flat'])
        scene = self.judge(picture(1920, 1080, 'scene'))
        self.assertEqual(scene['verdict'], 'clean')
        self.assertFalse(scene['flat'])

    def test_partial_match_is_inconclusive(self):
        y = picture(1920, 1080, 'scene')[0].copy()
        x, top, rw, rh = wv.placement(1920, 1080, self.image.width, self.image.height)
        region = partial_region(self.image, rw, rh)
        y[top:top + rh, x:x + rw] = region
        result = self.judge((y, None, None))
        self.assertEqual(result['verdict'], 'inconclusive', result)
        self.assertIn('partial', result['reason'])

    def test_a_mark_elsewhere_or_shifted_is_not_marked(self):
        clean = picture(1920, 1080, 'scene')
        y, u, v = (p.copy() for p in clean)
        x, top, rw, rh = wv.placement(1920, 1080, self.image.width, self.image.height)
        wv.blend_i420(self.image, (x - 200, top - 200, rw, rh), y, u, v)   # the right image at the wrong place
        self.assertNotEqual(self.judge((y, u, v))['verdict'], 'marked')

    def test_vcam_mapping_is_read_and_a_stale_frame_is_unjudged(self):
        clean = picture(1920, 1080, 'scene')
        y, u, v = marked(clean, self.image)
        uv = np.stack([u, v], axis=-1).reshape(540, 1920)
        payload = y.tobytes() + uv.tobytes()
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / 'vcam-frame.shm'
            path.write_bytes(struct.pack('<IIiiiIQ', 0x43564643, 2, 1920, 1080, 60, len(payload), 41) + payload)
            code, lines, _ = run(['--png', str(PNG), '--expect', 'marked', '--shm-reads', '2', '--shm-interval', '0', str(path)])
            frames = [l for l in lines if 'verdict' in l]
            self.assertEqual(code, 1, 'a frame number that never advances must not pass')
            self.assertEqual([f['verdict'] for f in frames], ['unjudged'])
            self.assertIn('stale', frames[0]['reason'])
            self.assertEqual(frames[0]['frameNumber'], 41)

    def test_ndi_bgra_capture_is_read_with_its_index(self):
        # Packed BGRA as ndi-receive.py --raw writes it, sized by the sibling .ndjson.
        w, h = 1280, 720
        clean = picture(w, h, 'scene')
        frames = []
        for planes in (marked(clean, self.image), marked(clean, self.image)):
            rgb = wv.i420_to_rgb(*planes)
            frames.append(np.concatenate([rgb[..., ::-1], np.full((h, w, 1), 255, np.uint8)], axis=-1))
        with tempfile.TemporaryDirectory() as tmp:
            stem = pathlib.Path(tmp) / 'PC (CoreVideo Pro)'
            pathlib.Path(str(stem) + '.bgra').write_bytes(b''.join(f.tobytes() for f in frames))
            # One index line per frame, as ndi-receive.py writes it.
            pathlib.Path(str(stem) + '.ndjson').write_text(
                ''.join(json.dumps({'index': i, 'width': w, 'height': h, 'fourcc': 'BGRA'}) + '\n' for i in range(2)))
            code, lines, _ = run(['--png', str(PNG), '--expect', 'marked', str(stem) + '.bgra'])
            self.assertEqual(code, 0, lines)
            self.assertEqual(lines[-1]['counts'], {'marked': 2, 'clean': 0, 'cleanFlat': 0, 'inconclusive': 0, 'unjudged': 0})

    def bgra(self, planes):
        h, w = planes[0].shape
        rgb = wv.i420_to_rgb(*planes)
        return np.concatenate([rgb[..., ::-1], np.full((h, w, 1), 255, np.uint8)], axis=-1)

    def test_ndi_bgra_capture_sizes_each_frame_from_its_index(self):
        # Fix round 1: a capture whose size changes mid-run (1080p then 720p) is read frame by frame at each frame's own size.
        big, small = marked(picture(1920, 1080, 'scene'), self.image), marked(picture(1280, 720, 'scene'), self.image)
        with tempfile.TemporaryDirectory() as tmp:
            stem = pathlib.Path(tmp) / 'cap'
            pathlib.Path(str(stem) + '.bgra').write_bytes(self.bgra(big).tobytes() + self.bgra(small).tobytes())
            pathlib.Path(str(stem) + '.ndjson').write_text(
                json.dumps({'index': 0, 'width': 1920, 'height': 1080}) + '\n' + json.dumps({'index': 1, 'width': 1280, 'height': 720}) + '\n')
            code, lines, _ = run(['--png', str(PNG), '--expect', 'marked', str(stem) + '.bgra'])
            self.assertEqual(code, 0, lines)
            self.assertEqual(lines[-1]['counts']['marked'], 2)
            # An index that does not account for every byte is refused loudly, never misjudged.
            pathlib.Path(str(stem) + '.ndjson').write_text(json.dumps({'index': 0, 'width': 1920, 'height': 1080}) + '\n')
            code, lines, _ = run(['--png', str(PNG), '--expect', 'marked', str(stem) + '.bgra'])
            self.assertEqual(code, 2)
            self.assertIn('does not match', lines[-1]['files'][0]['error'])

    def test_a_file_with_no_frames_fails_the_run(self):
        # Fix round 2: a file that decodes to nothing must not hide behind another file that has frames.
        with tempfile.TemporaryDirectory() as tmp:
            good = pathlib.Path(tmp) / 'good.bgra'
            good.write_bytes(self.bgra(marked(picture(1280, 720, 'scene'), self.image)).tobytes())
            pathlib.Path(tmp, 'good.ndjson').write_text(json.dumps({'index': 0, 'width': 1280, 'height': 720}) + '\n')
            empty = pathlib.Path(tmp) / 'empty.bgra'
            empty.write_bytes(b'')
            pathlib.Path(tmp, 'empty.ndjson').write_text('')
            clean = pathlib.Path(tmp) / 'clean.bgra'
            clean.write_bytes(self.bgra(picture(1280, 720, 'scene')).tobytes())
            pathlib.Path(tmp, 'clean.ndjson').write_text(json.dumps({'index': 0, 'width': 1280, 'height': 720}) + '\n')
            for expect, other in (('marked', good), ('clean', clean)):
                with self.subTest(expect=expect):
                    code, lines, _ = run(['--png', str(PNG), '--expect', expect, str(other), str(empty)])
                    self.assertNotEqual(code, 0, lines[-1])
                    self.assertFalse(lines[-1]['pass'])
                    entry = [f for f in lines[-1]['files'] if f['file'].endswith('empty.bgra')][0]
                    self.assertIn('no frames', entry.get('error', ''))

    def key(self, w, h, mark):
        """A straight-alpha NDI graphics key with nothing on it, or with the mark drawn as the core's key pass draws it (premultiplied
        onto the transparent key, published straight)."""
        key = np.zeros((h, w, 4), np.uint8)
        if mark:
            x, top, rw, rh = wv.placement(w, h, self.image.width, self.image.height)
            s = wv.sample(self.image, rw, rh)
            a = s[..., 3]
            straight = np.where(a[..., None] > 0, s[..., :3] * 255.0 / np.maximum(a[..., None], 1e-9), 0.0)
            key[top:top + rh, x:x + rw, :3] = np.clip(np.floor(straight[..., ::-1] + 0.5), 0, 255).astype(np.uint8)
            key[top:top + rh, x:x + rw, 3] = np.clip(np.floor(a + 0.5), 0, 255).astype(np.uint8)
        return key

    def test_a_graphics_key_is_judged_with_key(self):
        # Landing L3 I-1: the NDI key is an output the owner ruled carries the mark. A licensed key is transparent under the mark's
        # corner (a flat rect), which is the clean answer for a key only: --key accepts it; a video file never does.
        w, h = 1280, 720
        with tempfile.TemporaryDirectory() as tmp:
            for name, mark in (('clean-key', False), ('marked-key', True)):
                pathlib.Path(tmp, name + '.bgra').write_bytes(self.key(w, h, mark).tobytes() * 2)
                pathlib.Path(tmp, name + '.ndjson').write_text(
                    ''.join(json.dumps({'index': i, 'width': w, 'height': h}) + '\n' for i in range(2)))
            clean, marked_key = str(pathlib.Path(tmp, 'clean-key.bgra')), str(pathlib.Path(tmp, 'marked-key.bgra'))
            code, lines, _ = run(['--png', str(PNG), '--expect', 'clean', '--quiet-frames', clean])
            self.assertEqual(code, 1, 'a transparent key passed clean without --key')
            code, lines, _ = run(['--png', str(PNG), '--expect', 'clean', '--key', '--quiet-frames', clean])
            self.assertEqual(code, 0, lines[-1])
            self.assertTrue(lines[-1]['key'])
            code, lines, _ = run(['--png', str(PNG), '--expect', 'marked', '--key', '--quiet-frames', marked_key])
            self.assertEqual(code, 0, lines[-1])
            self.assertEqual(lines[-1]['counts']['marked'], 2)
            # A transparent key is never marked, and a marked key never clean.
            self.assertEqual(run(['--png', str(PNG), '--expect', 'marked', '--key', '--quiet-frames', clean])[0], 1)
            self.assertEqual(run(['--png', str(PNG), '--expect', 'clean', '--key', '--quiet-frames', marked_key])[0], 1)

    def test_ndi_receive_sampled_capture_feeds_the_verdict(self):
        # Landing L3 I-1: ndi-receive.py --watermark-every N keeps every Nth frame (<stem>.watermark.bgra with its own index), which
        # this script sizes and judges like any .bgra capture.
        with tempfile.TemporaryDirectory() as tmp:
            stem = pathlib.Path(tmp) / 'PC (CoreVideo Pro).watermark'
            frame = self.bgra(marked(picture(1280, 720, 'scene'), self.image))
            pathlib.Path(str(stem) + '.bgra').write_bytes(frame.tobytes() * 3)
            pathlib.Path(str(stem) + '.ndjson').write_text(
                ''.join(json.dumps({'index': i * 60, 'width': 1280, 'height': 720}) + '\n' for i in range(3)))
            code, lines, _ = run(['--png', str(PNG), '--expect', 'marked', '--quiet-frames', str(stem) + '.bgra'])
            self.assertEqual(code, 0, lines[-1])
            self.assertEqual(lines[-1]['counts']['marked'], 3)

    def test_bgra_with_a_fixed_size_must_divide_the_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = pathlib.Path(tmp) / 'cap.bgra'
            path.write_bytes(self.bgra(marked(picture(1280, 720, 'scene'), self.image)).tobytes() + b'\0' * 100)
            code, lines, _ = run(['--png', str(PNG), '--expect', 'marked', '--size', '1280x720', str(path)])
            self.assertEqual(code, 2)
            self.assertIn('size', lines[-1]['files'][0]['error'])


@unittest.skipUnless(HAVE_FFMPEG, 'ffmpeg and ffprobe are not on PATH')
class Files(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.image = wv.load_watermark(PNG)
        cls.tmp = tempfile.TemporaryDirectory()
        root = pathlib.Path(cls.tmp.name)
        scene = picture(1280, 720, 'scene')
        cls.marked_y4m = root / 'marked.y4m'
        cls.clean_y4m = root / 'clean.y4m'
        write_y4m(cls.marked_y4m, [marked(scene, cls.image)] * 4)
        write_y4m(cls.clean_y4m, [scene] * 4)
        cls.marked_mp4 = root / 'marked.mp4'
        subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', str(cls.marked_y4m), '-c:v', 'libx264', '-crf', '28', '-pix_fmt', 'yuv420p',
                        '-color_range', 'tv', '-colorspace', 'bt709', str(cls.marked_mp4)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_files_judged_against_expect(self):
        code, lines, _ = run(['--png', str(PNG), '--expect', 'marked', str(self.marked_y4m), str(self.marked_mp4)])
        self.assertEqual(code, 0, lines[-1])
        self.assertEqual(lines[-1]['counts']['marked'], 8)
        self.assertTrue(lines[-1]['pass'])
        code, lines, _ = run(['--png', str(PNG), '--expect', 'clean', str(self.clean_y4m)])
        self.assertEqual(code, 0, lines[-1])
        code, lines, _ = run(['--png', str(PNG), '--expect', 'clean', str(self.marked_y4m)])
        self.assertEqual(code, 1)
        self.assertFalse(lines[-1]['pass'])

    def test_clean_needs_a_clean_picture_and_no_partial_match(self):
        root = pathlib.Path(self.tmp.name)
        black = root / 'black.y4m'
        write_y4m(black, [picture(1280, 720, 'black')] * 3)
        code, lines, _ = run(['--png', str(PNG), '--expect', 'clean', str(black)])
        self.assertEqual(code, 1, 'an all-black file passed clean vacuously')
        self.assertEqual(lines[-1]['counts']['cleanFlat'], 3)
        self.assertIn('no clean frame with a picture', lines[-1]['files'][0]['problem'])
        mixed = root / 'mixed.y4m'
        write_y4m(mixed, [picture(1280, 720, 'black')] * 2 + [picture(1280, 720, 'scene')])
        code, lines, _ = run(['--png', str(PNG), '--expect', 'clean', str(mixed)])
        self.assertEqual(code, 0, lines[-1])
        # A partial match fails clean by default, and passes only with --inconclusive allow.
        scene = picture(1280, 720, 'scene')
        y = scene[0].copy()
        x, top, rw, rh = wv.placement(1280, 720, self.image.width, self.image.height)
        y[top:top + rh, x:x + rw] = partial_region(self.image, rw, rh)
        partial = root / 'partial.y4m'
        write_y4m(partial, [(y, scene[1], scene[2]), scene])
        code, lines, _ = run(['--png', str(PNG), '--expect', 'clean', str(partial)])
        self.assertEqual(code, 1)
        self.assertEqual(lines[-1]['counts']['inconclusive'], 1)
        code, lines, _ = run(['--png', str(PNG), '--expect', 'clean', '--inconclusive', 'allow', str(partial)])
        self.assertEqual(code, 0, lines[-1])
        # Any marked frame fails clean.
        write_y4m(root / 'one-marked.y4m', [scene, marked(scene, self.image)])
        code, _, _ = run(['--png', str(PNG), '--expect', 'clean', '--inconclusive', 'allow', str(root / 'one-marked.y4m')])
        self.assertEqual(code, 1)

    def test_a_truncated_file_fails_loudly(self):
        root = pathlib.Path(self.tmp.name)
        full = root / 'full.mp4'
        subprocess.run(['ffmpeg', '-v', 'error', '-y', '-f', 'lavfi', '-i', 'testsrc=size=1280x720:rate=30', '-t', '4', '-c:v', 'libx264',
                        '-crf', '26', '-pix_fmt', 'yuv420p', '-movflags', '+faststart', str(full)], check=True)
        data = full.read_bytes()
        cut = root / 'cut.mp4'
        cut.write_bytes(data[:len(data) * 6 // 10])
        code, lines, _ = run(['--png', str(PNG), '--expect', 'clean', '--quiet-frames', str(cut)])
        self.assertEqual(code, 2, lines[-1])
        self.assertIn('ffmpeg', lines[-1]['files'][0]['error'])
        self.assertGreater(lines[-1]['files'][0]['frames'], 0, 'frames before the damage are still counted')

    def test_every_samples_frames(self):
        code, lines, _ = run(['--png', str(PNG), '--expect', 'marked', '--every', '2', '--quiet-frames', str(self.marked_y4m)])
        self.assertEqual(code, 0)
        self.assertEqual(len(lines), 1)
        self.assertEqual(lines[0]['files'][0]['frames'], 2)

    def test_nothing_judged_is_not_a_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            missing = pathlib.Path(tmp) / 'none.mp4'
            code, lines, _ = run(['--png', str(PNG), '--expect', 'clean', str(missing)])
            self.assertEqual(code, 2)

    def test_render_sample_composites_the_mark(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = pathlib.Path(tmp) / 'scene.png'
            from PIL import Image
            Image.fromarray(wv.i420_to_rgb(*picture(1920, 1080, 'scene'))).save(source)
            for height in (1080, 720):
                out = pathlib.Path(tmp) / f'sample-{height}.png'
                code, lines, _ = run(['--render-sample', str(source), '--out', str(out), '--height', str(height)])
                self.assertEqual(code, 0)
                self.assertTrue(out.exists())
                with Image.open(out) as still:
                    self.assertEqual(still.size, (height * 16 // 9, height))
                # The still, judged as a file, reads marked.
                code, judged, _ = run(['--png', str(PNG), '--expect', 'marked', str(out)])
                self.assertEqual(code, 0, judged[-1])


class RenderWithoutFfmpeg(unittest.TestCase):
    def test_render_sample_without_ffmpeg_is_a_json_error(self):
        original = wv.shutil.which
        wv.shutil.which = lambda name: None
        try:
            code, lines, _ = run(['--render-sample', 'whatever.png', '--out', 'never.png'])
        finally:
            wv.shutil.which = original
        self.assertEqual(code, 2)
        self.assertIn('ffmpeg and ffprobe must be on PATH', lines[-1]['error'])


if __name__ == '__main__':
    unittest.main()

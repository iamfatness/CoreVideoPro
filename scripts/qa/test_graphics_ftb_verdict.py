"""Tests for graphics-ftb-verdict.py and ndi-receive.py (graphics 1.3.0, Task 6.4).

Every frame here is synthetic and generated in the test. No NDI runtime is
needed: the receiver is driven through a fake of its ctypes layer. The video
file case needs ffmpeg and ffprobe on PATH and is skipped without them.
"""
import ctypes
import importlib.util
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = pathlib.Path(__file__).resolve().parent


def load(name, file):
    spec = importlib.util.spec_from_file_location(name, HERE / file)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


ftb = load('graphics_ftb_verdict', 'graphics-ftb-verdict.py')
ndi = load('ndi_receive', 'ndi-receive.py')

W, H = 160, 90          # small frames; the 32 px counter rows still apply
FPS = 60
TICKS = 10_000_000      # NDI timestamps are 100 ns units


def bgra_frame(width=W, height=H, fill=(0, 0, 0, 255), counters=True, box=None, box_color=(255, 255, 255, 255)):
    """One packed BGRA frame. counters paints the top and bottom 32 rows white
    (the Program QA counter bands); box=(x, y, w, h) paints a rectangle."""
    frame = bytearray(bytes(fill) * (width * height))
    if counters:
        white = bytes((255, 255, 255, 255)) * width
        for row in list(range(32)) + list(range(height - 32, height)):
            frame[row * width * 4:(row + 1) * width * 4] = white
    if box:
        x, y, w, h = box
        for row in range(y, y + h):
            start = (row * width + x) * 4
            frame[start:start + w * 4] = bytes(box_color) * w
    return bytes(frame)


def key_frame(width=W, height=H, box=None, alpha=200):
    frame = bytearray(width * height * 4)
    if box:
        x, y, w, h = box
        for row in range(y, y + h):
            start = (row * width + x) * 4
            frame[start:start + w * 4] = bytes((40, 80, 120, alpha)) * w
    return bytes(frame)


def write_capture(directory, stem, frames, fourcc='BGRA', start_seconds=100.0, dropped=0, complete=True, summary=True):
    """Write a capture the way ndi-receive.py does: <stem>.bgra, <stem>.ndjson
    and <stem>.receive.json. frames is a list of packed BGRA byte strings."""
    directory = pathlib.Path(directory)
    with open(directory / f'{stem}.bgra', 'wb') as raw, open(directory / f'{stem}.ndjson', 'w') as index:
        for i, frame in enumerate(frames):
            raw.write(frame)
            stamp = round((start_seconds + i / FPS) * TICKS)
            index.write(json.dumps({'index': i, 'timecode': stamp, 'timestamp': stamp,
                                    'width': W, 'height': H, 'fourcc': fourcc}) + '\n')
    if summary:
        (directory / f'{stem}.receive.json').write_text(json.dumps({
            'schema': ndi.SUMMARY_SCHEMA, 'source': stem, 'frames': len(frames),
            'totalVideoFrames': len(frames) + dropped, 'droppedVideoFrames': dropped,
            'complete': complete, 'error': None if complete else 'stopped'}))
    return str(directory / f'{stem}.bgra')


def intervals(ftb_steady=((101.0, 102.0),), graphic_on=((100.5, 101.0, (20, 40, 60, 14)),), transitions=(), offsets=None):
    doc = {'schema': ftb.INTERVALS_SCHEMA,
           'ftbSteady': [{'start': s, 'end': e} for s, e in ftb_steady],
           'graphicOn': [{'start': s, 'end': e, 'bounds': {'x': b[0], 'y': b[1], 'width': b[2], 'height': b[3]}}
                         for s, e, b in graphic_on],
           'transitions': [{'start': s, 'end': e} for s, e in transitions]}
    if offsets:
        doc['offsets'] = offsets
    return ftb.parse_intervals(doc)


# 180 frames at 60 fps from t=100 s: 0..29 nothing, 30..59 graphic on,
# 60..119 FTB steady, 120..179 nothing.
LOWER_THIRD = (20, 40, 60, 14)


def program_frames(lower_third_at=()):
    frames = []
    for i in range(180):
        if 60 <= i < 120:
            box = LOWER_THIRD if i in lower_third_at else None
            frames.append(bgra_frame(box=box))
        else:
            frames.append(bgra_frame(fill=(90, 120, 150, 255), box=LOWER_THIRD if 30 <= i < 60 else None))
    return frames


def key_frames(alpha_during_ftb_at=(), drop_graphic_at=(), alpha_outside_at=()):
    frames = []
    for i in range(180):
        on = (30 <= i < 60 and i not in drop_graphic_at) or i in alpha_during_ftb_at or i in alpha_outside_at
        frames.append(key_frame(box=LOWER_THIRD if on else None))
    return frames


STANDARD = dict(ftb_steady=((101.0, 102.0),), graphic_on=((100.5, 101.0, LOWER_THIRD),))


class ProgramJudgment(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def test_black_with_counter_rows_passes(self):
        path = write_capture(self.dir, 'program', program_frames(), fourcc='BGRX')
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.PASS, row)
        self.assertEqual(row['framesInFtb'], 60)
        self.assertEqual(row['failedFrames'], 0)

    def test_lower_third_over_black_fails_with_its_frame_index(self):
        path = write_capture(self.dir, 'program', program_frames(lower_third_at={75, 76}))
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.FAIL)
        self.assertEqual(row['failedFrames'], 2)
        self.assertEqual(row['firstFailure']['frame'], 75)
        self.assertEqual(row['failedFrameIndexes'], [75, 76])
        self.assertEqual((row['firstFailure']['x'], row['firstFailure']['y']), (20, 40))
        self.assertIn('frame 75', row['reason'])

    def test_luma_threshold_is_limited_black_plus_two(self):
        # Limited-range Y = 16 + 219/255 * (0.2126 R + 0.7152 G + 0.0722 B).
        self.assertTrue(ftb.bgra_pixel_within_black(0, 0, 0))
        self.assertTrue(ftb.bgra_pixel_within_black(32, 0, 0))   # B=32 -> Y 17.98
        self.assertFalse(ftb.bgra_pixel_within_black(33, 0, 0))  # B=33 -> Y 18.04
        self.assertTrue(ftb.bgra_pixel_within_black(0, 3, 0))    # G=3 -> Y 17.84
        self.assertFalse(ftb.bgra_pixel_within_black(0, 4, 0))   # G=4 -> Y 18.46
        self.assertFalse(ftb.bgra_pixel_within_black(0, 0, 11))  # R=11 -> Y 18.01
        frame = bgra_frame(box=(5, 50, 1, 1), box_color=(0, 4, 0, 255))
        self.assertEqual(ftb.bgra_black_violation(frame, W, H), (5, 50, 18.46))
        self.assertIsNone(ftb.bgra_black_violation(bgra_frame(box=(5, 50, 1, 1), box_color=(32, 0, 0, 255)), W, H))

    def test_counter_rows_are_the_only_exclusion(self):
        # A white pixel on row 32 (just inside) fails; rows 0..31 and H-32.. are excluded.
        self.assertIsNone(ftb.bgra_black_violation(bgra_frame(), W, H))
        self.assertEqual(ftb.bgra_black_violation(bgra_frame(box=(0, 32, 1, 1)), W, H)[:2], (0, 32))
        self.assertEqual(ftb.bgra_black_violation(bgra_frame(box=(W - 1, H - 33, 1, 1)), W, H)[:2], (W - 1, H - 33))

    def test_y_plane_threshold(self):
        plane = bytearray([235] * (W * 32) + [16] * (W * (H - 64)) + [235] * (W * 32))
        self.assertIsNone(ftb.luma_black_violation(bytes(plane), W, H))
        plane[W * 40 + 7] = 18
        self.assertIsNone(ftb.luma_black_violation(bytes(plane), W, H))
        plane[W * 40 + 7] = 19
        self.assertEqual(ftb.luma_black_violation(bytes(plane), W, H), (7, 40, 19))

    def test_missing_output_is_not_judged(self):
        row = ftb.judge_program('Program recording', str(pathlib.Path(self.dir) / 'nope.mp4'), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)
        self.assertIn('missing', row['reason'])
        key = ftb.judge_key(None, intervals(**STANDARD))
        self.assertEqual(key['status'], ftb.NOT_JUDGED)

    def test_receiver_drops_mean_not_judged(self):
        path = write_capture(self.dir, 'program', program_frames(), dropped=3)
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)
        self.assertIn('dropped 3', row['reason'])

    def test_incomplete_or_summaryless_receive_is_not_judged(self):
        path = write_capture(self.dir, 'a', program_frames(), complete=False)
        self.assertEqual(ftb.judge_program('NDI Program', path, intervals(**STANDARD))['status'], ftb.NOT_JUDGED)
        path = write_capture(self.dir, 'b', program_frames(), summary=False)
        self.assertEqual(ftb.judge_program('NDI Program', path, intervals(**STANDARD))['status'], ftb.NOT_JUDGED)

    def test_truncated_capture_is_not_judged(self):
        path = write_capture(self.dir, 'program', program_frames())
        with open(path, 'r+b') as raw:
            raw.truncate(W * H * 4 * 179 + 10)
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)

    def test_window_without_frames_is_not_judged(self):
        path = write_capture(self.dir, 'program', program_frames())
        row = ftb.judge_program('NDI Program', path, intervals(ftb_steady=((101.0, 102.0), (500.0, 501.0)),
                                                             graphic_on=STANDARD['graphic_on']))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)
        self.assertIn('500', row['reason'])

    def test_a_failure_wins_over_an_empty_window(self):
        path = write_capture(self.dir, 'program', program_frames(lower_third_at={61}))
        row = ftb.judge_program('NDI Program', path, intervals(ftb_steady=((101.0, 102.0), (500.0, 501.0)),
                                                             graphic_on=STANDARD['graphic_on']))
        self.assertEqual(row['status'], ftb.FAIL)

    def test_offsets_shift_one_output_onto_the_timeline(self):
        path = write_capture(self.dir, 'program', program_frames(), start_seconds=0.0)
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD, offsets={'NDI Program': 100.0}))
        self.assertEqual((row['status'], row['framesInFtb']), (ftb.PASS, 60))


class KeyJudgment(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def test_key_behaving_passes(self):
        row = ftb.judge_key(write_capture(self.dir, 'key', key_frames()), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.PASS, row)
        self.assertEqual((row['framesInFtb'], row['framesGraphicOn'], row['framesOutside']), (60, 30, 90))

    def test_key_alpha_during_ftb_fails(self):
        row = ftb.judge_key(write_capture(self.dir, 'key', key_frames(alpha_during_ftb_at={90})), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.FAIL)
        self.assertEqual(row['firstFailure']['frame'], 90)
        self.assertEqual(row['firstFailure']['window'], 'ftbSteady')
        self.assertEqual(row['failedFrameIndexes'], [90])

    def test_key_without_graphic_while_on_fails(self):
        row = ftb.judge_key(write_capture(self.dir, 'key', key_frames(drop_graphic_at={45})), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.FAIL)
        self.assertEqual((row['firstFailure']['frame'], row['firstFailure']['window']), (45, 'graphicOn'))

    def test_key_alpha_outside_the_graphic_bounds_does_not_count(self):
        frames = key_frames(drop_graphic_at={45})
        frames[45] = key_frame(box=(100, 70, 10, 5))  # alpha, but not where the graphic is
        row = ftb.judge_key(write_capture(self.dir, 'key', frames), intervals(**STANDARD))
        self.assertEqual((row['status'], row['firstFailure']['frame']), (ftb.FAIL, 45))

    def test_key_alpha_outside_both_windows_fails(self):
        row = ftb.judge_key(write_capture(self.dir, 'key', key_frames(alpha_outside_at={150})), intervals(**STANDARD))
        self.assertEqual((row['status'], row['firstFailure']['frame'], row['firstFailure']['window']),
                         (ftb.FAIL, 150, 'outside'))

    def test_transition_frames_are_counted_not_judged(self):
        frames = key_frames(alpha_outside_at={121, 122})  # an animate-out tail
        row = ftb.judge_key(write_capture(self.dir, 'key', frames),
                            intervals(**STANDARD, transitions=((102.0, 102.06),)))
        self.assertEqual(row['status'], ftb.PASS, row)
        self.assertEqual(row['framesInTransition'], 4)

    def test_ftb_steady_wins_over_an_overlapping_transition(self):
        row = ftb.judge_key(write_capture(self.dir, 'key', key_frames(alpha_during_ftb_at={61})),
                            intervals(**STANDARD, transitions=((100.9, 101.1),)))
        self.assertEqual((row['status'], row['firstFailure']['frame']), (ftb.FAIL, 61))

    def test_key_received_without_alpha_is_not_judged(self):
        row = ftb.judge_key(write_capture(self.dir, 'key', key_frames(), fourcc='BGRX'), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)
        self.assertIn('BGRX', row['reason'])

    def test_key_with_no_graphic_window_is_not_judged(self):
        row = ftb.judge_key(write_capture(self.dir, 'key', key_frames()), intervals(ftb_steady=((101.0, 102.0),), graphic_on=()))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)


class IntervalsAndVerdict(unittest.TestCase):
    def test_bad_intervals_are_rejected(self):
        for doc in ({}, {'schema': 'x', 'ftbSteady': [], 'graphicOn': []},
                    {'schema': ftb.INTERVALS_SCHEMA, 'ftbSteady': [{'start': 2, 'end': 1}], 'graphicOn': []},
                    {'schema': ftb.INTERVALS_SCHEMA, 'ftbSteady': [{'start': 1, 'end': 2}],
                     'graphicOn': [{'start': 0, 'end': 1}]},
                    {'schema': ftb.INTERVALS_SCHEMA, 'ftbSteady': [{'start': 1, 'end': float('nan')}], 'graphicOn': []}):
            with self.assertRaises(ValueError):
                ftb.parse_intervals(doc)

    def test_overall_status(self):
        p, f, n = ({'status': s} for s in (ftb.PASS, ftb.FAIL, ftb.NOT_JUDGED))
        self.assertEqual(ftb.overall([p, p]), ftb.PASS)
        self.assertEqual(ftb.overall([p, n]), ftb.NOT_JUDGED)
        self.assertEqual(ftb.overall([n, f, p]), ftb.FAIL)
        self.assertEqual(ftb.overall([]), ftb.NOT_JUDGED)
        self.assertEqual(ftb.EXIT_CODES, {ftb.PASS: 0, ftb.FAIL: 1, ftb.NOT_JUDGED: 2})


class CommandLine(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = pathlib.Path(self.tmp.name)
        doc = {'schema': ftb.INTERVALS_SCHEMA, 'ftbSteady': [{'start': 101.0, 'end': 102.0}],
               'graphicOn': [{'start': 100.5, 'end': 101.0,
                              'bounds': {'x': 20, 'y': 40, 'width': 60, 'height': 14}}]}
        (self.dir / 'intervals.json').write_text(json.dumps(doc))

    def tearDown(self):
        self.tmp.cleanup()

    def run_cli(self, *extra):
        return subprocess.run([sys.executable, str(HERE / 'graphics-ftb-verdict.py'),
                               '--intervals', str(self.dir / 'intervals.json'), '--out', str(self.dir / 'out'), *extra],
                              capture_output=True, text=True)

    def verdict(self):
        return json.loads((self.dir / 'out' / 'ftb-verdict.json').read_text())

    def test_pass_fail_and_not_judged_exit_codes(self):
        good = write_capture(self.dir, 'program', program_frames())
        bad = write_capture(self.dir, 'bad', program_frames(lower_third_at={70}))
        key = write_capture(self.dir, 'key', key_frames())
        done = self.run_cli('--program', f'NDI Program={good}', '--ndi-key', key)
        self.assertEqual(done.returncode, 0, done.stderr)
        verdict = self.verdict()
        self.assertEqual(verdict['schema'], ftb.VERDICT_SCHEMA)
        self.assertEqual(verdict['overall'], 'PASS')
        self.assertEqual([(r['output'], r['status']) for r in verdict['outputs']],
                         [('NDI Program', 'PASS'), ('NDI key', 'PASS')])

        done = self.run_cli('--program', f'NDI Program={good}', '--program', f'Stream={bad}', '--ndi-key', key)
        self.assertEqual(done.returncode, 1)
        self.assertEqual(self.verdict()['overall'], 'FAIL')

        done = self.run_cli('--program', f'NDI Program={good}', '--program', 'Program recording=' + str(self.dir / 'gone.mp4'),
                            '--ndi-key', key)
        self.assertEqual(done.returncode, 2)
        self.assertEqual(self.verdict()['outputs'][1]['status'], 'NOT JUDGED')

    def test_no_key_or_no_program_is_not_judged(self):
        good = write_capture(self.dir, 'program', program_frames())
        self.assertEqual(self.run_cli('--program', f'NDI Program={good}').returncode, 2)
        self.assertEqual(self.verdict()['outputs'][-1]['output'], 'NDI key')
        key = write_capture(self.dir, 'key', key_frames())
        self.assertEqual(self.run_cli('--ndi-key', key).returncode, 2)

    def test_unreadable_intervals_is_not_judged_with_a_verdict_file(self):
        (self.dir / 'intervals.json').write_text('{not json')
        key = write_capture(self.dir, 'key', key_frames())
        done = self.run_cli('--ndi-key', key, '--program', f'NDI Program={key}')
        self.assertEqual(done.returncode, 2)
        verdict = self.verdict()
        self.assertEqual(verdict['overall'], 'NOT JUDGED')
        self.assertTrue(all(r['status'] == 'NOT JUDGED' for r in verdict['outputs']))


@unittest.skipUnless(shutil.which('ffmpeg') and shutil.which('ffprobe'), 'needs ffmpeg and ffprobe')
class VideoFileJudgment(unittest.TestCase):
    """A decoded recording: Y plane straight from the file, timeline = frame pts."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = pathlib.Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def make(self, name, graphic_in_ftb):
        # 3 s at 60 fps, 320x180: grey, then black from 1 s with 32 px white
        # counter bands; optionally a white box over the black from 2 s.
        path = self.dir / name
        box = "drawbox=x=40:y=80:w=80:h=20:color=white:t=fill:enable='gte(t,2)'," if graphic_in_ftb else ''
        graph = (f"color=c=gray:s=320x180:r=60:d=3,format=yuv420p,"
                 f"drawbox=x=0:y=0:w=320:h=180:color=black:t=fill:enable='gte(t,1)',"
                 f"drawbox=x=0:y=0:w=320:h=32:color=white:t=fill,"
                 f"drawbox=x=0:y=148:w=320:h=32:color=white:t=fill,{box}null")
        subprocess.run(['ffmpeg', '-nostdin', '-v', 'error', '-y', '-f', 'lavfi', '-i', graph,
                        '-c:v', 'libx264', '-qp', '0', '-pix_fmt', 'yuv420p', '-color_range', 'tv', str(path)],
                       check=True)
        return str(path)

    def test_recording_black_passes_and_graphic_fails_at_its_frame(self):
        windows = intervals(ftb_steady=((1.1, 3.0),), graphic_on=((0.0, 1.0, (0, 0, 10, 10)),))
        row = ftb.judge_program('Program recording', self.make('clean.mp4', False), windows)
        self.assertEqual(row['status'], ftb.PASS, row)
        self.assertGreaterEqual(row['framesInFtb'], 113)
        row = ftb.judge_program('Program recording', self.make('graphic.mp4', True), windows)
        self.assertEqual(row['status'], ftb.FAIL, row)
        self.assertEqual(row['firstFailure']['frame'], 120)

    def test_undecodable_file_is_not_judged(self):
        junk = self.dir / 'junk.mp4'
        junk.write_bytes(b'not a video at all' * 100)
        row = ftb.judge_program('Stream', str(junk), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)


class FakeNdi:
    """Stands in for the NDI runtime's ctypes functions."""

    def __init__(self, frames, fourcc='BGRA', stride_pad=0, dropped=0, statuses=()):
        self.frames = list(frames)
        self.fourcc = fourcc
        self.stride_pad = stride_pad
        self.dropped = dropped
        self.statuses = list(statuses)
        self.buffers = {}
        self.freed = 0
        self.created = None
        self.destroyed = False

    def NDIlib_initialize(self):
        return True

    def NDIlib_destroy(self):
        pass

    def NDIlib_recv_create_v3(self, settings):
        s = settings._obj
        self.created = (s.source_to_connect_to.p_ndi_name, s.color_format, s.bandwidth)
        return 1234

    def NDIlib_recv_capture_v3(self, recv, video, audio, metadata, timeout):
        if self.statuses:
            return self.statuses.pop(0)
        if not self.frames:
            return ndi.FRAME_TYPE_NONE
        index, pixels, stamp = self.frames.pop(0)
        stride = W * 4 + self.stride_pad
        padded = b''.join(pixels[r * W * 4:(r + 1) * W * 4] + b'\xee' * self.stride_pad for r in range(H))
        buffer = (ctypes.c_ubyte * len(padded)).from_buffer_copy(padded)
        frame = video._obj
        frame.xres, frame.yres = W, H
        frame.FourCC = int.from_bytes(self.fourcc.encode(), 'little')
        frame.timecode = stamp + 7
        frame.timestamp = stamp
        frame.line_stride_in_bytes = stride
        frame.p_data = ctypes.cast(buffer, ctypes.POINTER(ctypes.c_ubyte))
        self.buffers[ctypes.addressof(buffer)] = buffer
        return ndi.FRAME_TYPE_VIDEO

    def NDIlib_recv_free_video_v2(self, recv, video):
        self.freed += 1

    def NDIlib_recv_get_performance(self, recv, total, dropped):
        total._obj.video_frames = self.freed + self.dropped
        dropped._obj.video_frames = self.dropped

    def NDIlib_recv_destroy(self, recv):
        self.destroyed = True


class StepClock:
    def __init__(self, step=0.01):
        self.now, self.step = 0.0, step

    def __call__(self):
        self.now += self.step
        return self.now


class Receiver(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = pathlib.Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def frames(self, count=5):
        return [(i, key_frame(box=LOWER_THIRD) if i % 2 else key_frame(), (100 * FPS + i) * TICKS // FPS)
                for i in range(count)]

    def test_writes_packed_frames_index_and_summary(self):
        frames = self.frames()
        fake = FakeNdi(frames, stride_pad=8)
        summary = ndi.receive(fake, 'HOST (CoreVideo Pro Key)', str(self.dir), seconds=1.0, clock=StepClock())
        stem = 'HOST (CoreVideo Pro Key)'
        self.assertEqual(fake.created, (stem.encode(), ndi.RECV_COLOR_BGRX_BGRA, ndi.RECV_BANDWIDTH_HIGHEST))
        self.assertEqual((self.dir / f'{stem}.bgra').read_bytes(), b''.join(f[1] for f in frames))
        rows = [json.loads(line) for line in (self.dir / f'{stem}.ndjson').read_text().splitlines()]
        self.assertEqual([r['index'] for r in rows], [0, 1, 2, 3, 4])
        self.assertEqual(rows[2], {'index': 2, 'timecode': frames[2][2] + 7, 'timestamp': frames[2][2],
                                   'width': W, 'height': H, 'fourcc': 'BGRA'})
        on_disk = json.loads((self.dir / f'{stem}.receive.json').read_text())
        self.assertEqual(on_disk, summary)
        self.assertEqual((summary['frames'], summary['droppedVideoFrames'], summary['complete']), (5, 0, True))
        self.assertEqual(fake.freed, 5)
        self.assertTrue(fake.destroyed)

    def test_capture_feeds_the_verdict(self):
        fake = FakeNdi([(i, f, round((100.0 + i / FPS) * TICKS)) for i, f in enumerate(key_frames())])
        ndi.receive(fake, 'key', str(self.dir), seconds=5.0, clock=StepClock())
        row = ftb.judge_key(str(self.dir / 'key.bgra'), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.PASS, row)

    def test_unsafe_name_characters_are_replaced(self):
        self.assertEqual(ndi.file_stem('A:B/C\\D*E?"<>|'), 'A_B_C_D_E_____')

    def test_dropped_frames_are_reported(self):
        summary = ndi.receive(FakeNdi(self.frames(), dropped=2), 'k', str(self.dir), seconds=1.0, clock=StepClock())
        self.assertEqual(summary['droppedVideoFrames'], 2)

    def test_no_frames_is_incomplete(self):
        summary = ndi.receive(FakeNdi([]), 'k', str(self.dir), seconds=0.5, clock=StepClock())
        self.assertFalse(summary['complete'])
        self.assertIn('no video frames', summary['error'])

    def test_unexpected_pixel_format_stops_loudly(self):
        summary = ndi.receive(FakeNdi(self.frames(), fourcc='UYVY'), 'k', str(self.dir), seconds=1.0, clock=StepClock())
        self.assertFalse(summary['complete'])
        self.assertIn('UYVY', summary['error'])

    def test_receive_error_stops_loudly(self):
        summary = ndi.receive(FakeNdi(self.frames(), statuses=[ndi.FRAME_TYPE_ERROR]), 'k', str(self.dir),
                              seconds=1.0, clock=StepClock())
        self.assertFalse(summary['complete'])
        self.assertIn('error', summary['error'])


if __name__ == '__main__':
    unittest.main()

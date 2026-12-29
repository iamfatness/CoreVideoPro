"""Tests for graphics-ftb-verdict.py and ndi-receive.py (graphics 1.3.0, Task 6.4).

Every frame here is synthetic and generated in the test. No NDI runtime is
needed: the receiver is driven through a fake of its ctypes layer. The video
file case needs ffmpeg and ffprobe on PATH and is skipped without them.
"""
import contextlib
import ctypes
import importlib.util
import io
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest
from fractions import Fraction

import numpy as np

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


def write_capture(directory, stem, frames, fourcc='BGRA', start_seconds=100.0, dropped=0, complete=True,
                  summary=True, bounds=None, suffix='.bgra', times=None):
    """Write a capture the way ndi-receive.py --raw does: <stem>.bgra and
    <stem>.ndjson (with the per-frame summaries, computed by the receiver's own
    summarize_frame) and <stem>.receive.json. frames is a list of packed BGRA
    byte strings. Returns the path with `suffix` (.bgra full frames, .ndjson
    summaries)."""
    directory = pathlib.Path(directory)
    boxes = [dict(zip(('x', 'y', 'width', 'height'), LOWER_THIRD))] if bounds is None else bounds
    with open(directory / f'{stem}.bgra', 'wb') as raw, open(directory / f'{stem}.ndjson', 'w') as index:
        for i, frame in enumerate(frames):
            raw.write(frame)
            stamp = round(((start_seconds + i / FPS) if times is None else times[i]) * TICKS)
            line = {'index': i, 'timecode': stamp, 'timestamp': stamp, 'width': W, 'height': H, 'fourcc': fourcc}
            line.update(ndi.summarize_frame(np.frombuffer(frame, dtype=np.uint8).reshape(H, W, 4), boxes))
            index.write(json.dumps(line) + '\n')
    if summary:
        (directory / f'{stem}.receive.json').write_text(json.dumps({
            'schema': ndi.SUMMARY_SCHEMA, 'source': stem, 'frames': len(frames), 'bounds': boxes,
            'totalVideoFrames': len(frames) + dropped, 'droppedVideoFrames': dropped,
            'complete': complete, 'error': None if complete else 'stopped'}))
    return str(directory / f'{stem}{suffix}')


OUTPUT_NAMES = ('NDI Program', 'NDI key', 'Program recording', 'Stream')
FPS_ALL = [{'name': name, 'fps': '60/1'} for name in OUTPUT_NAMES]


def intervals(ftb_steady=((101.0, 102.0),), graphic_on=((100.5, 101.0, (20, 40, 60, 14)),), transitions=(), offsets=None,
              edges=None, outputs=None):
    """Parsed intervals. edges defaults to one edge per window boundary
    (ftbOn/ftbOff, show/hide), standing in for the drill's action times."""
    if edges is None:
        edges = [(s, 'ftbOn') for s, _ in ftb_steady] + [(e, 'ftbOff') for _, e in ftb_steady] +                 [(s, 'show') for s, _, _ in graphic_on] + [(e, 'hide') for _, e, _ in graphic_on]
    doc = {'schema': ftb.INTERVALS_SCHEMA,
           'ftbSteady': [{'start': s, 'end': e} for s, e in ftb_steady],
           'graphicOn': [{'start': s, 'end': e, 'bounds': {'x': b[0], 'y': b[1], 'width': b[2], 'height': b[3]}}
                         for s, e, b in graphic_on],
           'edges': [{'at': at, 'kind': kind} for at, kind in edges],
           'transitions': [dict({'start': t[0], 'end': t[1]}, **({'publishedExitMs': t[2]} if len(t) > 2 else {}))
                           for t in transitions],
           'outputs': FPS_ALL if outputs is None else outputs}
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


class PublishedExitTransitions(unittest.TestCase):
    """Option 1 (#1689 follow-up): a Hide transition sized from the graphic's published exit
    (programExitMs). A layered lower third exits in about 0.75 s; the fixed 0.5 s cap read the
    tail of that exit as alpha with no graphic on air."""
    # Graphic on 100.2..100.8 s (frames 12..47), Hide at 100.8, FTB steady 102.2..119.5 (a judged
    # span long enough that one 1 s transition stays under the 10 % share, as in a real drill).
    WINDOWS = dict(ftb_steady=((102.2, 119.5),), graphic_on=((100.2, 100.8, LOWER_THIRD),))

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def key(self, stem, last_alpha_frame):
        """The key on from frame 12 through last_alpha_frame (the exit runs past Hide at frame 48)."""
        frames = [key_frame(box=LOWER_THIRD if 12 <= i <= last_alpha_frame else None) for i in range(1200)]
        return write_capture(self.dir, stem, frames, suffix='.ndjson')

    def test_the_cap_follows_the_published_exit(self):
        self.assertEqual(ftb.transition_cap({'start': 0, 'end': 1}), 0.5)
        self.assertAlmostEqual(ftb.transition_cap({'start': 0, 'end': 1, 'publishedExitMs': 750}), 1.0)
        self.assertEqual(ftb.transition_cap({'start': 0, 'end': 1, 'publishedExitMs': 100}), 0.5)  # never below the fixed cap
        self.assertAlmostEqual(ftb.transition_cap({'start': 0, 'end': 1, 'publishedExitMs': 2000}), 2.25)  # the full exit, never clamped
        intervals(**self.WINDOWS, transitions=((100.8, 101.75, 750),))      # 0.95 s within 0.75 + 0.25
        with self.assertRaisesRegex(ValueError, 'the cap is 0.5 s'):
            intervals(**self.WINDOWS, transitions=((100.8, 101.75),))      # no published exit: fixed cap
        with self.assertRaisesRegex(ValueError, 'published exit 750 ms'):
            intervals(**self.WINDOWS, transitions=((100.8, 102.0, 750),))  # 1.2 s: over the exit plus margin
        for bad in (0, -5, 2500, True, 'x'):
            with self.assertRaises(ValueError):
                intervals(**self.WINDOWS, transitions=((100.8, 101.0, bad),))

    def test_a_075_s_exit_passes_when_the_snapshot_says_075_s(self):
        # The exit's alpha lasts to 101.55 s (frame 93): 0.75 s after Hide.
        row = ftb.judge_key(self.key('exit', 93), intervals(**self.WINDOWS, transitions=((100.8, 101.8, 750),)))
        self.assertEqual(row['status'], ftb.PASS, row)

    def test_alpha_that_outlasts_the_published_exit_fails(self):
        # Alpha to 102.0 s (frame 120), beyond the 750 ms exit plus its margin (101.8 s).
        row = ftb.judge_key(self.key('late', 120), intervals(**self.WINDOWS, transitions=((100.8, 101.8, 750),)))
        self.assertEqual(row['status'], ftb.FAIL, row)
        self.assertIn('alpha > 0 with no graphic on air', row['reason'])
        # And with no published exit the same 0.75 s exit fails the fixed 0.5 s cap, as the drill saw.
        row = ftb.judge_key(self.key('fixed', 93), intervals(**self.WINDOWS, transitions=((100.8, 101.3),)))
        self.assertEqual(row['status'], ftb.FAIL, row)


class ProgramJudgment(unittest.TestCase):
    SUFFIX = '.bgra'  # full frames; the *Summaries subclasses below rerun every case from the .ndjson

    def capture(self, *args, **kwargs):
        return write_capture(self.dir, *args, suffix=self.SUFFIX, **kwargs)

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def test_black_with_counter_rows_passes(self):
        path = self.capture('program', program_frames(), fourcc='BGRX')
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.PASS, row)
        self.assertEqual(row['framesInFtb'], 60)
        self.assertEqual(row['failedFrames'], 0)

    def test_lower_third_over_black_fails_with_its_frame_index(self):
        path = self.capture('program', program_frames(lower_third_at={75, 76}))
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.FAIL)
        self.assertEqual(row['failedFrames'], 2)
        self.assertEqual(row['firstFailure']['frame'], 75)
        self.assertEqual(row['failedFrameIndexes'], [75, 76])
        if self.SUFFIX == '.bgra':
            self.assertEqual((row['firstFailure']['x'], row['firstFailure']['y']), (20, 40))
        else:
            self.assertEqual((row['firstFailure']['x'], row['firstFailure']['y']), (None, None))
        self.assertEqual(row['firstFailure']['luma'], 235.0)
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
        path = self.capture('program', program_frames(), dropped=3)
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)
        self.assertIn('dropped 3', row['reason'])

    def test_incomplete_or_summaryless_receive_is_not_judged(self):
        path = self.capture('a', program_frames(), complete=False)
        self.assertEqual(ftb.judge_program('NDI Program', path, intervals(**STANDARD))['status'], ftb.NOT_JUDGED)
        path = self.capture('b', program_frames(), summary=False)
        self.assertEqual(ftb.judge_program('NDI Program', path, intervals(**STANDARD))['status'], ftb.NOT_JUDGED)

    def test_truncated_capture_is_not_judged(self):
        path = self.capture('program', program_frames())
        if self.SUFFIX == '.ndjson':
            index = pathlib.Path(path)
            index.write_text(''.join(index.read_text().splitlines(keepends=True)[:-1]))
            self.assertEqual(ftb.judge_program('NDI Program', path, intervals(**STANDARD))['status'], ftb.NOT_JUDGED)
            return
        with open(path, 'r+b') as raw:
            raw.truncate(W * H * 4 * 179 + 10)
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)

    def test_window_without_frames_is_not_judged(self):
        path = self.capture('program', program_frames())
        row = ftb.judge_program('NDI Program', path, intervals(ftb_steady=((101.0, 102.0), (500.0, 501.0)),
                                                             graphic_on=STANDARD['graphic_on']))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)
        self.assertIn('500', row['reason'])

    def test_a_failure_wins_over_an_empty_window(self):
        path = self.capture('program', program_frames(lower_third_at={61}))
        row = ftb.judge_program('NDI Program', path, intervals(ftb_steady=((101.0, 102.0), (500.0, 501.0)),
                                                             graphic_on=STANDARD['graphic_on']))
        self.assertEqual(row['status'], ftb.FAIL)

    def test_offsets_shift_one_output_onto_the_timeline(self):
        path = self.capture('program', program_frames(), start_seconds=0.0)
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD, offsets={'NDI Program': 100.0}))
        self.assertEqual((row['status'], row['framesInFtb']), (ftb.PASS, 60))


class KeyJudgment(unittest.TestCase):
    SUFFIX = '.bgra'  # full frames; the *Summaries subclasses below rerun every case from the .ndjson

    def capture(self, *args, **kwargs):
        return write_capture(self.dir, *args, suffix=self.SUFFIX, **kwargs)

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def test_key_behaving_passes(self):
        row = ftb.judge_key(self.capture('key', key_frames()), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.PASS, row)
        self.assertEqual((row['framesInFtb'], row['framesGraphicOn'], row['framesOutside']), (60, 30, 90))

    def test_key_alpha_during_ftb_fails(self):
        row = ftb.judge_key(self.capture('key', key_frames(alpha_during_ftb_at={90})), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.FAIL)
        self.assertEqual(row['firstFailure']['frame'], 90)
        self.assertEqual(row['firstFailure']['window'], 'ftbSteady')
        self.assertEqual(row['failedFrameIndexes'], [90])

    def test_key_without_graphic_while_on_fails(self):
        row = ftb.judge_key(self.capture('key', key_frames(drop_graphic_at={45})), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.FAIL)
        self.assertEqual((row['firstFailure']['frame'], row['firstFailure']['window']), (45, 'graphicOn'))

    def test_key_alpha_outside_the_graphic_bounds_does_not_count(self):
        frames = key_frames(drop_graphic_at={45})
        frames[45] = key_frame(box=(100, 70, 10, 5))  # alpha, but not where the graphic is
        row = ftb.judge_key(self.capture('key', frames), intervals(**STANDARD))
        self.assertEqual((row['status'], row['firstFailure']['frame']), (ftb.FAIL, 45))

    def test_key_alpha_outside_both_windows_fails(self):
        row = ftb.judge_key(self.capture('key', key_frames(alpha_outside_at={150})), intervals(**STANDARD))
        self.assertEqual((row['status'], row['firstFailure']['frame'], row['firstFailure']['window']),
                         (ftb.FAIL, 150, 'outside'))

    def test_transition_frames_are_counted_not_judged(self):
        frames = key_frames(alpha_outside_at={121, 122})  # an animate-out tail
        row = ftb.judge_key(self.capture('key', frames),
                            intervals(**STANDARD, transitions=((102.0, 102.06),)))
        self.assertEqual(row['status'], ftb.PASS, row)
        self.assertEqual(row['framesInTransition'], 4)

    def test_ftb_steady_wins_over_an_overlapping_transition(self):
        row = ftb.judge_key(self.capture('key', key_frames(alpha_during_ftb_at={61})),
                            intervals(**STANDARD, transitions=((100.95, 101.05),),
                                      edges=((100.95, 'ftbOn'),)))
        self.assertEqual((row['status'], row['firstFailure']['frame']), (ftb.FAIL, 61))

    def test_key_received_without_alpha_is_not_judged(self):
        row = ftb.judge_key(self.capture('key', key_frames(), fourcc='BGRX'), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)
        self.assertIn('BGRX', row['reason'])

    def test_key_with_no_graphic_window_is_not_judged(self):
        row = ftb.judge_key(self.capture('key', key_frames()), intervals(ftb_steady=((101.0, 102.0),), graphic_on=()))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)


class ProgramJudgmentFromSummaries(ProgramJudgment):
    SUFFIX = '.ndjson'


class KeyJudgmentFromSummaries(KeyJudgment):
    SUFFIX = '.ndjson'

    def test_key_bounds_the_receiver_did_not_measure_are_not_judged(self):
        path = self.capture('key', key_frames(), bounds=[{'x': 0, 'y': 0, 'width': 5, 'height': 5}])
        row = ftb.judge_key(path, intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)
        self.assertIn('did not measure', row['reason'])

    def test_summary_without_fields_is_not_judged(self):
        path = pathlib.Path(self.capture('key', key_frames()))
        rows = [json.loads(line) for line in path.read_text().splitlines()]
        path.write_text(''.join(json.dumps({k: v for k, v in r.items() if k != 'maxAlpha'}) + '\n' for r in rows))
        self.assertEqual(ftb.judge_key(str(path), intervals(**STANDARD))['status'], ftb.NOT_JUDGED)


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
                              'bounds': {'x': 20, 'y': 40, 'width': 60, 'height': 14}}],
               'outputs': FPS_ALL}
        (self.dir / 'intervals.json').write_text(json.dumps(doc))
        self.doc = doc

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
        windows = intervals(ftb_steady=((1.1, 2.9),), graphic_on=((0.0, 1.0, (0, 0, 10, 10)),))
        row = ftb.judge_program('Program recording', self.make('clean.mp4', False), windows)
        self.assertEqual(row['status'], ftb.PASS, row)
        self.assertEqual(row['framesInFtb'], 108)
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
        frame.frame_rate_N, frame.frame_rate_D = 60, 1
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

    BOXES = [{'x': 20, 'y': 40, 'width': 60, 'height': 14}, {'x': 0, 'y': 0, 'width': 4, 'height': 4},
             {'x': W + 5, 'y': 0, 'width': 4, 'height': 4}]

    def test_summarises_every_frame_without_raw_by_default(self):
        frames = self.frames()
        fake = FakeNdi(frames, stride_pad=8)  # 0xee padding: must never reach a summary
        stem = 'HOST (CoreVideo Pro Key)'
        summary = ndi.receive(fake, stem, str(self.dir), seconds=1.0, clock=StepClock(), boxes=self.BOXES)
        self.assertEqual(fake.created, (stem.encode(), ndi.RECV_COLOR_BGRX_BGRA, ndi.RECV_BANDWIDTH_HIGHEST))
        self.assertFalse((self.dir / f'{stem}.bgra').exists())
        rows = [json.loads(line) for line in (self.dir / f'{stem}.ndjson').read_text().splitlines()]
        self.assertEqual([r['index'] for r in rows], [0, 1, 2, 3, 4])
        self.assertEqual(rows[1], {'index': 1, 'timecode': frames[1][2] + 7, 'timestamp': frames[1][2],
                                   'width': W, 'height': H, 'fourcc': 'BGRA', 'frameRateN': 60, 'frameRateD': 1,
                                   # key pixel B40 G80 R120 -> weight 2126*120+7152*80+722*40
                                   'maxLumaOutsideCounters': 16 + 219 * (2126 * 120 + 7152 * 80 + 722 * 40) / 2_550_000,
                                   'maxAlpha': 200, 'maxAlphaInBounds': [200, 0, None], 'maxAlphaOutsideBounds': 0,
                                   'qaIdentity': None})  # a key has no Program counter bands
        self.assertEqual(rows[0]['maxLumaOutsideCounters'], 16.0)
        self.assertEqual((rows[0]['maxAlpha'], rows[0]['maxAlphaInBounds']), (0, [0, 0, None]))
        on_disk = json.loads((self.dir / f'{stem}.receive.json').read_text())
        self.assertEqual(on_disk, summary)
        self.assertEqual((summary['frames'], summary['droppedVideoFrames'], summary['complete'], summary['raw']),
                         (5, 0, True, False))
        self.assertEqual(summary['bounds'], self.BOXES)
        self.assertEqual(fake.freed, 5)
        self.assertTrue(fake.destroyed)

    def test_raw_keeps_packed_frames(self):
        frames = self.frames()
        summary = ndi.receive(FakeNdi(frames, stride_pad=8), 'k', str(self.dir), seconds=1.0, clock=StepClock(),
                              raw=True)
        self.assertEqual((self.dir / 'k.bgra').read_bytes(), b''.join(f[1] for f in frames))
        self.assertEqual(summary['rawBytes'], 5 * W * H * 4)

    def test_watermark_every_keeps_every_nth_frame_with_its_own_index(self):
        # Landing L3 I-1: the drill's watermark verdict reads NDI Program and the NDI key from a sampled capture, never the 500 MB/s
        # --raw one: frames 0, N, 2N ... packed into <stem>.watermark.bgra, sized by <stem>.watermark.ndjson. The per-frame summary
        # (<stem>.ndjson) is unchanged.
        frames = self.frames(7)
        summary = ndi.receive(FakeNdi(frames, stride_pad=8), 'k', str(self.dir), seconds=1.0, clock=StepClock(), watermark_every=3)
        self.assertEqual((self.dir / 'k.watermark.bgra').read_bytes(), b''.join(frames[i][1] for i in (0, 3, 6)))
        index = [json.loads(line) for line in (self.dir / 'k.watermark.ndjson').read_text().splitlines()]
        self.assertEqual(index, [{'index': i, 'width': W, 'height': H} for i in (0, 3, 6)])
        self.assertEqual(len((self.dir / 'k.ndjson').read_text().splitlines()), 7)
        self.assertEqual((summary['watermarkEvery'], summary['watermarkFrames']), (3, 3))
        self.assertEqual(summary['watermarkBgra'], str(self.dir / 'k.watermark.bgra'))
        self.assertFalse((self.dir / 'k.bgra').exists())
        # Off by default: no sampled file.
        ndi.receive(FakeNdi(self.frames(2)), 'j', str(self.dir), seconds=1.0, clock=StepClock())
        self.assertFalse((self.dir / 'j.watermark.bgra').exists())

    def test_alpha_outside_bounds_is_measured(self):
        frame = key_frame(box=(100, 70, 3, 2), alpha=9)
        line = ndi.summarize_frame(np.frombuffer(frame, dtype=np.uint8).reshape(H, W, 4), self.BOXES[:1])
        self.assertEqual((line['maxAlpha'], line['maxAlphaInBounds'], line['maxAlphaOutsideBounds']), (9, [0], 9))

    def test_luma_weight_is_exact_at_full_size(self):
        pixels = np.zeros((1080, 1920, 4), dtype=np.uint8)
        pixels[1000, 1919, :3] = (255, 255, 255)
        self.assertEqual(ndi.max_luma_weight(pixels), 2_550_000)
        pixels[1000, 1919, :3] = (33, 0, 0)    # B 33: Y 18.04
        pixels[5, 7, :3] = (0, 3, 0)           # G 3: weight 21456, smaller
        self.assertEqual(ndi.max_luma_weight(pixels), 722 * 33)

    def test_bounds_from_a_list_or_an_intervals_file(self):
        box = {'x': 1, 'y': 2, 'width': 3, 'height': 4}
        self.assertEqual(ndi.parse_bounds(json.dumps([box, box])), [box])
        doc = {'schema': ftb.INTERVALS_SCHEMA, 'ftbSteady': [],
               'graphicOn': [{'start': 0, 'end': 1, 'bounds': box}, {'start': 2, 'end': 3, 'bounds': box}]}
        (self.dir / 'intervals.json').write_text(json.dumps(doc))
        self.assertEqual(ndi.parse_bounds(str(self.dir / 'intervals.json')), [box])
        for bad in ('[{"x": 1}]', '{"ftbSteady": []}', '[{"x": -1, "y": 0, "width": 1, "height": 1}]'):
            with self.assertRaises(ValueError):
                ndi.parse_bounds(bad)

    def test_without_numpy_it_refuses_and_never_writes_raw(self):
        saved = ndi.np
        ndi.np = None
        try:
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
                code = ndi.main(['--source', 'k', '--seconds', '1', '--out', str(self.dir), '--runtime', 'unused.dll'])
            summary = ndi.receive(FakeNdi(self.frames()), 'j', str(self.dir), seconds=1.0, clock=StepClock(), raw=True)
        finally:
            ndi.np = saved
        self.assertEqual(code, 1)
        self.assertIn('numpy', json.loads((self.dir / 'k.receive.json').read_text())['error'])
        self.assertFalse(summary['complete'])
        self.assertIn('numpy', summary['error'])
        self.assertEqual(list(self.dir.glob('*.bgra')), [])

    def test_capture_feeds_the_verdict(self):
        fake = FakeNdi([(i, f, round((100.0 + i / FPS) * TICKS)) for i, f in enumerate(key_frames())])
        ndi.receive(fake, 'key', str(self.dir), seconds=5.0, clock=StepClock(), boxes=self.BOXES[:1])
        row = ftb.judge_key(str(self.dir / 'key.ndjson'), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.PASS, row)

    def test_unsafe_name_characters_are_replaced(self):
        self.assertEqual(ndi.file_stem('A:B/C\\D*E?"<>|'), 'A_B_C_D_E_____')

    def test_summaries_on_workers_are_written_in_capture_order(self):
        # #1689: capture never waits for a summary. Workers finish out of order (the
        # first frames are the slowest); lines, raw and watermark frames still leave in
        # capture order, each with its own frame's measurements.
        import threading
        import time as clock_time
        frames = self.frames(9)
        real = ndi.summarize_line
        lock = threading.Lock()
        started = []

        def slow_first(pixels, boxes):
            with lock:
                order = len(started)
                started.append(order)
            clock_time.sleep(0.02 * max(0, 4 - order))
            return real(pixels, boxes)

        ndi.summarize_line = slow_first
        try:
            summary = ndi.receive(FakeNdi(frames, stride_pad=8), 'k', str(self.dir), seconds=1.0, clock=StepClock(),
                                  boxes=self.BOXES, raw=True, watermark_every=4, workers=4)
        finally:
            ndi.summarize_line = real
        rows = [json.loads(line) for line in (self.dir / 'k.ndjson').read_text().splitlines()]
        self.assertEqual([r['index'] for r in rows], list(range(9)))
        self.assertEqual([r['timestamp'] for r in rows], [f[2] for f in frames])
        self.assertEqual([r['maxAlpha'] for r in rows], [200 if i % 2 else 0 for i in range(9)])
        self.assertEqual((self.dir / 'k.bgra').read_bytes(), b''.join(f[1] for f in frames))
        self.assertEqual((self.dir / 'k.watermark.bgra').read_bytes(), b''.join(frames[i][1] for i in (0, 4, 8)))
        self.assertEqual((summary['frames'], summary['summaryWorkers'], summary['complete']), (9, 4, True))
        self.assertGreater(summary['maxFramesInFlight'], 1)

    def test_frames_in_flight_are_bounded(self):
        saved = ndi.MAX_IN_FLIGHT
        ndi.MAX_IN_FLIGHT = 2
        try:
            summary = ndi.receive(FakeNdi(self.frames(7)), 'k', str(self.dir), seconds=1.0, clock=StepClock(), workers=1)
        finally:
            ndi.MAX_IN_FLIGHT = saved
        self.assertLessEqual(summary['maxFramesInFlight'], 2)
        self.assertEqual(summary['frames'], 7)

    def test_a_summary_error_stops_the_capture_loudly(self):
        real = ndi.summarize_line

        def broken(pixels, boxes):
            raise ValueError('summary broke')

        ndi.summarize_line = broken
        try:
            summary = ndi.receive(FakeNdi(self.frames()), 'k', str(self.dir), seconds=1.0, clock=StepClock())
        finally:
            ndi.summarize_line = real
        self.assertFalse(summary['complete'])
        self.assertIn('summary broke', summary['error'])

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


def without(frames, dropped):
    """Frames with the indexes in `dropped` removed, keeping every other frame's time."""
    kept = [i for i in range(len(frames)) if i not in dropped]
    return [frames[i] for i in kept], [100.0 + i / FPS for i in kept]


class Coverage(unittest.TestCase):
    """I2: a window is judged only when the output covers all of it."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def both(self, stem, frames, **kwargs):
        for suffix in ('.bgra', '.ndjson'):
            yield suffix, write_capture(self.dir, f'{stem}{suffix[1:]}', frames, suffix=suffix, **kwargs)

    def test_program_capture_ending_early_is_not_judged(self):
        for suffix, path in self.both('early', program_frames()[:100]):
            with self.subTest(suffix):
                row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
                self.assertEqual(row['status'], ftb.NOT_JUDGED, row)
                self.assertIn('FTB-steady [101, 102) s', row['reason'])
                self.assertIn('ends at', row['reason'])

    def test_program_capture_starting_late_is_not_judged(self):
        frames, times = without(program_frames(), set(range(0, 65)))
        for suffix, path in self.both('late', frames, times=times):
            with self.subTest(suffix):
                row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
                self.assertEqual(row['status'], ftb.NOT_JUDGED, row)
                self.assertIn('first frame', row['reason'])

    def test_program_interior_hole_is_not_judged(self):
        frames, times = without(program_frames(), set(range(80, 85)))
        for suffix, path in self.both('hole', frames, times=times):
            with self.subTest(suffix):
                row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
                self.assertEqual(row['status'], ftb.NOT_JUDGED, row)
                self.assertIn('gap', row['reason'])
                self.assertIn('FTB-steady [101, 102) s', row['reason'])
                self.assertIn('5 frame(s) missing', row['reason'])

    def test_one_missing_frame_is_not_judged(self):
        frames, times = without(program_frames(), {90})
        for suffix, path in self.both('one', frames, times=times):
            with self.subTest(suffix):
                row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
                self.assertEqual(row['status'], ftb.NOT_JUDGED, row)
                self.assertIn('1 frame(s) missing', row['reason'])

    def test_a_hole_does_not_hide_a_failure(self):
        frames, times = without(program_frames(lower_third_at={70}), set(range(80, 85)))
        path = write_capture(self.dir, 'holefail', frames, times=times, suffix='.ndjson')
        self.assertEqual(ftb.judge_program('NDI Program', path, intervals(**STANDARD))['status'], ftb.FAIL)

    def test_a_repeated_timestamp_is_judged_but_not_counted(self):
        frames = program_frames(lower_third_at={200})
        times = [100.0 + i / FPS for i in range(180)]
        frames.insert(71, frames[70])
        times.insert(71, times[70])
        path = write_capture(self.dir, 'repeat', frames, times=times, suffix='.ndjson')
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.PASS, row)
        self.assertEqual((row['framesInFtb'], row['coverage'][0]['frames'], row['coverage'][0]['repeats']), (61, 60, 1))

    def test_half_rate_frames_are_not_judged(self):
        frames = program_frames()[::2]
        times = [100.0 + i / FPS for i in range(0, 180, 2)]
        path = write_capture(self.dir, 'half', frames, times=times, suffix='.ndjson')
        rows = [json.loads(line) for line in pathlib.Path(path).read_text().splitlines()]
        pathlib.Path(path).write_text(''.join(json.dumps(dict(r, frameRateN=60, frameRateD=1)) + '\n' for r in rows))
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED, row)
        self.assertIn('timestamps run at 30.000 fps', row['reason'])

    def test_key_hole_in_graphic_window_is_not_judged(self):
        frames, times = without(key_frames(), {40})
        for suffix, path in self.both('keyhole', frames, times=times):
            with self.subTest(suffix):
                row = ftb.judge_key(path, intervals(**STANDARD))
                self.assertEqual(row['status'], ftb.NOT_JUDGED, row)
                self.assertIn('graphic-on [100.5, 101) s', row['reason'])

    def test_key_capture_ending_early_is_not_judged(self):
        row = ftb.judge_key(write_capture(self.dir, 'keyearly', key_frames()[:110], suffix='.ndjson'),
                            intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED, row)
        self.assertIn('ends at', row['reason'])


class ExpectedRate(unittest.TestCase):
    """N1: coverage runs on the EXPECTED period; the measured rate must match it within 1 %."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = pathlib.Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def thirty_fps(self, declare=None):
        frames = program_frames()[::2]
        times = [100.0 + i / FPS for i in range(0, 180, 2)]
        path = pathlib.Path(write_capture(self.dir, f'thirty{declare}', frames, times=times, suffix='.ndjson'))
        if declare:
            rows = [json.loads(line) for line in path.read_text().splitlines()]
            path.write_text(''.join(json.dumps(dict(r, frameRateN=declare[0], frameRateD=declare[1])) + '\n'
                                    for r in rows))
        return str(path)

    def test_thirty_fps_capture_judged_against_sixty_is_not_judged(self):
        # Uniform 30 fps, judged by its own period, would have been 30 present frames per 30 expected: a PASS.
        row = ftb.judge_program('NDI Program', self.thirty_fps(), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED, row)
        self.assertIn('timestamps run at 30.000 fps; expected 60', row['reason'])
        row = ftb.judge_program('NDI Program', self.thirty_fps((30, 1)), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED, row)
        self.assertIn('receiver metadata (frameRateN/D) declares 30.000 fps', row['reason'])

    def test_thirty_fps_capture_passes_only_against_an_expected_thirty(self):
        outputs = [{'name': 'NDI Program', 'fps': '30/1'}]
        row = ftb.judge_program('NDI Program', self.thirty_fps((30, 1)), intervals(**STANDARD, outputs=outputs))
        self.assertEqual(row['status'], ftb.PASS, row)
        self.assertEqual(row['coverage'][0]['expected'], 30)

    def test_declared_thirty_with_sixty_fps_timestamps_is_not_judged(self):
        with self.assertRaisesRegex(ftb.NotJudged, r'the container \(r_frame_rate\) declares 30.000 fps'):
            ftb.check_rate(Fraction(60), Fraction(30), 'the container (r_frame_rate)', [i / 60 for i in range(120)])
        self.assertAlmostEqual(ftb.check_rate(Fraction(60), Fraction(60), 'c', [i / 60 for i in range(120)]), 1 / 60)

    def test_rows_disagreeing_on_the_rate_are_not_judged(self):
        path = pathlib.Path(write_capture(self.dir, 'mixed', program_frames(), suffix='.ndjson'))
        rows = [json.loads(line) for line in path.read_text().splitlines()]
        path.write_text(''.join(json.dumps(dict(r, frameRateN=60 if r['index'] < 90 else 30, frameRateD=1)) + '\n'
                                for r in rows))
        row = ftb.judge_program('NDI Program', str(path), intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED, row)
        self.assertIn('disagree on the frame rate: 30/1, 60/1', row['reason'])

    def test_rate_within_one_percent_only(self):
        times = [i / 60 for i in range(120)]
        ftb.check_rate(Fraction(60000, 1001), None, 'c', times)          # 59.94 vs 60: 0.1 %
        with self.assertRaisesRegex(ftb.NotJudged, 'more than 1 % apart'):
            ftb.check_rate(Fraction(59), None, 'c', times)                # 1.7 %

    def test_no_expected_rate_is_not_judged(self):
        path = write_capture(self.dir, 'p', program_frames(), suffix='.ndjson')
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD, outputs=[]))
        self.assertEqual(row['status'], ftb.NOT_JUDGED)
        self.assertIn('no expected frame rate', row['reason'])
        key = write_capture(self.dir, 'k', key_frames(), suffix='.ndjson')
        self.assertIn('no expected frame rate', ftb.judge_key(key, intervals(**STANDARD, outputs=[]))['reason'])

    def test_bad_outputs_entries_are_rejected(self):
        for outputs in ([{'name': 'NDI key', 'fps': 60}], [{'name': 'NDI key', 'fps': '0/1'}],
                        [{'name': 'NDI key', 'fps': 'sixty'}], [{'fps': '60/1'}],
                        [{'name': 'NDI key', 'fps': '60/1'}, {'name': 'NDI key', 'fps': '30/1'}]):
            with self.assertRaises(ValueError):
                intervals(**STANDARD, outputs=outputs)

    def test_any_backwards_step_is_not_judged(self):
        times = [100.0 + i / FPS for i in range(180)]
        times[80], times[81] = times[81], times[80]      # swapped: one step back by a whole period
        path = write_capture(self.dir, 'back', program_frames(), times=times, suffix='.ndjson')
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED, row)  # the 2-period step before it is caught first
        tiny = [100.0 + i / FPS for i in range(180)]
        tiny[81] = tiny[80] - 0.0001                     # far under half a period: no longer a "repeat"
        path = write_capture(self.dir, 'tiny', program_frames(), times=tiny, suffix='.ndjson')
        row = ftb.judge_program('NDI Program', path, intervals(**STANDARD))
        self.assertEqual(row['status'], ftb.NOT_JUDGED, row)
        self.assertIn('goes backwards', row['reason'])

    def test_cli_fps_for_a_single_output_run_only(self):
        doc = {'schema': ftb.INTERVALS_SCHEMA, 'ftbSteady': [{'start': 101.0, 'end': 102.0}],
               'graphicOn': [{'start': 100.5, 'end': 101.0, 'bounds': {'x': 20, 'y': 40, 'width': 60, 'height': 14}}]}
        (self.dir / 'intervals.json').write_text(json.dumps(doc))
        program = write_capture(self.dir, 'program', program_frames(), suffix='.ndjson')
        key = write_capture(self.dir, 'key', key_frames(), suffix='.ndjson')

        def run(*extra):
            done = subprocess.run([sys.executable, str(HERE / 'graphics-ftb-verdict.py'), '--intervals',
                                   str(self.dir / 'intervals.json'), '--out', str(self.dir / 'out'), *extra],
                                  capture_output=True, text=True)
            return done.returncode, json.loads((self.dir / 'out' / 'ftb-verdict.json').read_text())

        code, verdict = run('--ndi-key', key, '--fps', '60/1')
        self.assertEqual(code, 2)  # no Program output given: NOT JUDGED overall, but the key itself passes
        self.assertEqual(verdict['outputs'][-1]['status'], 'PASS', verdict['outputs'][-1])
        code, verdict = run('--ndi-key', key)
        self.assertIn('no expected frame rate', verdict['outputs'][-1]['reason'])
        code, verdict = run('--ndi-key', key, '--program', f'NDI Program={program}', '--fps', '60/1')
        self.assertEqual(code, 2)
        self.assertTrue(all('single output' in r['reason'] for r in verdict['outputs']), verdict['outputs'])

    def test_transition_share_uses_the_judged_span(self):
        edges = [(11.0 + i, 'show') for i in range(19)] + [(900.0, 'hide')]   # a stray far-away edge
        doc = {'schema': ftb.INTERVALS_SCHEMA, 'ftbSteady': [{'start': 40.3, 'end': 70.0}],
               'graphicOn': [{'start': 11.0, 'end': 100.0, 'bounds': {'x': 0, 'y': 0, 'width': 8, 'height': 8}}],
               'edges': [{'at': at, 'kind': kind} for at, kind in edges],
               'transitions': [{'start': 11.0 + i, 'end': 11.5 + i} for i in range(19)]}   # 9.5 s of an 89 s span
        with self.assertRaisesRegex(ValueError, 'over 10% of the 89.000 s judged span'):
            ftb.parse_intervals(doc)


class DottedNames(unittest.TestCase):
    """I1: NDI names keep their dots; siblings come from stripping the known suffix."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = pathlib.Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_dotted_source_through_receiver_and_verdict(self):
        name = 'PC.local (CoreVideo Pro)'
        fake = FakeNdi([(i, f, round((100.0 + i / FPS) * TICKS)) for i, f in enumerate(key_frames())])
        summary = ndi.receive(fake, name, str(self.dir), seconds=10.0, clock=StepClock(0.001),
                              boxes=[dict(zip(('x', 'y', 'width', 'height'), LOWER_THIRD))], raw=True)
        self.assertTrue(summary['complete'], summary)
        self.assertEqual(sorted(p.name for p in self.dir.iterdir()),
                         sorted(f'{name}{s}' for s in ('.bgra', '.ndjson', '.receive.json')))
        # A decoy that Path.with_suffix would have read instead.
        (self.dir / 'PC.receive.json').write_text(json.dumps({'schema': ndi.SUMMARY_SCHEMA, 'complete': False}))
        for suffix in ('.ndjson', '.bgra'):
            with self.subTest(suffix):
                row = ftb.judge_key(str(self.dir / f'{name}{suffix}'), intervals(**STANDARD))
                self.assertEqual(row['status'], ftb.PASS, row)

    def test_capture_files_strip_only_the_known_suffix(self):
        stem, index, summary, raw = ftb.capture_files(str(pathlib.Path('caps') / 'WIN-1.lan (v1.3).ndjson'))
        self.assertEqual((index.name, summary.name, raw.name),
                         ('WIN-1.lan (v1.3).ndjson', 'WIN-1.lan (v1.3).receive.json', 'WIN-1.lan (v1.3).bgra'))
        self.assertEqual(ftb.capture_files(str(pathlib.Path('caps') / 'PC.local (CoreVideo Pro).bgra'))[2].name,
                         'PC.local (CoreVideo Pro).receive.json')


class TransitionCaps(unittest.TestCase):
    """I3: transitions are short, start at a declared edge, and stay under 10 % of the timeline."""

    def doc(self, transitions, edges):
        return {'schema': ftb.INTERVALS_SCHEMA, 'ftbSteady': [{'start': 40.3, 'end': 70.0}],
                'graphicOn': [{'start': 11.0, 'end': 100.0, 'bounds': {'x': 0, 'y': 0, 'width': 8, 'height': 8}}],
                'edges': [{'at': at, 'kind': kind} for at, kind in edges],
                'transitions': [{'start': s, 'end': e} for s, e in transitions]}

    EDGES = ((10.0, 'show'), (40.0, 'ftbOn'), (70.0, 'ftbOff'), (100.0, 'hide'))

    def test_drill_shaped_transitions_are_accepted(self):
        parsed = ftb.parse_intervals(self.doc(((10.0, 10.5), (40.0, 40.3), (70.0, 70.5), (100.0, 100.5)), self.EDGES))
        self.assertEqual((parsed['transitionSeconds'], parsed['judgedSpanSeconds']), (1.8, 89.0))

    def test_long_transition_is_rejected(self):
        with self.assertRaisesRegex(ValueError, 'lasts 0.600 s'):
            ftb.parse_intervals(self.doc(((100.0, 100.6),), self.EDGES))

    def test_transition_without_an_edge_is_rejected(self):
        with self.assertRaisesRegex(ValueError, 'no declared'):
            ftb.parse_intervals(self.doc(((55.0, 55.2),), self.EDGES))
        with self.assertRaisesRegex(ValueError, 'no declared'):
            ftb.parse_intervals(self.doc(((100.002, 100.2),), self.EDGES))

    def test_transitions_over_ten_percent_are_rejected(self):
        edges = [(10.0 + i, 'show') for i in range(20)] + list(self.EDGES)
        transitions = [(10.0 + i, 10.5 + i) for i in range(20)]   # 10 s of a 90 s timeline
        with self.assertRaisesRegex(ValueError, 'over 10%'):
            ftb.parse_intervals(self.doc(transitions, edges))

    def test_bad_edge_kind_and_overlapping_graphics_are_rejected(self):
        with self.assertRaisesRegex(ValueError, 'kind'):
            ftb.parse_intervals(self.doc((), ((10.0, 'cut'),)))
        doc = self.doc((), self.EDGES)
        doc['graphicOn'].append({'start': 50.0, 'end': 120.0, 'bounds': {'x': 0, 'y': 0, 'width': 1, 'height': 1}})
        with self.assertRaisesRegex(ValueError, 'overlap'):
            ftb.parse_intervals(doc)

    def test_capped_file_makes_every_output_not_judged(self):
        with tempfile.TemporaryDirectory() as folder:
            folder = pathlib.Path(folder)
            doc = {'schema': ftb.INTERVALS_SCHEMA, 'ftbSteady': [{'start': 101.0, 'end': 102.0}],
                   'graphicOn': [{'start': 100.5, 'end': 101.0,
                                  'bounds': {'x': 20, 'y': 40, 'width': 60, 'height': 14}}],
                   'edges': [{'at': 100.0, 'kind': 'show'}],
                   # The whole-timeline transition the review warned of: would hide every key check.
                   'transitions': [{'start': 100.0, 'end': 103.0}], 'outputs': FPS_ALL}
            (folder / 'intervals.json').write_text(json.dumps(doc))
            program = write_capture(folder, 'program', program_frames(), suffix='.ndjson')
            key = write_capture(folder, 'key', key_frames(alpha_outside_at={150}), suffix='.ndjson')
            done = subprocess.run([sys.executable, str(HERE / 'graphics-ftb-verdict.py'), '--intervals',
                                   str(folder / 'intervals.json'), '--program', f'NDI Program={program}',
                                   '--ndi-key', key, '--out', str(folder / 'out')], capture_output=True, text=True)
            self.assertEqual(done.returncode, 2, done.stdout + done.stderr)
            verdict = json.loads((folder / 'out' / 'ftb-verdict.json').read_text())
            self.assertEqual(verdict['overall'], 'NOT JUDGED')
            self.assertTrue(all(r['status'] == 'NOT JUDGED' and 'lasts 3.000 s' in r['reason']
                                for r in verdict['outputs']), verdict['outputs'])


class SummaryMatchesFullFrame(unittest.TestCase):
    """One receiver run with --raw writes both the .bgra and the .ndjson; judging
    either must give the identical verdict, frame for frame."""

    COMPARED = ('status', 'framesJudged', 'framesInFtb', 'failedFrames', 'failedFrameIndexes',
                'framesGraphicOn', 'framesOutside', 'framesInTransition')

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = pathlib.Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def capture(self, stem, frames):
        fake = FakeNdi([(i, f, round((100.0 + i / FPS) * TICKS)) for i, f in enumerate(frames)], stride_pad=4)
        summary = ndi.receive(fake, stem, str(self.dir), seconds=10.0, clock=StepClock(0.001),
                              boxes=[dict(zip(('x', 'y', 'width', 'height'), LOWER_THIRD))], raw=True)
        self.assertTrue(summary['complete'], summary)
        return str(self.dir / f'{stem}.bgra'), str(self.dir / f'{stem}.ndjson')

    def assert_same(self, full, summarised):
        for field in self.COMPARED:
            self.assertEqual(full.get(field), summarised.get(field), field)
        first_full, first_summary = full['firstFailure'], summarised['firstFailure']
        self.assertEqual(first_full is None, first_summary is None)
        if first_full:
            self.assertEqual((first_full['frame'], first_full['window']), (first_summary['frame'], first_summary['window']))

    def test_program_single_bad_pixel(self):
        frames = program_frames()
        frames[64] = bgra_frame(box=(W - 1, H - 33, 1, 1), box_color=(0, 4, 0, 255))   # Y 18.46: fails
        frames[65] = bgra_frame(box=(0, 32, 1, 1), box_color=(32, 0, 0, 255))           # Y 17.98: passes
        frames[66] = bgra_frame(box=(80, 45, 1, 1), box_color=(0, 0, 11, 255))          # Y 18.01: fails
        raw, summary = self.capture('program', frames)
        full = ftb.judge_program('NDI Program', raw, intervals(**STANDARD))
        summarised = ftb.judge_program('NDI Program', summary, intervals(**STANDARD))
        self.assertEqual(full['status'], ftb.FAIL)
        self.assertEqual(full['failedFrameIndexes'], [64, 66])
        self.assert_same(full, summarised)

    def test_program_near_threshold_noise(self):
        rng = np.random.default_rng(7)
        frames = program_frames()
        for i in range(60, 120):
            pixels = np.frombuffer(frames[i], dtype=np.uint8).reshape(H, W, 4).copy()
            y, x = int(rng.integers(32, H - 32)), int(rng.integers(0, W))
            channel = int(rng.integers(0, 3))  # one channel just either side of its own limit
            pixels[y, x, channel] = int(rng.integers(*((30, 36), (2, 6), (9, 14))[channel]))
            frames[i] = pixels.tobytes()
        raw, summary = self.capture('noise', frames)
        full = ftb.judge_program('NDI Program', raw, intervals(**STANDARD))
        summarised = ftb.judge_program('NDI Program', summary, intervals(**STANDARD))
        self.assertGreater(full['failedFrames'], 0)
        self.assertLess(full['failedFrames'], 60)
        self.assert_same(full, summarised)

    def test_program_clean_run(self):
        raw, summary = self.capture('clean', program_frames())
        full = ftb.judge_program('NDI Program', raw, intervals(**STANDARD))
        self.assertEqual(full['status'], ftb.PASS)
        self.assert_same(full, ftb.judge_program('NDI Program', summary, intervals(**STANDARD)))

    def test_key_single_alpha_pixels(self):
        frames = key_frames(drop_graphic_at={44})
        frames[44] = key_frame(box=(LOWER_THIRD[0] + LOWER_THIRD[2] - 1, LOWER_THIRD[1], 1, 1), alpha=1)  # on: passes
        frames[45] = key_frame(box=(100, 70, 1, 1), alpha=1)    # alpha only outside the bounds while on: fails
        frames[90] = key_frame(box=(0, 0, 1, 1), alpha=1)       # one alpha 1 pixel under FTB: fails
        frames[150] = key_frame(box=(W - 1, H - 1, 1, 1), alpha=1)  # one pixel with nothing on air: fails
        raw, summary = self.capture('key', frames)
        windows = intervals(**STANDARD, transitions=((102.0, 102.05),))
        full = ftb.judge_key(raw, windows)
        summarised = ftb.judge_key(summary, windows)
        self.assertEqual(full['failedFrameIndexes'], [45, 90, 150])
        self.assert_same(full, summarised)

    def test_key_clean_run(self):
        raw, summary = self.capture('key', key_frames())
        full = ftb.judge_key(raw, intervals(**STANDARD))
        self.assertEqual(full['status'], ftb.PASS)
        self.assert_same(full, ftb.judge_key(summary, intervals(**STANDARD)))



def counter_frame(identity, width=1920, height=1080, picture=(0, 0, 0)):
    """A BGRA frame with the Program QA counter bands the compositor draws
    (drawDeliveryCounter: 36 cells, top light = 1, bottom the inverse, 32 rows)."""
    frame = np.zeros((height, width, 4), dtype=np.uint8)
    frame[:, :, :3] = picture
    frame[:, :, 3] = 255
    cell = (width // 36) & ~1
    for index in range(36):
        bit = True if index in (0, 35) else False if index in (1, 34) else bool(identity >> (index - 2) & 1)
        top, bottom = (255, 0) if bit else (0, 255)
        frame[0:32, index * cell:(index + 1) * cell, :3] = top
        frame[height - 32:height, index * cell:(index + 1) * cell, :3] = bottom
    return frame


class ProgramCounter(unittest.TestCase):
    """qaIdentity: NDI Program joins the per-frame identity judgment (Task 6.5)."""

    def test_decodes_the_frame_number_from_the_bands(self):
        for identity in (0, 1, 123456, 0xFFFFFFFF):
            self.assertEqual(ndi.decode_counter(counter_frame(identity)), identity)

    def test_broken_bands_or_no_bands_decode_to_none(self):
        frame = counter_frame(77)
        frame[16, (1920 // 36 & ~1) // 2, :3] = 128          # cell 0 top centre neither light nor dark
        self.assertIsNone(ndi.decode_counter(frame))
        guard = counter_frame(77)
        cell = (1920 // 36) & ~1
        guard[0:32, 0:cell, :3] = 0                             # guard cell 0 dark on top
        guard[1048:1080, 0:cell, :3] = 255
        self.assertIsNone(ndi.decode_counter(guard))
        self.assertIsNone(ndi.decode_counter(np.zeros((1080, 1920, 4), dtype=np.uint8)))
        self.assertIsNone(ndi.decode_counter(np.zeros((40, 1920, 4), dtype=np.uint8)))

    def test_counter_survives_a_black_picture(self):
        # Fade to black covers the picture, never the counter rows (drawn after every layer).
        self.assertEqual(ndi.decode_counter(counter_frame(4242, picture=(0, 0, 0))), 4242)

    def test_receive_writes_qa_identity_per_frame(self):
        with tempfile.TemporaryDirectory() as directory:
            frames = [(i, counter_frame(500 + i, W, H).tobytes(), (100 * FPS + i) * TICKS // FPS) for i in range(3)]
            summary = ndi.receive(FakeNdi(frames), 'p', directory, seconds=1.0, clock=StepClock())
            rows = [json.loads(line) for line in pathlib.Path(summary['ndjson']).read_text().splitlines()]
            self.assertEqual([r['qaIdentity'] for r in rows], [500, 501, 502])

if __name__ == '__main__':
    unittest.main()

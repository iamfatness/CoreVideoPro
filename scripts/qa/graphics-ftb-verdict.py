"""Per-frame verdict: Fade to black covers graphics on every output, and the NDI
graphics key follows it (graphics 1.3.0, Task 6.4; owner ruling "the fade to
black needs to be over everything").

  python scripts/qa/graphics-ftb-verdict.py --intervals intervals.json
      --program "<name>=<path>" [--program ...] --ndi-key <path> --out <dir>

Writes <out>/ftb-verdict.json (schema graphics-ftb-verdict-v1) with PASS, FAIL
or NOT JUDGED per output. Exit code 0 = PASS, 1 = FAIL, 2 = NOT JUDGED.

(a) Each Program output (recording, stream, virtual camera capture, NDI
    Program): in every FTB-steady window, every pixel outside the top and
    bottom 32 px rows (the Program QA counter bands) is at most limited-range
    black + 2, i.e. Y <= 18. Any frame over it FAILs with its frame index.
(b) The NDI key: alpha is 0 everywhere inside FTB-steady windows; inside
    graphic-on windows that are not FTB-steady, every frame has some alpha > 0
    within the graphic's bounds; outside both (and outside any transition
    window), alpha is 0 everywhere.

Inputs, chosen by file name:
  *.ndjson  an ndi-receive.py capture judged from its per-frame summaries (the
            default capture): maxLumaOutsideCounters, maxAlpha and
            maxAlphaInBounds. The thresholds are the same tests as the
            full-frame path: max Y <= 18 is every pixel Y <= 18, and max alpha
            0 is every alpha 0. The sibling .receive.json is required; the key
            capture must have measured each graphic-on window's bounds.
  *.bgra    an ndi-receive.py --raw capture judged pixel by pixel (debugging;
            the sibling .ndjson and .receive.json are required).
  NDI luma is Y = 16 + 219/255 * (0.2126 R + 0.7152 G + 0.0722 B), exact and
  unrounded; frame time = the sender's NDI timestamp / 1e7 s; the key must have
  arrived as BGRA.
  other     a video file decoded by ffmpeg to yuv420p; the Y plane is judged as
            stored. Frame time = the frame's presentation timestamp (ffprobe
            best_effort_timestamp_time).

intervals.json (schema graphics-ftb-intervals-v1), times in output timeline
seconds, windows half-open [start, end):
  {"schema": "graphics-ftb-intervals-v1",
   "ftbSteady":   [{"start": s, "end": s}, ...],
   "graphicOn":   [{"start": s, "end": s,
                    "bounds": {"x": px, "y": px, "width": px, "height": px}}, ...],
   "transitions": [{"start": s, "end": s}, ...],      optional
   "offsets":     {"<output name>": seconds, ...}}    optional
A frame's timeline second = its frame time + offsets[output name] (default 0).
The key's output name is "NDI key". Transition windows (a graphic animating
in or out, FTB ramping) are counted and not judged for the key; an FTB-steady
window always wins over an overlapping transition. Program outputs are judged
only inside FTB-steady windows.

Never PASS by absence: a missing, undecodable, truncated or partly dropped
output, a window with no frames, or an unreadable intervals file is NOT JUDGED
with the reason. A FAIL found in the frames that were judged is still a FAIL.
"""
import argparse
import json
import math
import pathlib
import shutil
import subprocess
import sys
import tempfile

PASS, FAIL, NOT_JUDGED = 'PASS', 'FAIL', 'NOT JUDGED'
EXIT_CODES = {PASS: 0, FAIL: 1, NOT_JUDGED: 2}
INTERVALS_SCHEMA = 'graphics-ftb-intervals-v1'
VERDICT_SCHEMA = 'graphics-ftb-verdict-v1'
RECEIVE_SUMMARY_SCHEMA = 'ndi-receive-summary-v1'
KEY_OUTPUT = 'NDI key'
COUNTER_ROWS = 32
LIMITED_BLACK_Y = 16
MAX_FTB_Y = LIMITED_BLACK_Y + 2
# Y = 16 + 219 * weight / 2_550_000 with weight = 2126 R + 7152 G + 722 B.
# The exact integer form of Y <= 18 is 219 * weight <= 2 * 2_550_000.
WEIGHT_SCALE = 255 * 10000
_WEIGHT_LIMIT = (MAX_FTB_Y - LIMITED_BLACK_Y) * WEIGHT_SCALE
LISTED_FAILURES = 50
NDI_TICKS_PER_SECOND = 10_000_000
NDI_TIMESTAMP_UNDEFINED = 0x7FFFFFFFFFFFFFFF
SUMMARY_FIELDS = ('maxLumaOutsideCounters', 'maxAlpha', 'maxAlphaInBounds', 'maxAlphaOutsideBounds')


class NotJudged(Exception):
    """The output could not be judged; the message is the reason."""


# ---------------------------------------------------------------- intervals

def _window(entry, where, bounds=False):
    if not isinstance(entry, dict):
        raise ValueError(f'{where}: expected an object')
    start, end = entry.get('start'), entry.get('end')
    for value in (start, end):
        if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
            raise ValueError(f'{where}: start and end must be finite numbers')
    if not start < end:
        raise ValueError(f'{where}: start must be before end')
    window = {'start': float(start), 'end': float(end)}
    if bounds:
        window['bounds'] = parse_box(entry.get('bounds'), where)
    return window


def parse_box(box, where='bounds'):
    if not isinstance(box, dict):
        raise ValueError(f'{where}: graphic bounds are required')
    values = [box.get(k) for k in ('x', 'y', 'width', 'height')]
    if any(isinstance(v, bool) or not isinstance(v, int) for v in values) or values[0] < 0 or values[1] < 0 \
            or values[2] <= 0 or values[3] <= 0:
        raise ValueError(f'{where}: bounds need integer x, y >= 0 and width, height > 0')
    return dict(zip(('x', 'y', 'width', 'height'), values))


def parse_intervals(doc):
    if not isinstance(doc, dict) or doc.get('schema') != INTERVALS_SCHEMA:
        raise ValueError(f'intervals schema must be {INTERVALS_SCHEMA}')
    for key in ('ftbSteady', 'graphicOn'):
        if not isinstance(doc.get(key), list):
            raise ValueError(f'intervals need a {key} list')
    offsets = doc.get('offsets', {})
    if not isinstance(offsets, dict) or any(isinstance(v, bool) or not isinstance(v, (int, float))
                                            or not math.isfinite(v) for v in offsets.values()):
        raise ValueError('offsets must map output names to finite seconds')
    transitions = doc.get('transitions', [])
    if not isinstance(transitions, list):
        raise ValueError('transitions must be a list')
    return {'ftbSteady': [_window(w, f'ftbSteady[{i}]') for i, w in enumerate(doc['ftbSteady'])],
            'graphicOn': [_window(w, f'graphicOn[{i}]', bounds=True) for i, w in enumerate(doc['graphicOn'])],
            'transitions': [_window(w, f'transitions[{i}]') for i, w in enumerate(transitions)],
            'offsets': {str(k): float(v) for k, v in offsets.items()}}


def _inside(windows, t):
    for number, window in enumerate(windows):
        if window['start'] <= t < window['end']:
            return number
    return None


# ---------------------------------------------------------------- pixel tests

def luma_from_weight(weight):
    """Limited-range Y of a BGRA pixel from weight = 2126 R + 7152 G + 722 B (exact)."""
    return LIMITED_BLACK_Y + 219 * weight / WEIGHT_SCALE


def bgra_pixel_within_black(b, g, r):
    return 219 * (2126 * r + 7152 * g + 722 * b) <= _WEIGHT_LIMIT


def summary_luma_within_black(y):
    """The summary test. Y comes from luma_from_weight of an integer weight; no
    integer weight lands on Y = 18 exactly (the limit is weight 23287.67), so this
    agrees with bgra_pixel_within_black for every pixel."""
    return y <= MAX_FTB_Y


def _bgra_luma(b, g, r):
    return round(luma_from_weight(2126 * r + 7152 * g + 722 * b), 2)


def bgra_black_violation(frame, width, height):
    """First pixel (x, y, Y) brighter than black + 2 outside the counter rows, or None."""
    stride = width * 4
    for y in range(COUNTER_ROWS, height - COUNTER_ROWS):
        row = frame[y * stride:(y + 1) * stride]
        # Every channel <= 2 means Y <= 16 + 219/255 * 2 < 18: the fast path for black.
        if max(row[0::4]) <= 2 and max(row[1::4]) <= 2 and max(row[2::4]) <= 2:
            continue
        for x in range(width):
            b, g, r = row[x * 4], row[x * 4 + 1], row[x * 4 + 2]
            if not bgra_pixel_within_black(b, g, r):
                return x, y, _bgra_luma(b, g, r)
    return None


def luma_black_violation(plane, width, height):
    """First pixel (x, y, Y) above Y 18 outside the counter rows in a Y plane, or None."""
    for y in range(COUNTER_ROWS, height - COUNTER_ROWS):
        row = plane[y * width:(y + 1) * width]
        if max(row) <= MAX_FTB_Y:
            continue
        x = next(i for i, value in enumerate(row) if value > MAX_FTB_Y)
        return x, y, row[x]
    return None


def first_alpha(frame, width, height, box=None):
    """First (x, y, alpha) with alpha > 0, in the whole frame or inside box."""
    x0, y0, x1, y1 = 0, 0, width, height
    if box:
        x0, y0 = box['x'], box['y']
        x1, y1 = min(width, x0 + box['width']), min(height, y0 + box['height'])
    stride = width * 4
    for y in range(y0, y1):
        alphas = frame[y * stride + x0 * 4 + 3:y * stride + x1 * 4:4]
        if alphas and max(alphas):
            x = next(i for i, value in enumerate(alphas) if value)
            return x0 + x, y, alphas[x]
    return None


# ---------------------------------------------------------------- per-frame measures
# Each frame reader yields (index, seconds, measure). A measure answers the three
# questions the rules ask, from full pixels or from the receiver's summary, and
# raises NotJudged when it cannot answer.

def _need_picture(width, height):
    if height <= 2 * COUNTER_ROWS:
        raise NotJudged(f'frame is {width}x{height}: no picture between the counter rows')


def _box_on_frame(box, width, height):
    if box['x'] >= width or box['y'] >= height:
        raise NotJudged(f'graphic bounds {box} lie outside the {width}x{height} frame')


class BgraPixels:
    def __init__(self, frame, width, height):
        self.frame, self.width, self.height = frame, width, height

    def black_violation(self):
        _need_picture(self.width, self.height)
        return bgra_black_violation(self.frame, self.width, self.height)

    def alpha_anywhere(self):
        return first_alpha(self.frame, self.width, self.height)

    def alpha_in(self, box):
        _box_on_frame(box, self.width, self.height)
        return first_alpha(self.frame, self.width, self.height, box) is not None


class LumaPlane:
    def __init__(self, plane, width, height):
        self.plane, self.width, self.height = plane, width, height

    def black_violation(self):
        _need_picture(self.width, self.height)
        return luma_black_violation(self.plane, self.width, self.height)


class FrameSummary:
    """The receiver's per-frame maxima; no pixel position is known."""

    def __init__(self, row, boxes):
        self.row, self.boxes = row, boxes

    def black_violation(self):
        y = self.row['maxLumaOutsideCounters']
        if y is None:
            _need_picture(self.row['width'], self.row['height'])
            raise NotJudged('frame has no maxLumaOutsideCounters')
        return None if summary_luma_within_black(y) else (None, None, round(y, 2))

    def alpha_anywhere(self):
        alpha = self.row['maxAlpha']
        return (None, None, alpha) if alpha else None

    def alpha_in(self, box):
        _box_on_frame(box, self.row['width'], self.row['height'])
        if box not in self.boxes:
            raise NotJudged(f'the key capture did not measure graphic bounds {box} (receiver --bounds)')
        value = self.row['maxAlphaInBounds'][self.boxes.index(box)]
        if value is None:
            raise NotJudged(f'the key capture has no alpha for graphic bounds {box}')
        return value > 0


# ---------------------------------------------------------------- frame readers

def _load_capture(path, require_alpha, layout):
    """Validate an ndi-receive.py capture; returns (summary, rows)."""
    path = pathlib.Path(path)
    base = path.with_suffix('')
    index_path, summary_path = base.with_suffix('.ndjson'), base.with_suffix('.receive.json')
    needed = [index_path, summary_path] + ([base.with_suffix('.bgra')] if layout == 'bgra' else [])
    for file in needed:
        if not file.is_file():
            raise NotJudged(f'capture file missing: {file.name}')
    try:
        summary = json.loads(summary_path.read_text(encoding='utf-8'))
        rows = [json.loads(line) for line in index_path.read_text(encoding='utf-8').splitlines() if line.strip()]
    except (OSError, ValueError) as error:
        raise NotJudged(f'capture index unreadable: {error}')
    if summary.get('schema') != RECEIVE_SUMMARY_SCHEMA:
        raise NotJudged(f'receive summary is not {RECEIVE_SUMMARY_SCHEMA}')
    if summary.get('complete') is not True:
        raise NotJudged(f"receiver did not complete: {summary.get('error')}")
    dropped = summary.get('droppedVideoFrames')
    if not isinstance(dropped, int):
        raise NotJudged('receiver dropped-frame count missing')
    if dropped:
        raise NotJudged(f'receiver dropped {dropped} video frames; those frames were never judged')
    if summary.get('frames') != len(rows):
        raise NotJudged(f"receive summary says {summary.get('frames')} frames, index has {len(rows)}")
    for number, row in enumerate(rows):
        if row.get('index') != number:
            raise NotJudged(f'capture index out of order at line {number + 1}')
        width, height, stamp = row.get('width'), row.get('height'), row.get('timestamp')
        if not isinstance(width, int) or not isinstance(height, int) or width <= 0 or height <= 0:
            raise NotJudged(f'frame {number} has no valid size')
        if not isinstance(stamp, int) or stamp == NDI_TIMESTAMP_UNDEFINED:
            raise NotJudged(f'frame {number} has no sender timestamp, so it cannot be placed on the timeline')
        fourcc = row.get('fourcc')
        if fourcc not in ('BGRA', 'BGRX') or (require_alpha and fourcc != 'BGRA'):
            raise NotJudged(f'frame {number} arrived as {fourcc}; ' +
                            ('the key needs BGRA (alpha)' if require_alpha else 'expected BGRA or BGRX'))
        if layout == 'summary' and any(field not in row for field in SUMMARY_FIELDS):
            raise NotJudged(f'frame {number} has no per-frame summary (receiver too old?)')
    return summary, rows


def read_bgra_capture(path, require_alpha=False):
    """Yield (index, seconds, BgraPixels) from an ndi-receive.py --raw capture."""
    _, rows = _load_capture(path, require_alpha, 'bgra')
    raw_path = pathlib.Path(path).with_suffix('.bgra')
    expected_size = sum(row['width'] * row['height'] * 4 for row in rows)
    actual = raw_path.stat().st_size
    if actual != expected_size:
        raise NotJudged(f'capture holds {actual} bytes, its index describes {expected_size}: truncated or mismatched')
    with open(raw_path, 'rb') as raw:
        for row in rows:
            frame = raw.read(row['width'] * row['height'] * 4)
            yield row['index'], row['timestamp'] / NDI_TICKS_PER_SECOND, BgraPixels(frame, row['width'], row['height'])


def read_summary_capture(path, require_alpha=False):
    """Yield (index, seconds, FrameSummary) from an ndi-receive.py capture's summaries."""
    summary, rows = _load_capture(path, require_alpha, 'summary')
    try:
        boxes = [parse_box(box) for box in summary.get('bounds') or []]
    except ValueError as error:
        raise NotJudged(f'receive summary bounds unreadable: {error}')
    for row in rows:
        if len(row['maxAlphaInBounds']) != len(boxes):
            raise NotJudged(f"frame {row['index']} measured {len(row['maxAlphaInBounds'])} boxes, "
                            f'the receive summary lists {len(boxes)}')
        yield row['index'], row['timestamp'] / NDI_TICKS_PER_SECOND, FrameSummary(row, boxes)


def read_video_luma(path, ffmpeg='ffmpeg', ffprobe='ffprobe'):
    """Yield (index, seconds, LumaPlane) from a video file, every decoded frame."""
    if not pathlib.Path(path).is_file():
        raise NotJudged(f'output file missing: {path}')
    if not (shutil.which(ffmpeg) and shutil.which(ffprobe)):
        raise NotJudged('ffmpeg and ffprobe are needed to decode a video output')
    probe = subprocess.run([ffprobe, '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                            'stream=width,height', '-of', 'json', str(path)], capture_output=True, text=True)
    try:
        stream = json.loads(probe.stdout)['streams'][0]
        width, height = int(stream['width']), int(stream['height'])
    except (ValueError, KeyError, IndexError, TypeError):
        raise NotJudged(f'not a decodable video: {probe.stderr.strip()[:300]}')
    times = subprocess.run([ffprobe, '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                            'frame=best_effort_timestamp_time', '-of', 'csv=p=0', str(path)],
                           capture_output=True, text=True)
    if times.returncode or times.stderr.strip():
        raise NotJudged(f'frame timestamps unreadable: {times.stderr.strip()[:300]}')
    try:
        seconds = [float(line.strip().rstrip(',')) for line in times.stdout.splitlines() if line.strip()]
    except ValueError:
        raise NotJudged('a decoded frame has no presentation timestamp')
    luma = width * height
    chroma = 2 * ((width + 1) // 2) * ((height + 1) // 2)
    decoded = 0
    with tempfile.TemporaryFile() as errors:
        process = subprocess.Popen([ffmpeg, '-nostdin', '-v', 'error', '-i', str(path), '-map', '0:v:0', '-an',
                                    '-fps_mode', 'passthrough', '-pix_fmt', 'yuv420p', '-f', 'rawvideo', 'pipe:1'],
                                   stdout=subprocess.PIPE, stderr=errors)
        try:
            while True:
                plane = process.stdout.read(luma)
                if not plane:
                    break
                rest = process.stdout.read(chroma)
                if len(plane) != luma or len(rest) != chroma:
                    raise NotJudged(f'decoder ended inside frame {decoded}')
                if decoded >= len(seconds):
                    raise NotJudged(f'decoder produced more frames than ffprobe timestamped ({len(seconds)})')
                yield decoded, seconds[decoded], LumaPlane(plane, width, height)
                decoded += 1
            code = process.wait(timeout=60)
            errors.seek(0)
            text = errors.read(4096).decode('utf-8', 'replace').strip()
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
            process.stdout.close()
    if code or text:
        raise NotJudged(f'decoder did not complete cleanly: {text[:300] or f"exit {code}"}')
    if decoded != len(seconds):
        raise NotJudged(f'decoded {decoded} frames but ffprobe timestamped {len(seconds)}')


def _frames(path, require_alpha=False):
    suffix = pathlib.Path(path).suffix.lower()
    if suffix == '.ndjson':
        return read_summary_capture(path, require_alpha)
    if suffix == '.bgra':
        return read_bgra_capture(path, require_alpha)
    if require_alpha:
        raise NotJudged('the key is judged from an ndi-receive.py capture (.ndjson, or .bgra with --raw)')
    return read_video_luma(path)


# ---------------------------------------------------------------- rows

def _row(output, kind, path, status, reason=None, **counts):
    row = {'output': output, 'kind': kind, 'path': None if path is None else str(path), 'status': status,
           'reason': reason}
    row.update(counts)
    return row


def _empty_windows(name, windows, counts):
    return [f"{name} [{w['start']:g}, {w['end']:g}) s" for w, n in zip(windows, counts) if n == 0]


def _fail_text(first, count):
    where = f" pixel ({first['x']}, {first['y']})" if first['x'] is not None else ' max'
    return (f"{count} FTB-steady frame(s) show picture over black; first at frame {first['frame']} "
            f"({first['seconds']:g} s),{where} Y={first['luma']} > {MAX_FTB_Y}")


def _key_fail_text(first, count):
    what = {'ftbSteady': 'alpha > 0 during FTB', 'graphicOn': 'no alpha inside the graphic bounds while on air',
            'outside': 'alpha > 0 with no graphic on air'}[first['window']]
    return f"{count} key frame(s) misbehave; first at frame {first['frame']} ({first['seconds']:g} s): {what}"


def judge_program(name, path, intervals):
    """(a): FTB-steady frames of one Program output are black outside the counter rows."""
    base = dict(framesJudged=0, framesInFtb=0, failedFrames=0, failedFrameIndexes=[], firstFailure=None)
    if not intervals['ftbSteady']:
        return _row(name, 'program', path, NOT_JUDGED, 'no FTB-steady window to judge', **base)
    offset = intervals['offsets'].get(name, 0.0)
    per_window = [0] * len(intervals['ftbSteady'])
    failures, first = [], None

    def counts():
        return dict(base, framesInFtb=sum(per_window), failedFrames=len(failures),
                    failedFrameIndexes=failures[:LISTED_FAILURES], firstFailure=first)

    try:
        if path is None or not pathlib.Path(path).is_file():
            raise NotJudged(f'output file missing: {path}')
        for index, seconds, measure in _frames(path):
            base['framesJudged'] += 1
            window = _inside(intervals['ftbSteady'], seconds + offset)
            if window is None:
                continue
            per_window[window] += 1
            violation = measure.black_violation()
            if violation:
                failures.append(index)
                if first is None:
                    first = {'frame': index, 'seconds': round(seconds + offset, 6), 'x': violation[0],
                             'y': violation[1], 'luma': violation[2], 'window': window}
    except NotJudged as reason:
        if failures:
            return _row(name, 'program', path, FAIL, f'{_fail_text(first, len(failures))}; and {reason}', **counts())
        return _row(name, 'program', path, NOT_JUDGED, str(reason), **counts())
    if failures:
        return _row(name, 'program', path, FAIL, _fail_text(first, len(failures)), **counts())
    empty = _empty_windows('FTB-steady', intervals['ftbSteady'], per_window)
    if empty:
        return _row(name, 'program', path, NOT_JUDGED, 'no frames inside ' + ', '.join(empty), **counts())
    return _row(name, 'program', path, PASS, None, **counts())


def judge_key(path, intervals):
    """(b): the NDI graphics key's alpha follows FTB and the graphic windows."""
    base = dict(framesJudged=0, framesInFtb=0, framesGraphicOn=0, framesOutside=0, framesInTransition=0,
                failedFrames=0, failedFrameIndexes=[], firstFailure=None)
    if path is None:
        return _row(KEY_OUTPUT, 'ndi-key', None, NOT_JUDGED, 'no NDI key capture given (--ndi-key)', **base)
    if not intervals['ftbSteady'] or not intervals['graphicOn']:
        return _row(KEY_OUTPUT, 'ndi-key', path, NOT_JUDGED,
                    'the key needs at least one FTB-steady and one graphic-on window', **base)
    offset = intervals['offsets'].get(KEY_OUTPUT, 0.0)
    ftb_counts = [0] * len(intervals['ftbSteady'])
    on_counts = [0] * len(intervals['graphicOn'])
    failures, first = [], None

    def fail(index, t, window, detail):
        nonlocal first
        failures.append(index)
        if first is None:
            first = dict({'frame': index, 'seconds': round(t, 6), 'window': window}, **detail)

    def counts():
        return dict(base, failedFrames=len(failures), failedFrameIndexes=failures[:LISTED_FAILURES],
                    firstFailure=first)

    try:
        if not pathlib.Path(path).is_file():
            raise NotJudged(f'capture file missing: {path}')
        for index, seconds, measure in _frames(path, require_alpha=True):
            base['framesJudged'] += 1
            t = seconds + offset
            in_ftb = _inside(intervals['ftbSteady'], t)
            if in_ftb is not None:
                ftb_counts[in_ftb] += 1
                base['framesInFtb'] += 1
                hit = measure.alpha_anywhere()
                if hit:
                    fail(index, t, 'ftbSteady', {'x': hit[0], 'y': hit[1], 'alpha': hit[2]})
                continue
            if _inside(intervals['transitions'], t) is not None:
                base['framesInTransition'] += 1
                continue
            on = _inside(intervals['graphicOn'], t)
            if on is not None:
                on_counts[on] += 1
                base['framesGraphicOn'] += 1
                box = intervals['graphicOn'][on]['bounds']
                if not measure.alpha_in(box):
                    fail(index, t, 'graphicOn', {'bounds': box})
                continue
            base['framesOutside'] += 1
            hit = measure.alpha_anywhere()
            if hit:
                fail(index, t, 'outside', {'x': hit[0], 'y': hit[1], 'alpha': hit[2]})
    except NotJudged as reason:
        if failures:
            return _row(KEY_OUTPUT, 'ndi-key', path, FAIL, f'{_key_fail_text(first, len(failures))}; and {reason}',
                        **counts())
        return _row(KEY_OUTPUT, 'ndi-key', path, NOT_JUDGED, str(reason), **counts())
    if failures:
        return _row(KEY_OUTPUT, 'ndi-key', path, FAIL, _key_fail_text(first, len(failures)), **counts())
    empty = (_empty_windows('FTB-steady', intervals['ftbSteady'], ftb_counts) +
             _empty_windows('graphic-on', intervals['graphicOn'], on_counts))
    if empty:
        return _row(KEY_OUTPUT, 'ndi-key', path, NOT_JUDGED, 'no judged frames inside ' + ', '.join(empty), **counts())
    if base['framesOutside'] == 0:
        return _row(KEY_OUTPUT, 'ndi-key', path, NOT_JUDGED,
                    'no frames outside FTB and the graphic, so a key stuck on could not be seen', **counts())
    return _row(KEY_OUTPUT, 'ndi-key', path, PASS, None, **counts())


def overall(rows):
    statuses = [row['status'] for row in rows]
    if not statuses:
        return NOT_JUDGED
    if FAIL in statuses:
        return FAIL
    if NOT_JUDGED in statuses:
        return NOT_JUDGED
    return PASS


# ---------------------------------------------------------------- CLI

def _program_arg(text):
    name, sep, path = text.partition('=')
    if not sep or not name.strip() or not path.strip():
        raise argparse.ArgumentTypeError('expected <name>=<path>')
    return name.strip(), path.strip()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--intervals', required=True)
    parser.add_argument('--program', action='append', default=[], type=_program_arg, metavar='NAME=PATH',
                        help='a Program output; repeat for each (recording, stream, vcam, NDI Program .ndjson)')
    parser.add_argument('--ndi-key', default=None, help='the NDI graphics key capture (.ndjson from ndi-receive.py)')
    parser.add_argument('--out', required=True)
    args = parser.parse_args(argv)

    rows, problem = [], None
    try:
        intervals = parse_intervals(json.loads(pathlib.Path(args.intervals).read_text(encoding='utf-8')))
    except (OSError, ValueError) as error:
        intervals, problem = None, f'intervals unreadable: {error}'
    for name, path in args.program:
        if intervals is None:
            rows.append(_row(name, 'program', path, NOT_JUDGED, problem))
        else:
            rows.append(judge_program(name, path, intervals))
    if not args.program:
        rows.append(_row('Program outputs', 'program', None, NOT_JUDGED, 'no Program output given (--program)'))
    if intervals is None:
        rows.append(_row(KEY_OUTPUT, 'ndi-key', args.ndi_key, NOT_JUDGED, problem))
    else:
        rows.append(judge_key(args.ndi_key, intervals))

    verdict = {'schema': VERDICT_SCHEMA, 'overall': overall(rows), 'intervals': str(args.intervals),
               'criteria': {'programMaxLumaInFtb': MAX_FTB_Y, 'counterRowsExcluded': COUNTER_ROWS,
                            'keyAlphaInFtb': 0, 'keyAlphaOutsideGraphic': 0,
                            'keyAlphaInGraphicBounds': '> 0 on every frame'},
               'outputs': rows}
    out = pathlib.Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    (out / 'ftb-verdict.json').write_text(json.dumps(verdict, indent=2), encoding='utf-8')
    for row in rows:
        print(f"{row['status']:<10} {row['output']}" + (f" - {row['reason']}" if row['reason'] else ''))
    print(f"overall {verdict['overall']}")
    return EXIT_CODES[verdict['overall']]


if __name__ == '__main__':
    sys.exit(main())

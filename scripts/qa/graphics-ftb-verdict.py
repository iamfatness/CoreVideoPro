"""Per-frame verdict: Fade to black covers graphics on every output, and the NDI
graphics key follows it (graphics 1.3.0, Task 6.4; owner ruling "the fade to
black needs to be over everything").

  python scripts/qa/graphics-ftb-verdict.py --intervals intervals.json
      --program "<name>=<path>" [--program ...] --ndi-key <path> --out <dir>
      [--fps <rational>]   (only for a run that judges a single output)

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

Coverage (zero tolerance on gaps). A window is judged only when the output's
frames cover all of it:
  - the output has a frame before the window starts and a frame at or after
    it ends (a capture that starts late or ends early is NOT JUDGED);
  - from the last frame before the window to the first frame at or after its
    end, no step between consecutive frames exceeds 1.5 frame periods, i.e.
    not one frame is missing (a missing frame is a 2-period step; the 0.5
    period margin absorbs timestamp jitter only);
  - the window holds at least round(length x frame rate) - 1 distinct frames
    (the -1: a frame within jitter of either edge may land on either side;
    a missing frame is still caught by the step rule);
  - a frame less than half a period after the one before it (a step of 0 up
    to half a period) is a repeat: it is judged, but it never counts as
    present; a backwards step of any size is NOT JUDGED.

Frame rate. Every output needs an EXPECTED rate, an exact rational such as
"60/1" or "60000/1001": outputs[].fps in intervals.json, or --fps for a run
that judges a single output. No expected rate: NOT JUDGED. The measured rate
must be within 1 % of it, or NOT JUDGED:
  - the declared rate, when there is one: the receiver's frameRateN/D (all
    rows must agree) or the video stream's r_frame_rate;
  - always, the median step of the frame timestamps.
Coverage then uses the EXPECTED period, never the capture's own, so a 30 fps
capture of a 60 fps output is never covered.

Inputs, chosen by file name:
  *.ndjson  an ndi-receive.py capture judged from its per-frame summaries (the
            default capture): maxLumaOutsideCounters, maxAlpha and
            maxAlphaInBounds. The thresholds are the same tests as the
            full-frame path: max Y <= 18 is every pixel Y <= 18, and max alpha
            0 is every alpha 0. The sibling .receive.json is required; the key
            capture must have measured each graphic-on window's bounds.
  *.bgra    an ndi-receive.py --raw capture judged pixel by pixel (debugging;
            the sibling .ndjson and .receive.json are required).
            Sibling names come from stripping the known suffix from the full
            file name, so dotted NDI names ("PC.local (CoreVideo Pro)") work.
  NDI luma is Y = 16 + 219/255 * (0.2126 R + 0.7152 G + 0.0722 B), exact and
  unrounded; frame time = the sender's NDI timecode / 1e7 s (the frame's own
  media-clock time since #1688; libNDI's send-time timestamp puts a frame sent
  late after a stall off the frame clock, #1689); the key must have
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
   "edges":       [{"at": s, "kind": "show" | "hide" | "ftbOn" | "ftbOff"}, ...],
   "transitions": [{"start": s, "end": s}, ...],
   "offsets":     {"<output name>": seconds, ...},
   "outputs":     [{"name": "<output name>", "fps": "60/1"}, ...]}
"edges", "transitions", "offsets" and "outputs" are optional, but an output
with no outputs[].fps (and no --fps) is NOT JUDGED. A frame's timeline second
= its frame time + offsets[output name] (default 0); the key's output name is
"NDI key". Windows of one kind must not overlap.

Transitions (a graphic animating in or out, FTB ramping) are key frames that
are counted and not judged. They are capped, and a file that breaks a cap is
invalid, so every output is NOT JUDGED (never PASS):
  - each transition lasts at most 0.5 s (MAX_TRANSITION_SECONDS), unless it carries
    publishedExitMs (the graphic's exit as the core publishes it, programExitMs,
    at most MAX_PUBLISHED_EXIT_SECONDS): then at most that exit plus
    EXIT_MARGIN_SECONDS. The drill never writes a longer exit (it holds the Hide as
    a plan problem instead); a document that does is malformed and refused;
  - each starts at a declared edge (within 1 ms): the Show, Hide, FTB on or
    FTB off action that caused it;
  - all transitions together last at most 10 % (MAX_TRANSITION_SHARE) of the
    judged span: from the first ftbSteady or graphicOn window start to the
    last such window end (edges and transitions do not widen it).
An FTB-steady window always wins over an overlapping transition. Program
outputs are judged only inside FTB-steady windows; transitions never apply
to them.

Never PASS by absence: a missing, undecodable, truncated, partly dropped or
partly covered output, or an invalid intervals file, is NOT JUDGED with the
reason. A FAIL found in the frames that were judged is still a FAIL.
"""
import argparse
import json
import math
import pathlib
import shutil
import statistics
import subprocess
import sys
import tempfile
from fractions import Fraction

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
# #1689: an NDI frame is placed by the timecode its sender stamped (the Program
# frame's media-clock time, the same on the fill and the key), never by libNDI's
# send-time `timestamp`, which moves with every send delay.
NDI_FRAME_TIME = 'timecode'
SUMMARY_FIELDS = ('maxLumaOutsideCounters', 'maxAlpha', 'maxAlphaInBounds', 'maxAlphaOutsideBounds')
CAPTURE_SUFFIXES = ('.ndjson', '.bgra')
EDGE_KINDS = ('show', 'hide', 'ftbOn', 'ftbOff')
MAX_TRANSITION_SECONDS = 0.5
# A Hide transition sized from the graphic's published exit (programExitMs): the exit
# plus this margin (the snapshot trails the render by up to 4 frames on each side, plus
# the request's own latency), and never longer than the absolute cap.
EXIT_MARGIN_SECONDS = 0.25
MAX_PUBLISHED_EXIT_SECONDS = 2.0
MAX_TRANSITION_SHARE = 0.10
EDGE_MATCH_SECONDS = 0.001
RATE_TOLERANCE = 0.01      # measured frame rate within 1 % of the expected rate
MAX_STEP_PERIODS = 1.5     # a single missing frame is a 2-period step
REPEAT_STEP_PERIODS = 0.5  # a step shorter than this is the same slot again


class NotJudged(Exception):
    """The output could not be judged; the message is the reason."""


# ---------------------------------------------------------------- intervals

def _number(value, where):
    if isinstance(value, bool) or not isinstance(value, (int, float)) or not math.isfinite(value):
        raise ValueError(f'{where} must be a finite number')
    return float(value)


def _window(entry, where, bounds=False):
    if not isinstance(entry, dict):
        raise ValueError(f'{where}: expected an object')
    start, end = _number(entry.get('start'), f'{where}.start'), _number(entry.get('end'), f'{where}.end')
    if not start < end:
        raise ValueError(f'{where}: start must be before end')
    window = {'start': start, 'end': end}
    if bounds:
        window['bounds'] = parse_box(entry.get('bounds'), where)
    return window


def _transition(entry, where):
    """A transition window; publishedExitMs, when present, is the graphic's exit as the
    core published it and sets this window's own cap."""
    window = _window(entry, where)
    exit_ms = entry.get('publishedExitMs')
    if exit_ms is not None:
        if isinstance(exit_ms, bool) or not isinstance(exit_ms, (int, float)) or not 0 < exit_ms <= 1000 * MAX_PUBLISHED_EXIT_SECONDS:
            raise ValueError(f'{where}.publishedExitMs: expected a positive exit of at most '
                             f'{MAX_PUBLISHED_EXIT_SECONDS:g} s in ms')
        window['publishedExitMs'] = float(exit_ms)
    return window


def transition_cap(window):
    """This transition's longest allowed length, seconds."""
    if 'publishedExitMs' in window:
        return max(MAX_TRANSITION_SECONDS, window['publishedExitMs'] / 1000 + EXIT_MARGIN_SECONDS)
    return MAX_TRANSITION_SECONDS


def parse_box(box, where='bounds'):
    if not isinstance(box, dict):
        raise ValueError(f'{where}: graphic bounds are required')
    values = [box.get(k) for k in ('x', 'y', 'width', 'height')]
    if any(isinstance(v, bool) or not isinstance(v, int) for v in values) or values[0] < 0 or values[1] < 0 \
            or values[2] <= 0 or values[3] <= 0:
        raise ValueError(f'{where}: bounds need integer x, y >= 0 and width, height > 0')
    return dict(zip(('x', 'y', 'width', 'height'), values))


def _no_overlap(windows, name):
    ordered = sorted(windows, key=lambda w: w['start'])
    for before, after in zip(ordered, ordered[1:]):
        if after['start'] < before['end']:
            raise ValueError(f"{name} windows overlap: [{before['start']:g}, {before['end']:g}) and "
                             f"[{after['start']:g}, {after['end']:g})")


def parse_intervals(doc):
    if not isinstance(doc, dict) or doc.get('schema') != INTERVALS_SCHEMA:
        raise ValueError(f'intervals schema must be {INTERVALS_SCHEMA}')
    for key in ('ftbSteady', 'graphicOn'):
        if not isinstance(doc.get(key), list):
            raise ValueError(f'intervals need a {key} list')
    offsets = doc.get('offsets', {})
    if not isinstance(offsets, dict):
        raise ValueError('offsets must map output names to finite seconds')
    offsets = {str(k): _number(v, f'offsets[{k!r}]') for k, v in offsets.items()}
    for key in ('transitions', 'edges'):
        if not isinstance(doc.get(key, []), list):
            raise ValueError(f'{key} must be a list')
    edges = []
    for number, entry in enumerate(doc.get('edges', [])):
        if not isinstance(entry, dict) or entry.get('kind') not in EDGE_KINDS:
            raise ValueError(f'edges[{number}]: kind must be one of {EDGE_KINDS}')
        edges.append({'at': _number(entry.get('at'), f'edges[{number}].at'), 'kind': entry['kind']})
    if not isinstance(doc.get('outputs', []), list):
        raise ValueError('outputs must be a list')
    fps = {}
    for number, entry in enumerate(doc.get('outputs', [])):
        if not isinstance(entry, dict) or not isinstance(entry.get('name'), str) or not entry['name']:
            raise ValueError(f'outputs[{number}]: needs a name')
        if entry['name'] in fps:
            raise ValueError(f"outputs[{number}]: {entry['name']!r} is listed twice")
        fps[entry['name']] = parse_rate(entry.get('fps'), f'outputs[{number}].fps')
    parsed = {'ftbSteady': [_window(w, f'ftbSteady[{i}]') for i, w in enumerate(doc['ftbSteady'])],
              'graphicOn': [_window(w, f'graphicOn[{i}]', bounds=True) for i, w in enumerate(doc['graphicOn'])],
              'transitions': [_transition(w, f'transitions[{i}]') for i, w in enumerate(doc.get('transitions', []))],
              'edges': edges, 'offsets': offsets, 'fps': fps}
    for key in ('ftbSteady', 'graphicOn'):
        _no_overlap(parsed[key], key)

    # Transition caps: short, caused by a declared edge, and a small share of the timeline.
    judged = parsed['ftbSteady'] + parsed['graphicOn']
    span = (max(w['end'] for w in judged) - min(w['start'] for w in judged)) if judged else 0.0
    total = 0.0
    for number, window in enumerate(parsed['transitions']):
        length = window['end'] - window['start']
        cap = transition_cap(window)
        if length > cap + 1e-9:
            why = (f"its published exit {window['publishedExitMs']:g} ms plus {EXIT_MARGIN_SECONDS:g} s"
                   if 'publishedExitMs' in window else 'the fixed cap')
            raise ValueError(f'transitions[{number}] lasts {length:.3f} s; the cap is {cap:g} s ({why})')
        if not any(abs(edge['at'] - window['start']) <= EDGE_MATCH_SECONDS for edge in edges):
            raise ValueError(f"transitions[{number}] starts at {window['start']:g} s, which is no declared "
                             f"Show, Hide or FTB edge")
        total += length
    if parsed['transitions'] and total > MAX_TRANSITION_SHARE * span + 1e-9:
        raise ValueError(f'transitions total {total:.3f} s, over {MAX_TRANSITION_SHARE:.0%} of the '
                         f'{span:.3f} s judged span')
    parsed['transitionSeconds'] = round(total, 6)
    parsed['judgedSpanSeconds'] = round(span, 6)
    return parsed


def parse_rate(value, where='fps'):
    """An exact positive frame rate from "60/1", "60000/1001" or "60"."""
    if not isinstance(value, str):
        raise ValueError(f'{where} must be a rational string such as "60/1"')
    try:
        rate = Fraction(value.strip())
    except (ValueError, ZeroDivisionError):
        raise ValueError(f'{where} must be a rational string such as "60/1", not {value!r}')
    if rate <= 0:
        raise ValueError(f'{where} must be positive')
    return rate


def _inside(windows, t):
    for number, window in enumerate(windows):
        if window['start'] <= t < window['end']:
            return number
    return None


# ---------------------------------------------------------------- coverage

def window_coverage(times, period, window, name):
    """Raise NotJudged unless the frame times (timeline seconds, capture order)
    cover the whole window; returns the coverage facts otherwise."""
    start, end = window['start'], window['end']
    label = f'{name} [{start:g}, {end:g}) s'
    if not times:
        raise NotJudged(f'no frames, so {label} is not covered')
    before = None
    for i, t in enumerate(times):
        if t < start:
            before = i
        else:
            break
    if before is None:
        raise NotJudged(f'{label} is not covered: the first frame is at {times[0]:.6g} s')
    after = next((i for i in range(before + 1, len(times)) if times[i] >= end), None)
    if after is None:
        raise NotJudged(f'{label} is not covered: the output ends at {times[-1]:.6g} s')
    present, repeats, worst = 0, 0, 0.0
    for i in range(before, after):
        step = times[i + 1] - times[i]
        worst = max(worst, step)
        if step < 0:
            raise NotJudged(f'{label}: frame time goes backwards at {times[i + 1]:.6g} s')
        if step > MAX_STEP_PERIODS * period:
            missing = round(step / period) - 1
            raise NotJudged(f'{label} has a gap: {step * 1000:.1f} ms between frames at {times[i]:.6g} s and '
                            f'{times[i + 1]:.6g} s (about {missing} frame(s) missing)')
        if start <= times[i + 1] < end:
            if step < REPEAT_STEP_PERIODS * period:
                repeats += 1
            else:
                present += 1
    expected = round((end - start) / period)
    if present < expected - 1:
        raise NotJudged(f'{label} holds {present} distinct frames; {expected} expected at '
                        f'{1 / period:.3f} fps')
    return {'window': label, 'frames': present, 'expected': expected, 'repeats': repeats,
            'maxStepMs': round(worst * 1000, 3)}


def _period_from_times(seconds):
    steps = [b - a for a, b in zip(seconds, seconds[1:]) if b > a]
    if not steps:
        raise NotJudged('fewer than two distinct frame times, so the frame rate is unknown')
    return statistics.median(steps)


def _rate_text(rate):
    return f'{float(rate):.3f} fps'


def check_rate(expected, declared, declared_source, times):
    """The expected period, or NotJudged when the declared rate (if any) or the
    timestamps' median rate is not within 1 % of the expected rate."""
    if expected is None:
        raise NotJudged('no expected frame rate for this output (intervals outputs[].fps, or --fps)')
    if declared is not None and abs(declared - expected) > RATE_TOLERANCE * expected:
        raise NotJudged(f'{declared_source} declares {_rate_text(declared)}; expected {expected} '
                        f'({_rate_text(expected)}), more than 1 % apart')
    measured = 1 / _period_from_times(times)
    if abs(measured - float(expected)) > RATE_TOLERANCE * float(expected):
        raise NotJudged(f'frame timestamps run at {measured:.3f} fps; expected {expected} '
                        f'({_rate_text(expected)}), more than 1 % apart')
    return float(1 / expected)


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
# Each output opens to (declared rate, source, frames); frames yields (index, seconds,
# measure). A measure answers the three questions the rules ask, from full
# pixels or from the receiver's summary, and raises NotJudged when it cannot.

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

def capture_files(path):
    """(stem path, .ndjson, .receive.json, .bgra) for an ndi-receive.py capture.
    The known suffix is stripped from the full name: never Path.with_suffix,
    which would cut "PC.local (CoreVideo Pro).ndjson" down to "PC"."""
    path = pathlib.Path(path)
    name = path.name
    for suffix in CAPTURE_SUFFIXES:
        if name.lower().endswith(suffix):
            stem = name[:-len(suffix)]
            break
    else:
        raise NotJudged(f'{name} is not an ndi-receive.py capture ({", ".join(CAPTURE_SUFFIXES)})')
    folder = path.parent
    return (folder / stem, folder / f'{stem}.ndjson', folder / f'{stem}.receive.json', folder / f'{stem}.bgra')


def _capture_rate(rows):
    """The receiver's declared rate (all rows must agree), or None when no row has one."""
    rates = {(row.get('frameRateN'), row.get('frameRateD')) for row in rows}
    if rates == {(None, None)}:
        return None
    if len(rates) != 1:
        shown = ', '.join(sorted(f'{n}/{d}' for n, d in rates))
        raise NotJudged(f'capture rows disagree on the frame rate: {shown}')
    n, d = rates.pop()
    if not (isinstance(n, int) and isinstance(d, int) and n > 0 and d > 0):
        raise NotJudged(f'capture declares an invalid frame rate {n}/{d}')
    return Fraction(n, d)


def _load_capture(path, require_alpha, layout):
    """Validate an ndi-receive.py capture; returns (summary, rows)."""
    _, index_path, summary_path, raw_path = capture_files(path)
    needed = [index_path, summary_path] + ([raw_path] if layout == 'bgra' else [])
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
        width, height, stamp = row.get('width'), row.get('height'), row.get(NDI_FRAME_TIME)
        if not isinstance(width, int) or not isinstance(height, int) or width <= 0 or height <= 0:
            raise NotJudged(f'frame {number} has no valid size')
        if not isinstance(stamp, int) or stamp == NDI_TIMESTAMP_UNDEFINED:
            raise NotJudged(f'frame {number} has no sender timecode, so it cannot be placed on the timeline')
        fourcc = row.get('fourcc')
        if fourcc not in ('BGRA', 'BGRX') or (require_alpha and fourcc != 'BGRA'):
            raise NotJudged(f'frame {number} arrived as {fourcc}; ' +
                            ('the key needs BGRA (alpha)' if require_alpha else 'expected BGRA or BGRX'))
        if layout == 'summary' and any(field not in row for field in SUMMARY_FIELDS):
            raise NotJudged(f'frame {number} has no per-frame summary (receiver too old?)')
    if not rows:
        raise NotJudged('the capture holds no frames')
    return summary, rows


def open_bgra_capture(path, require_alpha=False):
    """(declared rate, its source, frames of (index, seconds, BgraPixels)) from a --raw capture."""
    _, rows = _load_capture(path, require_alpha, 'bgra')
    raw_path = capture_files(path)[3]
    expected_size = sum(row['width'] * row['height'] * 4 for row in rows)
    actual = raw_path.stat().st_size
    if actual != expected_size:
        raise NotJudged(f'capture holds {actual} bytes, its index describes {expected_size}: truncated or mismatched')

    def frames():
        with open(raw_path, 'rb') as raw:
            for row in rows:
                frame = raw.read(row['width'] * row['height'] * 4)
                yield (row['index'], row[NDI_FRAME_TIME] / NDI_TICKS_PER_SECOND,
                       BgraPixels(frame, row['width'], row['height']))
    return _capture_rate(rows), 'receiver metadata (frameRateN/D)', frames()


def open_summary_capture(path, require_alpha=False):
    """(declared rate, its source, frames of (index, seconds, FrameSummary)) from a capture."""
    summary, rows = _load_capture(path, require_alpha, 'summary')
    try:
        boxes = [parse_box(box) for box in summary.get('bounds') or []]
    except ValueError as error:
        raise NotJudged(f'receive summary bounds unreadable: {error}')
    for row in rows:
        if len(row['maxAlphaInBounds']) != len(boxes):
            raise NotJudged(f"frame {row['index']} measured {len(row['maxAlphaInBounds'])} boxes, "
                            f'the receive summary lists {len(boxes)}')

    def frames():
        for row in rows:
            yield row['index'], row[NDI_FRAME_TIME] / NDI_TICKS_PER_SECOND, FrameSummary(row, boxes)
    return _capture_rate(rows), 'receiver metadata (frameRateN/D)', frames()


def open_video(path, ffmpeg='ffmpeg', ffprobe='ffprobe'):
    """(declared rate, its source, frames of (index, seconds, LumaPlane)) from a video file."""
    if not pathlib.Path(path).is_file():
        raise NotJudged(f'output file missing: {path}')
    if not (shutil.which(ffmpeg) and shutil.which(ffprobe)):
        raise NotJudged('ffmpeg and ffprobe are needed to decode a video output')
    probe = subprocess.run([ffprobe, '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                            'stream=width,height,r_frame_rate', '-of', 'json', str(path)],
                           capture_output=True, text=True)
    try:
        stream = json.loads(probe.stdout)['streams'][0]
        width, height = int(stream['width']), int(stream['height'])
    except (ValueError, KeyError, IndexError, TypeError):
        raise NotJudged(f'not a decodable video: {probe.stderr.strip()[:300]}')
    try:
        rate = Fraction(stream.get('r_frame_rate', '0/1'))
    except (ValueError, ZeroDivisionError):
        rate = Fraction(0)
    times = subprocess.run([ffprobe, '-v', 'error', '-select_streams', 'v:0', '-show_entries',
                            'frame=best_effort_timestamp_time', '-of', 'csv=p=0', str(path)],
                           capture_output=True, text=True)
    if times.returncode or times.stderr.strip():
        raise NotJudged(f'frame timestamps unreadable: {times.stderr.strip()[:300]}')
    try:
        seconds = [float(line.strip().rstrip(',')) for line in times.stdout.splitlines() if line.strip()]
    except ValueError:
        raise NotJudged('a decoded frame has no presentation timestamp')
    return (rate if rate > 0 else None), 'the container (r_frame_rate)', \
        _decode_luma(path, ffmpeg, width, height, seconds)


def _decode_luma(path, ffmpeg, width, height, seconds):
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


def open_output(path, require_alpha=False):
    suffix = pathlib.Path(path).suffix.lower()
    if suffix == '.ndjson':
        return open_summary_capture(path, require_alpha)
    if suffix == '.bgra':
        return open_bgra_capture(path, require_alpha)
    if require_alpha:
        raise NotJudged('the key is judged from an ndi-receive.py capture (.ndjson, or .bgra with --raw)')
    return open_video(path)


# ---------------------------------------------------------------- rows

def _row(output, kind, path, status, reason=None, **counts):
    row = {'output': output, 'kind': kind, 'path': None if path is None else str(path), 'status': status,
           'reason': reason}
    row.update(counts)
    return row


def _fail_text(first, count):
    where = f" pixel ({first['x']}, {first['y']})" if first['x'] is not None else ' max'
    return (f"{count} FTB-steady frame(s) show picture over black; first at frame {first['frame']} "
            f"({first['seconds']:g} s),{where} Y={first['luma']} > {MAX_FTB_Y}")


def _key_fail_text(first, count):
    what = {'ftbSteady': 'alpha > 0 during FTB', 'graphicOn': 'no alpha inside the graphic bounds while on air',
            'outside': 'alpha > 0 with no graphic on air'}[first['window']]
    return f"{count} key frame(s) misbehave; first at frame {first['frame']} ({first['seconds']:g} s): {what}"


def _covered(times, period, windows_by_name):
    """Coverage facts for every window, or NotJudged naming the first uncovered one."""
    return [window_coverage(times, period, window, name)
            for name, windows in windows_by_name for window in windows]


def _expected_rate(name, intervals, fps):
    return intervals['fps'].get(name, fps)


def judge_program(name, path, intervals, fps=None):
    """(a): FTB-steady frames of one Program output are black outside the counter rows."""
    base = dict(framesJudged=0, framesInFtb=0, failedFrames=0, failedFrameIndexes=[], firstFailure=None,
                coverage=[])
    if not intervals['ftbSteady']:
        return _row(name, 'program', path, NOT_JUDGED, 'no FTB-steady window to judge', **base)
    if _expected_rate(name, intervals, fps) is None:
        return _row(name, 'program', path, NOT_JUDGED,
                    'no expected frame rate for this output (intervals outputs[].fps, or --fps)', **base)
    offset = intervals['offsets'].get(name, 0.0)
    failures, first, times = [], None, []

    def counts():
        return dict(base, failedFrames=len(failures), failedFrameIndexes=failures[:LISTED_FAILURES], firstFailure=first)

    try:
        if path is None or not pathlib.Path(path).is_file():
            raise NotJudged(f'output file missing: {path}')
        declared, source, frames = open_output(path)
        for index, seconds, measure in frames:
            base['framesJudged'] += 1
            t = seconds + offset
            times.append(t)
            window = _inside(intervals['ftbSteady'], t)
            if window is None:
                continue
            base['framesInFtb'] += 1
            violation = measure.black_violation()
            if violation:
                failures.append(index)
                if first is None:
                    first = {'frame': index, 'seconds': round(t, 6), 'x': violation[0],
                             'y': violation[1], 'luma': violation[2], 'window': window}
        if failures:
            return _row(name, 'program', path, FAIL, _fail_text(first, len(failures)), **counts())
        period = check_rate(_expected_rate(name, intervals, fps), declared, source, times)
        base['coverage'] = _covered(times, period, [('FTB-steady', intervals['ftbSteady'])])
    except NotJudged as reason:
        if failures:
            return _row(name, 'program', path, FAIL, f'{_fail_text(first, len(failures))}; and {reason}', **counts())
        return _row(name, 'program', path, NOT_JUDGED, str(reason), **counts())
    return _row(name, 'program', path, PASS, None, **counts())


def judge_key(path, intervals, fps=None):
    """(b): the NDI graphics key's alpha follows FTB and the graphic windows."""
    base = dict(framesJudged=0, framesInFtb=0, framesGraphicOn=0, framesOutside=0, framesInTransition=0,
                transitionSeconds=intervals.get('transitionSeconds'), failedFrames=0, failedFrameIndexes=[],
                firstFailure=None, coverage=[])
    if path is None:
        return _row(KEY_OUTPUT, 'ndi-key', None, NOT_JUDGED, 'no NDI key capture given (--ndi-key)', **base)
    if not intervals['ftbSteady'] or not intervals['graphicOn']:
        return _row(KEY_OUTPUT, 'ndi-key', path, NOT_JUDGED,
                    'the key needs at least one FTB-steady and one graphic-on window', **base)
    if _expected_rate(KEY_OUTPUT, intervals, fps) is None:
        return _row(KEY_OUTPUT, 'ndi-key', path, NOT_JUDGED,
                    'no expected frame rate for this output (intervals outputs[].fps, or --fps)', **base)
    offset = intervals['offsets'].get(KEY_OUTPUT, 0.0)
    failures, first, times = [], None, []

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
        declared, source, frames = open_output(path, require_alpha=True)
        for index, seconds, measure in frames:
            base['framesJudged'] += 1
            t = seconds + offset
            times.append(t)
            if _inside(intervals['ftbSteady'], t) is not None:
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
                base['framesGraphicOn'] += 1
                box = intervals['graphicOn'][on]['bounds']
                if not measure.alpha_in(box):
                    fail(index, t, 'graphicOn', {'bounds': box})
                continue
            base['framesOutside'] += 1
            hit = measure.alpha_anywhere()
            if hit:
                fail(index, t, 'outside', {'x': hit[0], 'y': hit[1], 'alpha': hit[2]})
        if failures:
            return _row(KEY_OUTPUT, 'ndi-key', path, FAIL, _key_fail_text(first, len(failures)), **counts())
        period = check_rate(_expected_rate(KEY_OUTPUT, intervals, fps), declared, source, times)
        base['coverage'] = _covered(times, period, [('FTB-steady', intervals['ftbSteady']),
                                                    ('graphic-on', intervals['graphicOn'])])
    except NotJudged as reason:
        if failures:
            return _row(KEY_OUTPUT, 'ndi-key', path, FAIL, f'{_key_fail_text(first, len(failures))}; and {reason}',
                        **counts())
        return _row(KEY_OUTPUT, 'ndi-key', path, NOT_JUDGED, str(reason), **counts())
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
    parser.add_argument('--fps', default=None,
                        help='expected frame rate, e.g. 60/1, for a run that judges a single output '
                             '(otherwise give outputs[].fps in the intervals file)')
    args = parser.parse_args(argv)

    rows, problem = [], None
    try:
        intervals = parse_intervals(json.loads(pathlib.Path(args.intervals).read_text(encoding='utf-8')))
    except (OSError, ValueError) as error:
        intervals, problem = None, f'intervals invalid: {error}'
    fps = None
    if args.fps is not None and problem is None:
        outputs = len(args.program) + (args.ndi_key is not None)
        try:
            fps = parse_rate(args.fps, '--fps')
        except ValueError as error:
            problem = str(error)
        if outputs != 1:
            problem = f'--fps applies only to a run that judges a single output; this run names {outputs}'
        if problem:
            intervals = None
    for name, path in args.program:
        if intervals is None:
            rows.append(_row(name, 'program', path, NOT_JUDGED, problem))
        else:
            rows.append(judge_program(name, path, intervals, fps))
    if not args.program:
        rows.append(_row('Program outputs', 'program', None, NOT_JUDGED, 'no Program output given (--program)'))
    if intervals is None:
        rows.append(_row(KEY_OUTPUT, 'ndi-key', args.ndi_key, NOT_JUDGED, problem))
    else:
        rows.append(judge_key(args.ndi_key, intervals, fps))

    verdict = {'schema': VERDICT_SCHEMA, 'overall': overall(rows), 'intervals': str(args.intervals),
               'intervalsProblem': problem,
               'transitionSeconds': None if intervals is None else intervals['transitionSeconds'],
               'judgedSpanSeconds': None if intervals is None else intervals['judgedSpanSeconds'],
               'criteria': {'programMaxLumaInFtb': MAX_FTB_Y, 'counterRowsExcluded': COUNTER_ROWS,
                            'keyAlphaInFtb': 0, 'keyAlphaOutsideGraphic': 0,
                            'keyAlphaInGraphicBounds': '> 0 on every frame',
                            'maxStepPeriods': MAX_STEP_PERIODS, 'maxTransitionSeconds': MAX_TRANSITION_SECONDS,
                            'maxTransitionShare': MAX_TRANSITION_SHARE, 'rateTolerance': RATE_TOLERANCE},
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

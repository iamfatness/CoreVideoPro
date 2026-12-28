"""Receive one NDI source through the installed SDK runtime and summarise every frame.

Graphics 1.3.0 acceptance (Task 6.4). Feeds graphics-ftb-verdict.py: the NDI
Program source (judged for black under Fade to black) and the NDI graphics key
(judged on alpha). Uses ctypes against the runtime, the pattern in ndi-find.py.

Every received frame is measured as it arrives (numpy, vectorised) and one
line is appended to <out>/<source>.ndjson:
  {index, timecode, timestamp, width, height, fourcc, frameRateN, frameRateD,
   maxLumaOutsideCounters, maxAlpha, maxAlphaInBounds, maxAlphaOutsideBounds,
   qaIdentity}
  timecode, timestamp    the sender's raw 100 ns NDI values;
  fourcc                 BGRA or BGRX as received;
  frameRateN, frameRateD the sender's declared frame rate (the judge's frame
                         period for coverage);
  maxLumaOutsideCounters the largest BT.709 limited-range luma,
                         Y = 16 + 219/255 * (0.2126 R + 0.7152 G + 0.0722 B),
                         exact and unrounded, over every pixel outside the top
                         and bottom 32 px rows (null when the frame has none);
  maxAlpha               the largest alpha byte in the frame;
  maxAlphaInBounds       one value per --bounds box, in order (null for a box
                         that lies off the frame); a box is clipped to the frame;
  maxAlphaOutsideBounds  the largest alpha outside every box;
  qaIdentity             the Program QA counter (COREVIDEO_QA_PROGRAM_COUNTER):
                         the 32-bit compositor frame number in the 36-cell bands
                         of the top and bottom 32 rows, read at rows 16 and
                         height-16 exactly as recording-pixel-verdict.py reads a
                         recording (cell centres, limited-range Y < 64 / > 192,
                         guard cells 0 and 35 light on top), or null when the
                         bands do not decode (a key, a frame without counters).
Max Y <= 18 is the same test as every pixel Y <= 18, and max alpha 0 the same
as every alpha 0, so the verdict judges each frame from this line.

CAPTURE NEVER WAITS FOR A SUMMARY (#1689). libNDI drops a frame the caller does
not capture in time, and summarising a 3840x2160 frame took about 38 ms on one
thread (the graphics key follows the Program canvas to 4K): the key capture
dropped 2,704 frames in a 180 s drill, and the CPU it took cost the Program
capture frames too. The capture loop now only captures, copies the packed pixels
(about 5 ms at 4K) and frees the NDI frame; a pool of --workers threads (numpy
releases the GIL) summarises, and lines are written in capture order. At most
MAX_IN_FLIGHT frames wait; beyond that capture waits for the oldest, and any
frame libNDI drops then is still counted in droppedVideoFrames.

<out>/<source>.receive.json (schema ndi-receive-summary-v1) is written last,
also on failure: frames, the receiver's total and dropped video frame counts,
the boxes measured, and complete=true only when the full --seconds ran with no
receive error. A judge treats any dropped frame or an incomplete run as frames
it could not judge.

--watermark-every N keeps frames 0, N, 2N ... packed BGRA in <out>/<source>.watermark.bgra,
each with an index line {index, width, height} in <out>/<source>.watermark.ndjson, so
watermark-verdict.py can judge NDI Program and the NDI key without a --raw capture
(landing L3 I-1; the drill sets it on a licence build).

--raw also appends every frame, packed BGRA (row stride removed), to
<out>/<source>.bgra, for debugging. About 8.3 MB per 1080p frame (500 MB/s at
60 fps): bound --seconds to what the disk can hold.

<source> is the NDI name with characters Windows forbids in file names
replaced by '_'; dots are kept ("PC.local (CoreVideo Pro)"), so a reader must
strip the known suffix from the full name, never use Path.with_suffix. numpy is required; without it the receiver refuses to run.
"""
import argparse
import collections
import concurrent.futures
import ctypes
import json
import os
import pathlib
import sys
import time

try:
    import numpy as np
except ImportError:  # reported by main() and receive(); never a silent raw fallback
    np = None

SUMMARY_SCHEMA = 'ndi-receive-summary-v1'
NUMPY_MISSING = 'numpy is required to summarise frames at 60 fps: python -m pip install numpy'

RECV_COLOR_BGRX_BGRA = 0     # NDIlib_recv_color_format_BGRX_BGRA
RECV_BANDWIDTH_HIGHEST = 100  # NDIlib_recv_bandwidth_highest
FRAME_TYPE_NONE, FRAME_TYPE_VIDEO, FRAME_TYPE_AUDIO = 0, 1, 2
FRAME_TYPE_METADATA, FRAME_TYPE_ERROR, FRAME_TYPE_STATUS_CHANGE = 3, 4, 100
ACCEPTED_FOURCC = ('BGRA', 'BGRX')
CAPTURE_TIMEOUT_MS = 100
FORBIDDEN = '<>:"/\\|?*'
COUNTER_ROWS = 32
LIMITED_BLACK_Y = 16
WEIGHT_SCALE = 255 * 10000   # Y = 16 + 219 * (2126 R + 7152 G + 722 B) / WEIGHT_SCALE
LUMA_BAND_ROWS = 68          # rows per vectorised block: keeps temporaries in cache
SUMMARY_WORKERS = max(1, min(6, (os.cpu_count() or 2) - 2))  # threads summarising frames (#1689)
MAX_IN_FLIGHT = 16           # captured frames waiting for their summary (about 530 MB at 4K)


class Source(ctypes.Structure):
    _fields_ = [('p_ndi_name', ctypes.c_char_p), ('p_url_address', ctypes.c_char_p)]


class RecvCreateV3(ctypes.Structure):
    _fields_ = [('source_to_connect_to', Source), ('color_format', ctypes.c_int), ('bandwidth', ctypes.c_int),
                ('allow_video_fields', ctypes.c_bool), ('p_ndi_recv_name', ctypes.c_char_p)]


class VideoFrameV2(ctypes.Structure):
    _fields_ = [('xres', ctypes.c_int), ('yres', ctypes.c_int), ('FourCC', ctypes.c_uint32),
                ('frame_rate_N', ctypes.c_int), ('frame_rate_D', ctypes.c_int),
                ('picture_aspect_ratio', ctypes.c_float), ('frame_format_type', ctypes.c_int),
                ('timecode', ctypes.c_int64), ('p_data', ctypes.POINTER(ctypes.c_ubyte)),
                ('line_stride_in_bytes', ctypes.c_int),  # a union with data_size_in_bytes
                ('p_metadata', ctypes.c_char_p), ('timestamp', ctypes.c_int64)]


class RecvPerformance(ctypes.Structure):
    _fields_ = [('video_frames', ctypes.c_int64), ('audio_frames', ctypes.c_int64),
                ('metadata_frames', ctypes.c_int64)]


def file_stem(source):
    return ''.join('_' if ch in FORBIDDEN or ord(ch) < 32 else ch for ch in source)


def default_runtime():
    for variable in ('NDI_RUNTIME_DIR_V6', 'NDI_RUNTIME_DIR_V5'):
        folder = os.environ.get(variable)
        if folder:
            candidate = pathlib.Path(folder) / 'Processing.NDI.Lib.x64.dll'
            if candidate.is_file():
                return str(candidate)
    return None


def load_runtime(path):
    lib = ctypes.CDLL(path)
    lib.NDIlib_initialize.argtypes = []
    lib.NDIlib_initialize.restype = ctypes.c_bool
    lib.NDIlib_destroy.argtypes = []
    lib.NDIlib_destroy.restype = None
    lib.NDIlib_recv_create_v3.argtypes = [ctypes.POINTER(RecvCreateV3)]
    lib.NDIlib_recv_create_v3.restype = ctypes.c_void_p
    lib.NDIlib_recv_capture_v3.argtypes = [ctypes.c_void_p, ctypes.POINTER(VideoFrameV2), ctypes.c_void_p,
                                           ctypes.c_void_p, ctypes.c_uint32]
    lib.NDIlib_recv_capture_v3.restype = ctypes.c_int
    lib.NDIlib_recv_free_video_v2.argtypes = [ctypes.c_void_p, ctypes.POINTER(VideoFrameV2)]
    lib.NDIlib_recv_free_video_v2.restype = None
    lib.NDIlib_recv_get_performance.argtypes = [ctypes.c_void_p, ctypes.POINTER(RecvPerformance),
                                                ctypes.POINTER(RecvPerformance)]
    lib.NDIlib_recv_get_performance.restype = None
    lib.NDIlib_recv_destroy.argtypes = [ctypes.c_void_p]
    lib.NDIlib_recv_destroy.restype = None
    return lib


def fourcc_text(value):
    return int(value).to_bytes(4, 'little').decode('ascii', 'replace')


# ---------------------------------------------------------------- bounds

def _box(value, where):
    if not isinstance(value, dict):
        raise ValueError(f'{where}: expected {{x, y, width, height}}')
    numbers = [value.get(k) for k in ('x', 'y', 'width', 'height')]
    if any(isinstance(v, bool) or not isinstance(v, int) for v in numbers) or numbers[0] < 0 or numbers[1] < 0 \
            or numbers[2] <= 0 or numbers[3] <= 0:
        raise ValueError(f'{where}: bounds need integer x, y >= 0 and width, height > 0')
    return dict(zip(('x', 'y', 'width', 'height'), numbers))


def parse_bounds(text):
    """--bounds: inline JSON or a file path. A list of boxes, or an intervals
    document whose graphicOn bounds are taken in order, duplicates dropped."""
    stripped = text.strip()
    doc = json.loads(stripped if stripped[:1] in '[{' else pathlib.Path(stripped).read_text(encoding='utf-8'))
    if isinstance(doc, dict):
        if not isinstance(doc.get('graphicOn'), list):
            raise ValueError('--bounds object must be an intervals document with graphicOn')
        doc = [entry.get('bounds') if isinstance(entry, dict) else None for entry in doc['graphicOn']]
    if not isinstance(doc, list):
        raise ValueError('--bounds must be a list of boxes or an intervals document')
    boxes = []
    for number, value in enumerate(doc):
        box = _box(value, f'bounds[{number}]')
        if box not in boxes:
            boxes.append(box)
    return boxes


# ---------------------------------------------------------------- per-frame summary

def max_luma_weight(pixels):
    """Largest 2126 R + 7152 G + 722 B over an (h, w, 4) BGRA array, as an int.
    Integer arithmetic (uint32; the largest sum is 2_550_000), exact, and about 40%
    cheaper than the float32 product it replaced (#1689)."""
    best = 0
    for top in range(0, pixels.shape[0], LUMA_BAND_ROWS):
        band = pixels[top:top + LUMA_BAND_ROWS]
        weight = band[..., 2].astype(np.uint32) * 2126
        weight += band[..., 1].astype(np.uint32) * 7152
        weight += band[..., 0].astype(np.uint32) * 722
        best = max(best, int(weight.max()))
    return best


def summarize_frame(pixels, boxes):
    """Per-frame maxima of an (h, w, 4) uint8 BGRA array; see the module docstring."""
    height, width = pixels.shape[0], pixels.shape[1]
    luma = None
    if height > 2 * COUNTER_ROWS:
        weight = max_luma_weight(pixels[COUNTER_ROWS:height - COUNTER_ROWS])
        luma = LIMITED_BLACK_Y + 219 * weight / WEIGHT_SCALE
    alpha = pixels[:, :, 3]
    inside = []
    outside = alpha.copy() if boxes else alpha
    for box in boxes:
        x0, y0 = box['x'], box['y']
        if x0 >= width or y0 >= height:
            inside.append(None)
            continue
        x1, y1 = min(width, x0 + box['width']), min(height, y0 + box['height'])
        inside.append(int(alpha[y0:y1, x0:x1].max()))
        outside[y0:y1, x0:x1] = 0
    return {'maxLumaOutsideCounters': luma, 'maxAlpha': int(alpha.max()),
            'maxAlphaInBounds': inside, 'maxAlphaOutsideBounds': int(outside.max())}


COUNTER_CELLS = 36
COUNTER_SAMPLE_ROW = 16      # recording-pixel-verdict.py crops rows 16 and height - 16


# #1674: the Program sizes larger than NDI's 1080p picture whose counter reaches it
# scaled down (every output scales from Program, #1612): half-height bands, wider cells.
SCALED_PROGRAM_SIZES = ((3840, 2160), (2560, 1440))


def decode_counter(pixels):
    """The Program QA counter identity of an (h, w, 4) BGRA frame, or None.
    Same rule as recording-pixel-verdict.decode_rows, on exact limited-range Y. A
    frame that does not decode at its own geometry is tried with the geometry of a
    larger Program scaled to it (#1674); that reading must hold across every cell
    (_scaled_counter_consistent), so a broken or native-size counter never passes
    as a scaled one."""
    identity = _decode_counter_at(pixels, None)
    for program in SCALED_PROGRAM_SIZES:
        if identity is not None:
            break
        identity = _decode_counter_at(pixels, program)
        if identity is not None and not _scaled_counter_consistent(pixels, program, identity):
            identity = None
    return identity


def _scaled_geometry(width, height, program):
    program_width, program_height = program
    cell = ((program_width // COUNTER_CELLS) & ~1) * width / program_width
    band = max(1, COUNTER_ROWS * height // program_height)
    return cell, band


def _decode_counter_at(pixels, program):
    height, width = pixels.shape[0], pixels.shape[1]
    if program is None:
        cell = (width // COUNTER_CELLS) & ~1
        top_row, bottom_row = COUNTER_SAMPLE_ROW, height - COUNTER_SAMPLE_ROW
    else:
        if program[0] <= width:
            return None
        cell, band = _scaled_geometry(width, height, program)
        top_row, bottom_row = band // 2, height - band + band // 2
    if height < 2 * COUNTER_ROWS or cell < 4:
        return None
    xs = np.minimum(width - 1, (np.arange(COUNTER_CELLS) * cell + cell / 2).astype(np.int64))
    rows = pixels[[top_row, bottom_row]][:, xs, :].astype(np.int64)
    weight = 2126 * rows[:, :, 2] + 7152 * rows[:, :, 1] + 722 * rows[:, :, 0]
    luma = LIMITED_BLACK_Y + 219 * weight / WEIGHT_SCALE
    top, bottom = luma[0], luma[1]
    identity = 0
    for index in range(COUNTER_CELLS):
        t, b = top[index], bottom[index]
        if not ((t < 64 and b > 192) or (t > 192 and b < 64)):
            return None
        bit = t > 192
        if index in (0, 1, 34, 35):
            if bit != (index in (0, 35)):
                return None
        elif bit:
            identity |= 1 << (index - 2)
    return identity


def _scaled_counter_consistent(pixels, program, identity):
    """#1674: a scaled reading (one sample per cell) is trusted only when the scaled
    geometry holds across each whole cell: every interior column of every cell, at
    rows across the top and the bottom band, reads the decoded bit (top) and its
    inverse (bottom). Scaling softens only a cell's edges, so a real downscaled
    counter passes; a native-size counter does not (its cells drift out of the
    scaled ones, and the guard cells 34/35 always differ), nor does a broken one."""
    height, width = pixels.shape[0], pixels.shape[1]
    cell, band = _scaled_geometry(width, height, program)
    margin = max(1, int(cell * 0.15))
    rows_in_band = sorted({max(0, band // 4), band // 2, min(band - 1, (3 * band) // 4)})
    top_rows = rows_in_band
    bottom_rows = [height - band + r for r in rows_in_band]
    for index in range(COUNTER_CELLS):
        x0 = int(index * cell) + margin
        x1 = min(width, int((index + 1) * cell) - margin)
        if x1 <= x0:
            return False
        bit = True if index in (0, 35) else False if index in (1, 34) else bool(identity >> (index - 2) & 1)
        for row_set, light in ((top_rows, bit), (bottom_rows, not bit)):
            block = pixels[row_set, x0:x1, :3].astype(np.int64)
            weight = 2126 * block[:, :, 2] + 7152 * block[:, :, 1] + 722 * block[:, :, 0]
            luma = LIMITED_BLACK_Y + 219 * weight / WEIGHT_SCALE
            if light and not (luma > 192).all():
                return False
            if not light and not (luma < 64).all():
                return False
    return True


def frame_pixels(frame):
    """A zero-copy (h, w, 4) view of an NDI video frame (row stride honoured)."""
    row = frame.xres * 4
    stride = frame.line_stride_in_bytes
    if frame.xres <= 0 or frame.yres <= 0 or stride < row or not frame.p_data:
        raise ValueError(f'invalid video frame {frame.xres}x{frame.yres} stride {stride}')
    flat = np.ctypeslib.as_array(frame.p_data, shape=(frame.yres * stride,))
    return flat.reshape(frame.yres, stride)[:, :row].reshape(frame.yres, frame.xres, 4)


def summarize_line(pixels, boxes):
    """Everything a capture line measures from the pixels (run on a summary worker)."""
    line = summarize_frame(pixels, boxes)
    line['qaIdentity'] = decode_counter(pixels)
    return line


def write_raw(raw, pixels):
    """Append one frame packed (stride removed). Returns the bytes written."""
    packed = np.ascontiguousarray(pixels)
    raw.write(packed.data)
    return packed.nbytes


# ---------------------------------------------------------------- receive loop

def receive(lib, source, out_dir, seconds, clock=time.monotonic, boxes=(), raw=False, watermark_every=0,
            workers=None):
    """Capture `source` for `seconds`. Always writes and returns the summary."""
    workers = max(1, int(workers or SUMMARY_WORKERS))
    out = pathlib.Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    stem = file_stem(source)
    boxes = list(boxes)
    summary = {'schema': SUMMARY_SCHEMA, 'source': source, 'stem': stem,
               'ndjson': str(out / f'{stem}.ndjson'), 'bgra': str(out / f'{stem}.bgra') if raw else None,
               'raw': raw, 'bounds': boxes, 'seconds': seconds, 'frames': 0, 'rawBytes': 0,
               'watermarkEvery': watermark_every or None, 'watermarkFrames': 0,
               'watermarkBgra': str(out / f'{stem}.watermark.bgra') if watermark_every else None,
               'totalVideoFrames': None, 'droppedVideoFrames': None, 'summaryWorkers': workers,
               'maxFramesInFlight': 0, 'complete': False, 'error': None}
    recv = None
    initialized = False
    try:
        if np is None:
            raise RuntimeError(NUMPY_MISSING)
        if not lib.NDIlib_initialize():
            raise RuntimeError('NDIlib_initialize failed (CPU not supported or runtime broken)')
        initialized = True
        settings = RecvCreateV3(Source(source.encode('utf-8'), None), RECV_COLOR_BGRX_BGRA,
                                RECV_BANDWIDTH_HIGHEST, False, b'CoreVideo QA ndi-receive')
        recv = lib.NDIlib_recv_create_v3(ctypes.byref(settings))
        if not recv:
            raise RuntimeError('NDIlib_recv_create_v3 failed')
        deadline = clock() + seconds
        raw_file = open(summary['bgra'], 'wb') if raw else None
        mark_file = open(summary['watermarkBgra'], 'wb') if watermark_every else None
        mark_index = open(out / f'{stem}.watermark.ndjson', 'w', encoding='utf-8') if watermark_every else None
        pool = concurrent.futures.ThreadPoolExecutor(max_workers=workers, thread_name_prefix='ndi-summary')
        pending = collections.deque()  # (line, pixels, future) in capture order
        captured = 0
        try:
            with open(summary['ndjson'], 'w', encoding='utf-8') as index:
                def write_done(wait):
                    # Lines leave in capture order; `wait` blocks on the oldest.
                    while pending and (wait or pending[0][2].done()):
                        line, pixels, future = pending.popleft()
                        line.update(future.result())  # a summary error stops the capture loudly
                        if raw_file:
                            summary['rawBytes'] += write_raw(raw_file, pixels)
                        if mark_file and line['index'] % watermark_every == 0:
                            write_raw(mark_file, pixels)
                            mark_index.write(json.dumps({'index': line['index'], 'width': line['width'],
                                                         'height': line['height']}) + '\n')
                            summary['watermarkFrames'] += 1
                        index.write(json.dumps(line) + '\n')
                        summary['frames'] += 1
                        wait = False

                while clock() < deadline:
                    write_done(len(pending) >= MAX_IN_FLIGHT)
                    frame = VideoFrameV2()
                    kind = lib.NDIlib_recv_capture_v3(recv, ctypes.byref(frame), None, None, CAPTURE_TIMEOUT_MS)
                    if kind == FRAME_TYPE_ERROR:
                        raise RuntimeError('NDI receive returned an error frame (connection lost)')
                    if kind != FRAME_TYPE_VIDEO:
                        continue
                    try:
                        fourcc = fourcc_text(frame.FourCC)
                        if fourcc not in ACCEPTED_FOURCC:
                            raise RuntimeError(f'received {fourcc} video, expected one of {ACCEPTED_FOURCC}')
                        pixels = np.array(frame_pixels(frame), copy=True)  # packed; the NDI frame is freed now
                        line = {'index': captured, 'timecode': frame.timecode,
                                'timestamp': frame.timestamp, 'width': frame.xres, 'height': frame.yres,
                                'fourcc': fourcc, 'frameRateN': frame.frame_rate_N, 'frameRateD': frame.frame_rate_D}
                    finally:
                        lib.NDIlib_recv_free_video_v2(recv, ctypes.byref(frame))
                    pending.append((line, pixels, pool.submit(summarize_line, pixels, boxes)))
                    captured += 1
                    summary['maxFramesInFlight'] = max(summary['maxFramesInFlight'], len(pending))
                while pending:
                    write_done(True)
        finally:
            pool.shutdown(wait=True, cancel_futures=True)
            if raw_file:
                raw_file.close()
            if mark_file:
                mark_file.close()
                mark_index.close()
        if summary['frames'] == 0:
            raise RuntimeError(f'no video frames from "{source}" in {seconds} s')
        summary['complete'] = True
    except KeyboardInterrupt:
        summary['error'] = 'interrupted before --seconds elapsed'
    except Exception as error:  # recorded in the summary, never swallowed silently
        summary['error'] = str(error)
    finally:
        if recv:
            total, dropped = RecvPerformance(), RecvPerformance()
            lib.NDIlib_recv_get_performance(recv, ctypes.byref(total), ctypes.byref(dropped))
            summary['totalVideoFrames'] = int(total.video_frames)
            summary['droppedVideoFrames'] = int(dropped.video_frames)
            lib.NDIlib_recv_destroy(recv)
        if initialized:
            lib.NDIlib_destroy()
        (out / f'{stem}.receive.json').write_text(json.dumps(summary, indent=2), encoding='utf-8')
    return summary


def _refuse(source, out_dir, error):
    summary = {'schema': SUMMARY_SCHEMA, 'source': source, 'complete': False, 'error': error}
    out = pathlib.Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    (out / f'{file_stem(source)}.receive.json').write_text(json.dumps(summary, indent=2), encoding='utf-8')
    return summary


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--source', required=True, help='exact NDI source name, e.g. "HOST (CoreVideo Pro)"')
    parser.add_argument('--seconds', required=True, type=float, help='capture duration from start')
    parser.add_argument('--out', required=True, help='output directory')
    parser.add_argument('--bounds', default=None,
                        help='graphic boxes to measure alpha in: inline JSON or a file; a list of '
                             '{x, y, width, height} or an intervals document (its graphicOn bounds)')
    parser.add_argument('--raw', action='store_true', help='also keep every frame as packed BGRA (debugging)')
    parser.add_argument('--watermark-every', type=int, default=0,
                        help='also keep every Nth frame as packed BGRA in <source>.watermark.bgra for watermark-verdict.py')
    parser.add_argument('--workers', type=int, default=SUMMARY_WORKERS,
                        help=f'threads summarising frames (default {SUMMARY_WORKERS})')
    parser.add_argument('--runtime', default=None,
                        help='Processing.NDI.Lib.x64.dll (default: from NDI_RUNTIME_DIR_V6 or _V5)')
    args = parser.parse_args(argv)
    if args.seconds <= 0:
        parser.error('--seconds must be positive')
    if args.workers < 1:
        parser.error('--workers must be at least 1')
    if args.watermark_every < 0:
        parser.error('--watermark-every must be 0 (off) or positive')
    try:
        boxes = parse_bounds(args.bounds) if args.bounds else []
    except (OSError, ValueError) as error:
        parser.error(f'--bounds: {error}')
    runtime = args.runtime or default_runtime()
    if np is None:
        summary = _refuse(args.source, args.out, NUMPY_MISSING)
    elif not runtime:
        summary = _refuse(args.source, args.out, 'NDI runtime not found: pass --runtime or install the NDI runtime')
    else:
        summary = receive(load_runtime(runtime), args.source, args.out, args.seconds, boxes=boxes, raw=args.raw,
                          watermark_every=args.watermark_every, workers=args.workers)
    print(json.dumps(summary))
    if summary.get('error'):
        print(f"ndi-receive: {summary['error']}", file=sys.stderr)
    return 0 if summary.get('complete') else 1


if __name__ == '__main__':
    sys.exit(main())

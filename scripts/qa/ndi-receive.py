"""Receive one NDI source through the installed SDK runtime and keep every frame.

Graphics 1.3.0 acceptance (Task 6.4). Feeds graphics-ftb-verdict.py: the NDI
Program source (judged for black under Fade to black) and the NDI graphics key
(judged on alpha). Uses ctypes against the runtime, the pattern in ndi-find.py.

Writes, in --out:
  <source>.bgra          every received video frame, packed BGRA (row stride
                         removed), appended in receive order;
  <source>.ndjson        one line per frame, in the same order:
                         {index, timecode, timestamp, width, height, fourcc}
                         timecode and timestamp are the sender's raw 100 ns
                         NDI values; fourcc is BGRA or BGRX as received;
  <source>.receive.json  the run summary (schema ndi-receive-summary-v1),
                         written last, also on failure: frames written, the
                         receiver's total and dropped video frame counts, and
                         complete=true only when the full --seconds ran with
                         no receive error. A judge treats any dropped frame or
                         an incomplete run as frames it could not judge.

<source> is the NDI name with characters Windows forbids in file names
replaced by '_'. The capture is raw: 1080p BGRA is about 8.3 MB per frame
(about 500 MB/s at 60 fps), so bound --seconds to what the disk can hold.
"""
import argparse
import ctypes
import json
import os
import pathlib
import sys
import time

SUMMARY_SCHEMA = 'ndi-receive-summary-v1'

RECV_COLOR_BGRX_BGRA = 0     # NDIlib_recv_color_format_BGRX_BGRA
RECV_BANDWIDTH_HIGHEST = 100  # NDIlib_recv_bandwidth_highest
FRAME_TYPE_NONE, FRAME_TYPE_VIDEO, FRAME_TYPE_AUDIO = 0, 1, 2
FRAME_TYPE_METADATA, FRAME_TYPE_ERROR, FRAME_TYPE_STATUS_CHANGE = 3, 4, 100
ACCEPTED_FOURCC = ('BGRA', 'BGRX')
CAPTURE_TIMEOUT_MS = 100
FORBIDDEN = '<>:"/\\|?*'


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


def write_frame(raw, frame):
    """Append one frame packed (stride removed). Returns the bytes written."""
    row = frame.xres * 4
    stride = frame.line_stride_in_bytes
    if frame.xres <= 0 or frame.yres <= 0 or stride < row or not frame.p_data:
        raise ValueError(f'invalid video frame {frame.xres}x{frame.yres} stride {stride}')
    base = ctypes.addressof(frame.p_data.contents)
    if stride == row:
        raw.write((ctypes.c_ubyte * (row * frame.yres)).from_address(base))
    else:
        for y in range(frame.yres):
            raw.write((ctypes.c_ubyte * row).from_address(base + y * stride))
    return row * frame.yres


def receive(lib, source, out_dir, seconds, clock=time.monotonic):
    """Capture `source` for `seconds`. Always writes and returns the summary."""
    out = pathlib.Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    stem = file_stem(source)
    summary = {'schema': SUMMARY_SCHEMA, 'source': source, 'stem': stem,
               'bgra': str(out / f'{stem}.bgra'), 'ndjson': str(out / f'{stem}.ndjson'),
               'seconds': seconds, 'frames': 0, 'bytes': 0, 'totalVideoFrames': None,
               'droppedVideoFrames': None, 'complete': False, 'error': None}
    recv = None
    initialized = False
    try:
        if not lib.NDIlib_initialize():
            raise RuntimeError('NDIlib_initialize failed (CPU not supported or runtime broken)')
        initialized = True
        settings = RecvCreateV3(Source(source.encode('utf-8'), None), RECV_COLOR_BGRX_BGRA,
                                RECV_BANDWIDTH_HIGHEST, False, b'CoreVideo QA ndi-receive')
        recv = lib.NDIlib_recv_create_v3(ctypes.byref(settings))
        if not recv:
            raise RuntimeError('NDIlib_recv_create_v3 failed')
        deadline = clock() + seconds
        with open(summary['bgra'], 'wb') as raw, open(summary['ndjson'], 'w', encoding='utf-8') as index:
            while clock() < deadline:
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
                    summary['bytes'] += write_frame(raw, frame)
                    index.write(json.dumps({'index': summary['frames'], 'timecode': frame.timecode,
                                            'timestamp': frame.timestamp, 'width': frame.xres,
                                            'height': frame.yres, 'fourcc': fourcc}) + '\n')
                    summary['frames'] += 1
                finally:
                    lib.NDIlib_recv_free_video_v2(recv, ctypes.byref(frame))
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


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--source', required=True, help='exact NDI source name, e.g. "HOST (CoreVideo Pro)"')
    parser.add_argument('--seconds', required=True, type=float, help='capture duration from start')
    parser.add_argument('--out', required=True, help='output directory')
    parser.add_argument('--runtime', default=None,
                        help='Processing.NDI.Lib.x64.dll (default: from NDI_RUNTIME_DIR_V6 or _V5)')
    args = parser.parse_args(argv)
    if args.seconds <= 0:
        parser.error('--seconds must be positive')
    runtime = args.runtime or default_runtime()
    if not runtime:
        summary = {'schema': SUMMARY_SCHEMA, 'source': args.source, 'complete': False,
                   'error': 'NDI runtime not found: pass --runtime or install the NDI runtime'}
        out = pathlib.Path(args.out)
        out.mkdir(parents=True, exist_ok=True)
        (out / f'{file_stem(args.source)}.receive.json').write_text(json.dumps(summary, indent=2), encoding='utf-8')
    else:
        summary = receive(load_runtime(runtime), args.source, args.out, args.seconds)
    print(json.dumps(summary))
    return 0 if summary.get('complete') else 1


if __name__ == '__main__':
    sys.exit(main())

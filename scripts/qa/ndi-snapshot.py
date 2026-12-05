"""Save one frame of an NDI source as a PNG, with its luma measured.

Outputs drill -TileNamesOwnerCopy (owner requirement 2026-12-03: proof of the
real Program output, as screenshots, before any installer). Connects to the
named source through the installed NDI runtime (the ctypes bindings of
ndi-receive.py, loaded from beside this file), waits for the first video
frame, keeps receiving for --settle seconds so the picture reflects what was
just done, then writes the next frame to --out as an 8-bit RGB PNG (alpha is
dropped: NDI Program is opaque).

Prints one JSON line and exits 0 on success:
  {png, source, width, height, fourcc, maxLuma, meanLuma, framesSeen, error}
  maxLuma / meanLuma  BT.709 limited-range luma over EVERY pixel, the formula
                      ndi-receive.py uses: Y = 16 + 219/255 * (0.2126 R +
                      0.7152 G + 0.0722 B). A black frame is 16; the drill's
                      Fade to black check is maxLuma <= 18.
On any failure (no runtime, no numpy, no frame before --timeout) it prints the
same line with error set, writes no PNG, and exits 1. No dependency beyond
numpy: the PNG is written with zlib.
"""
import argparse
import ctypes
import importlib.util
import json
import pathlib
import struct
import sys
import time
import zlib

try:
    import numpy as np
except ImportError:
    np = None

HERE = pathlib.Path(__file__).resolve().parent
BLACK_MAX_LUMA = 18.0
PNG_SIGNATURE = b'\x89PNG\r\n\x1a\n'


def receive_module():
    """ndi-receive.py (hyphenated, so not importable by name): its runtime bindings and frame view."""
    spec = importlib.util.spec_from_file_location('ndi_receive', HERE / 'ndi-receive.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _chunk(tag, data):
    return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)


def png_bytes(rgb):
    """An (h, w, 3) uint8 array as a PNG (8-bit truecolour, filter 0 on every row)."""
    if rgb.ndim != 3 or rgb.shape[2] != 3 or rgb.dtype != np.uint8:
        raise ValueError('png_bytes needs an (h, w, 3) uint8 array')
    height, width, _ = rgb.shape
    rows = np.empty((height, 1 + width * 3), dtype=np.uint8)
    rows[:, 0] = 0
    rows[:, 1:] = rgb.reshape(height, width * 3)
    header = struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)
    return PNG_SIGNATURE + _chunk(b'IHDR', header) + _chunk(b'IDAT', zlib.compress(rows.tobytes(), 6)) + _chunk(b'IEND', b'')


def bgra_to_rgb(pixels):
    return np.ascontiguousarray(pixels[:, :, [2, 1, 0]])


def luma_stats(pixels):
    """(maxLuma, meanLuma) of a BGRA frame over every pixel, ndi-receive.py's formula."""
    b = pixels[:, :, 0].astype(np.float32)
    g = pixels[:, :, 1].astype(np.float32)
    r = pixels[:, :, 2].astype(np.float32)
    y = 16.0 + 219.0 / 255.0 * (0.2126 * r + 0.7152 * g + 0.0722 * b)
    return float(y.max()), float(y.mean())


def capture(nr, lib, source, settle, timeout, clock=time.monotonic):
    """One BGRA frame (a copy) received at least `settle` s after the first. Raises on timeout or error."""
    settings = nr.RecvCreateV3(nr.Source(source.encode('utf-8'), None), nr.RECV_COLOR_BGRX_BGRA,
                               nr.RECV_BANDWIDTH_HIGHEST, False, b'CoreVideo QA ndi-snapshot')
    if not lib.NDIlib_initialize():
        raise RuntimeError('NDIlib_initialize failed (CPU not supported or runtime broken)')
    recv = None
    try:
        recv = lib.NDIlib_recv_create_v3(ctypes.byref(settings))
        if not recv:
            raise RuntimeError('NDIlib_recv_create_v3 failed')
        deadline = clock() + timeout
        first = None
        seen = 0
        while clock() < deadline:
            frame = nr.VideoFrameV2()
            kind = lib.NDIlib_recv_capture_v3(recv, ctypes.byref(frame), None, None, nr.CAPTURE_TIMEOUT_MS)
            if kind == nr.FRAME_TYPE_ERROR:
                raise RuntimeError('NDI receive returned an error frame (connection lost)')
            if kind != nr.FRAME_TYPE_VIDEO:
                continue
            try:
                fourcc = nr.fourcc_text(frame.FourCC)
                if fourcc not in nr.ACCEPTED_FOURCC:
                    raise RuntimeError(f'received {fourcc} video, expected one of {nr.ACCEPTED_FOURCC}')
                seen += 1
                now = clock()
                if first is None:
                    first = now
                if now - first >= settle:
                    return np.array(nr.frame_pixels(frame), copy=True), fourcc, seen
            finally:
                lib.NDIlib_recv_free_video_v2(recv, ctypes.byref(frame))
        raise RuntimeError(f'no settled video frame from "{source}" within {timeout} s ({seen} frames seen)')
    finally:
        if recv:
            lib.NDIlib_recv_destroy(recv)
        lib.NDIlib_destroy()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--source', required=True, help='exact NDI source name, e.g. "HOST (CoreVideo Pro)"')
    parser.add_argument('--out', required=True, help='PNG file to write (must not exist)')
    parser.add_argument('--settle', type=float, default=1.0, help='seconds to keep receiving after the first frame')
    parser.add_argument('--timeout', type=float, default=15.0, help='give up after this many seconds')
    parser.add_argument('--runtime', default=None, help='Processing.NDI.Lib.x64.dll (default: NDI_RUNTIME_DIR_V6 or _V5)')
    args = parser.parse_args(argv)
    result = {'png': None, 'source': args.source, 'width': None, 'height': None, 'fourcc': None,
              'maxLuma': None, 'meanLuma': None, 'framesSeen': 0, 'error': None}
    try:
        if np is None:
            raise RuntimeError('numpy is required: python -m pip install numpy')
        out = pathlib.Path(args.out)
        if out.exists():
            raise RuntimeError(f'refusing to overwrite {out}')
        nr = receive_module()
        runtime = args.runtime or nr.default_runtime()
        if not runtime:
            raise RuntimeError('NDI runtime not found: pass --runtime or install the NDI runtime')
        pixels, fourcc, seen = capture(nr, nr.load_runtime(runtime), args.source, args.settle, args.timeout)
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_bytes(png_bytes(bgra_to_rgb(pixels)))
        max_luma, mean_luma = luma_stats(pixels)
        result.update({'png': str(out), 'width': int(pixels.shape[1]), 'height': int(pixels.shape[0]), 'fourcc': fourcc,
                       'maxLuma': round(max_luma, 3), 'meanLuma': round(mean_luma, 3), 'framesSeen': seen})
    except Exception as error:  # reported in the JSON line, never swallowed
        result['error'] = str(error)
    print(json.dumps(result))
    return 0 if result['error'] is None else 1


if __name__ == '__main__':
    sys.exit(main())

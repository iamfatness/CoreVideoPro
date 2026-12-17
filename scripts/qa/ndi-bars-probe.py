"""Measure SMPTE RP 219 bars on an NDI source (#1452).

Finds the first NDI source whose name contains --match, then receives one
frame twice through the installed NDI runtime:
  - as UYVY (NDIlib_recv_color_format_UYVY_BGRA): the Y'CbCr code values the
    sender put on the wire (after SpeedHQ), per bar patch;
  - as BGRX (NDIlib_recv_color_format_BGRX_BGRA): the R'G'B' the NDI runtime's
    own decoder produces, i.e. what an NDI receiver shows.
Bindings come from ndi-receive.py beside this file. Patch centres are the
1920x1080 RP 219 layout scripts/qa/bars-tone-e2e.mjs uses.

Prints one JSON object: {source, uyvy: {name: [Y, Cb, Cr]}, rgb: {name: [R, G, B]}, error}.
Exit 1 on any failure.
"""
import argparse
import ctypes
import importlib.util
import json
import pathlib
import sys
import time

import numpy as np

HERE = pathlib.Path(__file__).resolve().parent
RECV_COLOR_UYVY_BGRA = 1
PATCHES = {
    'gray40': (120, 300), 'white75': (343, 300), 'yellow75': (548, 300), 'cyan75': (754, 300),
    'green75': (960, 300), 'magenta75': (1166, 300), 'red75': (1371, 300), 'blue75': (1577, 300),
    'cyan100': (120, 675), 'blue100': (1800, 675), 'yellow100': (120, 765), 'red100': (1800, 765),
    'gray15': (120, 945), 'black0': (395, 945), 'white100': (754, 945),
}


def receive_module():
    spec = importlib.util.spec_from_file_location('ndi_receive', HERE / 'ndi-receive.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class FindCreate(ctypes.Structure):
    _fields_ = [('show_local_sources', ctypes.c_bool), ('p_groups', ctypes.c_char_p),
                ('p_extra_ips', ctypes.c_char_p)]


def find_source(nr, lib, match, timeout):
    lib.NDIlib_find_create_v2.argtypes = [ctypes.POINTER(FindCreate)]
    lib.NDIlib_find_create_v2.restype = ctypes.c_void_p
    lib.NDIlib_find_wait_for_sources.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    lib.NDIlib_find_wait_for_sources.restype = ctypes.c_bool
    lib.NDIlib_find_get_current_sources.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32)]
    lib.NDIlib_find_get_current_sources.restype = ctypes.POINTER(nr.Source)
    lib.NDIlib_find_destroy.argtypes = [ctypes.c_void_p]
    finder = lib.NDIlib_find_create_v2(ctypes.byref(FindCreate(True, None, None)))
    try:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            lib.NDIlib_find_wait_for_sources(finder, 1000)
            count = ctypes.c_uint32(0)
            sources = lib.NDIlib_find_get_current_sources(finder, ctypes.byref(count))
            for i in range(count.value):
                name = sources[i].p_ndi_name.decode('utf-8', 'replace')
                if match in name:
                    return name
        return None
    finally:
        lib.NDIlib_find_destroy(finder)


def grab(nr, lib, source, color_format, settle, timeout):
    settings = nr.RecvCreateV3(nr.Source(source.encode('utf-8'), None), color_format,
                               nr.RECV_BANDWIDTH_HIGHEST, False, b'CoreVideo QA ndi-bars-probe')
    recv = lib.NDIlib_recv_create_v3(ctypes.byref(settings))
    if not recv:
        raise RuntimeError('NDIlib_recv_create_v3 failed')
    try:
        first = None
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            frame = nr.VideoFrameV2()
            kind = lib.NDIlib_recv_capture_v3(recv, ctypes.byref(frame), None, None, 200)
            if kind != nr.FRAME_TYPE_VIDEO:
                continue
            try:
                now = time.monotonic()
                first = first or now
                if now - first < settle:
                    continue
                fourcc = nr.fourcc_text(frame.FourCC)
                bytes_per_px = 2 if fourcc == 'UYVY' else 4
                row = frame.xres * bytes_per_px
                flat = np.ctypeslib.as_array(frame.p_data, shape=(frame.yres * frame.line_stride_in_bytes,))
                pixels = flat.reshape(frame.yres, frame.line_stride_in_bytes)[:, :row].copy()
                return fourcc, frame.xres, frame.yres, pixels
            finally:
                lib.NDIlib_recv_free_video_v2(recv, ctypes.byref(frame))
        raise RuntimeError(f'no video from {source} within {timeout} s')
    finally:
        lib.NDIlib_recv_destroy(recv)


def patch_means(fourcc, width, height, pixels, n=6):
    out = {}
    sx, sy = width / 1920.0, height / 1080.0
    for name, (x, y) in PATCHES.items():
        cx, cy = int(x * sx), int(y * sy)
        block = pixels[cy - n:cy + n + 1]
        if fourcc == 'UYVY':
            x0 = (cx - n) & ~1
            x1 = (cx + n + 1) | 1
            pairs = block[:, x0 * 2:(x1 + 1) * 2].reshape(block.shape[0], -1, 4).astype(np.float64)
            out[name] = [round(float(pairs[:, :, [1, 3]].mean()), 1), round(float(pairs[:, :, 0].mean()), 1),
                         round(float(pairs[:, :, 2].mean()), 1)]
        else:
            px = block[:, (cx - n) * 4:(cx + n + 1) * 4].reshape(block.shape[0], -1, 4).astype(np.float64)
            out[name] = [round(float(px[:, :, 2].mean()), 1), round(float(px[:, :, 1].mean()), 1),
                         round(float(px[:, :, 0].mean()), 1)]
    return out


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--match', required=True)
    parser.add_argument('--runtime', default=None)
    parser.add_argument('--settle', type=float, default=2.0)
    parser.add_argument('--timeout', type=float, default=20.0)
    args = parser.parse_args(argv)
    nr = receive_module()
    result = {'source': None, 'uyvy': None, 'rgb': None, 'error': None}
    runtime = args.runtime or nr.default_runtime() or r'C:\Program Files\NDI\NDI 6 Runtime\v6\Processing.NDI.Lib.x64.dll'
    lib = nr.load_runtime(runtime)
    if not lib.NDIlib_initialize():
        result['error'] = 'NDIlib_initialize failed'
    else:
        try:
            source = find_source(nr, lib, args.match, args.timeout)
            if not source:
                raise RuntimeError(f'no NDI source containing "{args.match}"')
            result['source'] = source
            fourcc, w, h, px = grab(nr, lib, source, RECV_COLOR_UYVY_BGRA, args.settle, args.timeout)
            result['uyvyFourcc'], result['width'], result['height'] = fourcc, w, h
            result['uyvy'] = patch_means(fourcc, w, h, px)
            fourcc, w, h, px = grab(nr, lib, source, nr.RECV_COLOR_BGRX_BGRA, args.settle, args.timeout)
            result['rgbFourcc'] = fourcc
            result['rgb'] = patch_means(fourcc, w, h, px)
        except Exception as error:  # reported, never swallowed
            result['error'] = str(error)
        finally:
            lib.NDIlib_destroy()
    print(json.dumps(result))
    return 1 if result['error'] else 0


if __name__ == '__main__':
    sys.exit(main())

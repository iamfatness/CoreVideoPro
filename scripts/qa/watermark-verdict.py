#!/usr/bin/env python3
"""Judge whether output frames carry the trial watermark (platform phase 2, Task 12).

docs/reference/cvp-licence.md "QA tools"; docs/qa/outputs-drill.md. The mark is ONE
image, native/resources/watermark/trial-watermark.png (--png), placed bottom-right by
native/src/compositor/OutputWatermark.cpp watermarkPlacement (height 0.065 and margin
0.03 of the output height, both even-aligned). This script ports that placement and
the core's CPU reference blend (blendI420: bilinear on premultiplied texels, texel
centres aligned, "over" in BT.709 limited range, round half up) to numpy.

Judging (luma only, inside the placement rect of each frame's own size):
  solidErr   mean |Y - Y(C')| over the image's opaque texels (the white letters): a
             marked frame shows the image's own luma there whatever lies under it.
  contrast   mean Y under the letters minus mean Y under the translucent dark plate.
             The plate keeps 38% of what is under it, so a marked frame reads at least
             ~130 on any background; a clean picture reads about 0.
  marked        contrast >= 90 and solidErr <= 24
  clean         contrast <= 45, or a flat rect (luma std < 2: black, a flat fill),
                which cannot be the mark; a flat one is flagged "flat": true and
                counted in cleanFlat
  inconclusive  a partial match: neither the mark nor a clean picture
  unjudged      a stale vcam mapping, or an output too small to carry the mark
Passing: --expect marked needs every frame marked. --expect clean fails on any
marked frame, on any inconclusive frame (unless --inconclusive allow), and on a
file with no non-flat clean frame (an all-black file never passes vacuously),
except with --key: the inputs are NDI graphics keys (straight alpha, judged on
their colour), whose clean corner is transparent, so a flat clean rect is the
clean answer there (landing L3 I-1). Never pass --key for a video output.
unjudged frames always fail.

Inputs (any mix):
  recordings, ISO files, the stream capture, stills  decoded with ffmpeg / ffprobe
                       (converted to BT.709 limited range, cropped to the rect);
  <name>.bgra          an NDI capture from ndi-receive.py --raw, sized by the sibling
                       <name>.ndjson (or --size WxH);
  *.shm                the virtual camera's mapping (%ProgramData%\\CoreVideoPro\\vcam-frame.shm,
                       the exact NV12 the camera DLL serves), read seqlock-safe and never
                       written: --shm-reads frames --shm-interval s apart. A frame number
                       that never advances is a stale mapping (no live core): unjudged.
A decode error (ffmpeg's non-zero exit with -xerror, or any error it prints) fails
the file loudly; the frames read before it stay counted. A truncated MPEG-TS ends
without an error ffmpeg can report, so a short .ts reads as fewer frames.

Output: one JSON line per frame (unless --quiet-frames), then a summary line
{summary, expect, files:[{file, width, height, rect, frames, counts, problem?, error?}], counts, pass}.
Exit 0 when every frame matches --expect, 1 when any does not, 2 when nothing could be
judged (or an input failed).

--render-sample <image or video> --out <png> [--height 1080|720] [--at s]: composites
the real image at the real placement into one frame (scaled to fill 16:9 at that
height) with the same blend, for stills to show the owner. It also writes
<out>-region.png, the rect and 10 px around it, scaled up 3x.
"""
import argparse
import json
import math
import os
import pathlib
import shutil
import struct
import subprocess
import sys
import tempfile
import time

import numpy as np

HERE = pathlib.Path(__file__).resolve().parent
DEFAULT_PNG = HERE.parent.parent / 'native' / 'resources' / 'watermark' / 'trial-watermark.png'

# native/src/compositor/OutputWatermark.h (the designer may change the two fractions in Task 13 only).
HEIGHT_FRACTION = 0.065
MARGIN_FRACTION = 0.03
MIN_OUTPUT_SIZE = 64
# native/src/modules/Bt709Limited.h
KR, KG, KB = 0.2126, 0.7152, 0.0722

MARKED_CONTRAST = 90.0
MARKED_SOLID_ERR = 24.0
CLEAN_CONTRAST = 45.0
FLAT_STD = 2.0

SHM_HEADER = struct.Struct('<IIiiiIQ')   # native/src/modules/VirtualCameraShm.h, pack 4
SHM_MAGIC = 0x43564643                   # 'CVFC'


# ---------------------------------------------------------------- the core's image, placement and blend

class WatermarkImage:
    """Premultiplied texels exactly as scripts/generate-trial-watermark.mjs writes them into the core."""

    def __init__(self, rgba_straight):
        rgba = np.asarray(rgba_straight, dtype=np.uint8)
        self.height, self.width = rgba.shape[:2]
        a = rgba[..., 3].astype(np.int64)
        premul = lambda c: (2 * c.astype(np.int64) * a + 255) // 510   # round-half-up(c * a / 255)
        self.rgba = np.stack([premul(rgba[..., 0]), premul(rgba[..., 1]), premul(rgba[..., 2]), a], axis=-1).astype(np.uint8)

    @property
    def bgra(self):
        return self.rgba[..., [2, 1, 0, 3]]


def load_watermark(path=DEFAULT_PNG):
    from PIL import Image
    with Image.open(path) as im:
        return WatermarkImage(np.asarray(im.convert('RGBA')))


def _even_down(value):
    return int(value) & ~1


def _lround(value):
    return int(math.floor(value + 0.5)) if value >= 0 else -int(math.floor(-value + 0.5))


def placement(out_w, out_h, img_w, img_h):
    """watermarkPlacement: (x, y, width, height), or None when nothing is drawn."""
    if out_w < MIN_OUTPUT_SIZE or out_h < MIN_OUTPUT_SIZE or img_w <= 0 or img_h <= 0:
        return None
    margin = _even_down(_lround(MARGIN_FRACTION * out_h))
    height = max(2, _even_down(_lround(HEIGHT_FRACTION * out_h)))
    width = _even_down(_lround(float(height) * img_w / img_h))
    max_width = _even_down(out_w - 2 * margin)
    if width > max_width:
        width = max_width
        height = _even_down(_lround(float(width) * img_h / img_w))
    if width < 2 or height < 2:
        return None
    return (_even_down(out_w - margin - width), _even_down(out_h - margin - height), width, height)


def sample(image, rect_w, rect_h):
    """Bilinear sample of the premultiplied texels for every rect pixel: (rect_h, rect_w, 4) float64, channels r g b a."""
    texels = image.rgba.astype(np.float64)
    W, H = image.width, image.height
    sx = np.clip((np.arange(rect_w) + 0.5) * W / rect_w - 0.5, 0.0, float(W - 1))
    sy = np.clip((np.arange(rect_h) + 0.5) * H / rect_h - 0.5, 0.0, float(H - 1))
    x0 = sx.astype(np.int64)
    y0 = sy.astype(np.int64)
    x1 = np.minimum(x0 + 1, W - 1)
    y1 = np.minimum(y0 + 1, H - 1)
    fx = (sx - x0)[None, :, None]
    fy = (sy - y0)[:, None, None]
    p00 = texels[y0][:, x0]
    p10 = texels[y0][:, x1]
    p01 = texels[y1][:, x0]
    p11 = texels[y1][:, x1]
    top = p00 + (p10 - p00) * fx
    bottom = p01 + (p11 - p01) * fx
    return top + (bottom - top) * fy


def _reference(r, g, b):
    ey = KR * r + KG * g + KB * b
    return (16.0 + 219.0 * ey / 255.0,
            128.0 + 224.0 * ((b - ey) / (2.0 * (1.0 - KB))) / 255.0,
            128.0 + 224.0 * ((r - ey) / (2.0 * (1.0 - KR))) / 255.0)


def _round_half_up(values):
    return np.clip(np.floor(values + 0.5), 0, 255).astype(np.uint8)


def blend_i420(image, rect, y, u, v):
    """blendI420 in place on full-frame planes (y: h x w, u/v: (h+1)//2 x (w+1)//2)."""
    if rect is None:
        return
    rx, ry, rw, rh = rect
    if rw <= 0 or rh <= 0:
        return
    fh, fw = y.shape
    s = sample(image, rw, rh)
    # Positions outside the rect or the frame are transparent: zero texels.
    bx0, by0 = max(0, rx // 2), max(0, ry // 2)
    bx1 = min((rx + rw + 1) // 2, (fw + 1) // 2)
    by1 = min((ry + rh + 1) // 2, (fh + 1) // 2)
    if bx1 <= bx0 or by1 <= by0:
        return
    gh, gw = (by1 - by0) * 2, (bx1 - bx0) * 2
    grid = np.zeros((gh, gw, 4))
    inside = np.zeros((gh, gw), bool)
    py = np.arange(by0 * 2, by1 * 2)
    px = np.arange(bx0 * 2, bx1 * 2)
    jy = py - ry
    ix = px - rx
    ok_y = (jy >= 0) & (jy < rh) & (py >= 0) & (py < fh)
    ok_x = (ix >= 0) & (ix < rw) & (px >= 0) & (px < fw)
    sel = np.ix_(np.nonzero(ok_y)[0], np.nonzero(ok_x)[0])
    grid[sel] = s[np.ix_(jy[ok_y], ix[ok_x])]
    inside[sel] = True
    # Luma per pixel (only inside the rect and the frame).
    ref_y, _, _ = _reference(grid[..., 0], grid[..., 1], grid[..., 2])
    ys = slice(by0 * 2, by1 * 2)
    xs = slice(bx0 * 2, bx1 * 2)
    region = y[ys, xs][:gh, :gw]
    blended = _round_half_up(ref_y[:region.shape[0], :region.shape[1]] +
                             (region.astype(np.float64) - 16.0) * (1.0 - grid[:region.shape[0], :region.shape[1], 3] / 255.0))
    mask = inside[:region.shape[0], :region.shape[1]]
    region[mask] = blended[mask]
    # Chroma per 2x2 block: the sum in the core's order (dy 0 dx 0, dx 1, dy 1 dx 0, dx 1), then / 4.
    total = np.zeros((gh // 2, gw // 2, 4))
    for dy in (0, 1):
        for dx in (0, 1):
            total = total + grid[dy::2, dx::2]
    _, ref_cb, ref_cr = _reference(total[..., 0] / 4, total[..., 1] / 4, total[..., 2] / 4)
    keep = 1.0 - total[..., 3] / 4 / 255.0
    cu = u[by0:by1, bx0:bx1]
    cv = v[by0:by1, bx0:bx1]
    cu[...] = _round_half_up(ref_cb + (cu.astype(np.float64) - 128.0) * keep)
    cv[...] = _round_half_up(ref_cr + (cv.astype(np.float64) - 128.0) * keep)


def i420_to_rgb(y, u, v):
    """BT.709 limited range I420 -> 8-bit RGB (for stills and synthetic tests)."""
    h, w = y.shape
    up = lambda c: np.repeat(np.repeat(c.astype(np.float64), 2, 0), 2, 1)[:h, :w] - 128.0
    cb, cr = up(u), up(v)
    yy = (y.astype(np.float64) - 16.0) * 255.0 / 219.0
    cb *= 255.0 / 224.0
    cr *= 255.0 / 224.0
    r = yy + 2.0 * (1.0 - KR) * cr
    b = yy + 2.0 * (1.0 - KB) * cb
    g = (yy - KR * r - KB * b) / KG
    return np.clip(np.floor(np.stack([r, g, b], -1) + 0.5), 0, 255).astype(np.uint8)


def rgb_to_luma(rgb):
    rgb = rgb.astype(np.float64)
    return 16.0 + 219.0 * (KR * rgb[..., 0] + KG * rgb[..., 1] + KB * rgb[..., 2]) / 255.0


# ---------------------------------------------------------------- judging

_MASKS = {}


def _masks(image, rw, rh):
    key = (id(image), rw, rh)
    if key not in _MASKS:
        s = sample(image, rw, rh)
        alpha = s[..., 3] / 255.0
        ref_y, _, _ = _reference(s[..., 0], s[..., 1], s[..., 2])
        straight = np.where(alpha > 0, (ref_y - 16.0) / np.maximum(alpha, 1e-9) + 16.0, 16.0)
        solid = alpha >= 0.97
        letters = (alpha >= 0.9) & (straight >= 200)
        plate = (alpha >= 0.5) & (alpha <= 0.75) & (straight <= 60)
        if solid.sum() < 8:
            solid = alpha >= 0.9
        _MASKS[key] = (ref_y, solid, letters, plate)
    return _MASKS[key]


def judge_region(region, image):
    """Verdict for the luma inside the rect (rh x rw, float or uint8)."""
    rh, rw = region.shape
    ref_y, solid, letters, plate = _masks(image, rw, rh)
    region = region.astype(np.float64)
    solid_err = float(np.abs(region[solid] - ref_y[solid]).mean())
    contrast = float(region[letters].mean() - region[plate].mean())
    std = float(region.std())
    result = {'contrast': round(contrast, 1), 'solidErr': round(solid_err, 1), 'std': round(std, 2)}
    if contrast >= MARKED_CONTRAST and solid_err <= MARKED_SOLID_ERR:
        result['verdict'] = 'marked'
    elif std < FLAT_STD:
        # A flat rect cannot be the mark (it has letters and a plate); it is clean, but proves no picture was there.
        result.update(verdict='clean', flat=True)
    elif contrast <= CLEAN_CONTRAST:
        result.update(verdict='clean', flat=False)
    else:
        result.update(verdict='inconclusive', reason='partial match: neither the mark nor a clean picture')
    return result


def judge_luma(y, image):
    """Verdict for a full-frame luma plane."""
    h, w = y.shape
    rect = placement(w, h, image.width, image.height)
    if rect is None:
        return {'verdict': 'unjudged', 'reason': f'{w}x{h} is below the {MIN_OUTPUT_SIZE}px minimum: no mark is drawn'}
    x, top, rw, rh = rect
    result = judge_region(y[top:top + rh, x:x + rw], image)
    result['rect'] = {'x': x, 'y': top, 'w': rw, 'h': rh}
    return result


# ---------------------------------------------------------------- inputs

def _probe(path):
    answer = subprocess.run(['ffprobe', '-v', 'error', '-select_streams', 'v:0', '-show_entries', 'stream=width,height',
                             '-of', 'json', str(path)], capture_output=True, text=True)
    if answer.returncode != 0:
        raise RuntimeError(f'ffprobe could not read {path}: {answer.stderr.strip()[:200]}')
    streams = json.loads(answer.stdout).get('streams') or []
    if not streams:
        raise RuntimeError(f'{path} has no video stream')
    return int(streams[0]['width']), int(streams[0]['height'])


def _limited_709(extra=''):
    # Every input is judged as the outputs carry it: BT.709 limited range 4:2:0. A limited-range YUV input passes unchanged.
    return 'scale=out_color_matrix=bt709:out_range=tv,format=yuv420p' + extra


def frames_from_ffmpeg(path, image, every):
    """(index, luma region) for each decoded frame, cropped to the rect in ffmpeg."""
    width, height = _probe(path)
    rect = placement(width, height, image.width, image.height)
    meta = {'width': width, 'height': height}
    if rect is None:
        meta['rect'] = None
        return meta, iter(())
    x, y, rw, rh = rect
    meta['rect'] = {'x': x, 'y': y, 'w': rw, 'h': rh}
    select = f"select='not(mod(n\\,{every}))'," if every > 1 else ''
    command = ['ffmpeg', '-v', 'error', '-xerror', '-nostdin', '-i', str(path), '-an', '-vf', f'{select}{_limited_709()},crop={rw}:{rh}:{x}:{y}',
               '-fps_mode', 'passthrough', '-pix_fmt', 'yuv420p', '-f', 'rawvideo', '-']
    frame_bytes = rw * rh * 3 // 2

    def generate():
        # stderr goes to a temporary file, so ffmpeg can never block on a full pipe nobody reads.
        with tempfile.TemporaryFile() as errors:
            process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=errors)
            complete = False
            try:
                while True:
                    chunk = process.stdout.read(frame_bytes)
                    if len(chunk) < frame_bytes:
                        break
                    yield np.frombuffer(chunk, np.uint8, rw * rh).reshape(rh, rw)
                complete = True
            finally:
                process.stdout.close()
                if not complete:
                    process.kill()
                process.wait()
            errors.seek(0)
            err = errors.read().decode(errors='replace').strip()
            if process.returncode != 0 or err:
                raise RuntimeError(f'ffmpeg failed on {path} (exit {process.returncode}): {err[:200]}')

    def numbered():
        for index, region in enumerate(generate()):
            yield index * every, region

    return meta, numbered()


def _bgra_sizes(path, size):
    """(width, height) of every frame in a .bgra capture. ndi-receive.py writes one .ndjson line per frame, each with its own
    size, so a capture whose size changes is read frame by frame. With --size (no index) every frame has that size. Either way
    the sizes must account for every byte of the file, or the capture is refused rather than misjudged."""
    total = os.path.getsize(path)
    if size:
        w, h = (int(v) for v in size.lower().split('x'))
        if w <= 0 or h <= 0 or total % (w * h * 4):
            raise RuntimeError(f'{path}: {total} bytes is not a whole number of {w}x{h} BGRA frames; the size does not match the capture')
        return [(w, h)] * (total // (w * h * 4))
    index = pathlib.Path(str(path)[:-len('.bgra')] + '.ndjson')
    if not index.exists():
        raise RuntimeError(f'{path}: no sibling {index.name} to size it; pass --size WxH')
    sizes = []
    with open(index, encoding='utf-8') as f:
        for number, line in enumerate(f, 1):
            if not line.strip():
                continue
            entry = json.loads(line)
            if 'width' not in entry or 'height' not in entry:
                raise RuntimeError(f'{index.name} line {number} has no width/height, so the capture cannot be sized frame by frame')
            sizes.append((int(entry['width']), int(entry['height'])))
    expected = sum(w * h * 4 for w, h in sizes)
    if expected != total:
        raise RuntimeError(f'{path}: {total} bytes does not match its index ({len(sizes)} frames, {expected} bytes); refusing to guess frame sizes')
    return sizes


def frames_from_bgra(path, image, every, size):
    sizes = _bgra_sizes(path, size)
    first = sizes[0] if sizes else (0, 0)
    rect0 = placement(first[0], first[1], image.width, image.height) if sizes else None
    meta = {'width': first[0], 'height': first[1], 'rect': None if rect0 is None else dict(zip(('x', 'y', 'w', 'h'), rect0))}
    if len(set(sizes)) > 1:
        meta['sizes'] = sorted({f'{w}x{h}' for w, h in sizes})

    def generate():
        offset = 0
        with open(path, 'rb') as f:
            for index, (width, height) in enumerate(sizes):
                frame_bytes = width * height * 4
                if index % every == 0:
                    f.seek(offset)
                    bgra = np.frombuffer(f.read(frame_bytes), np.uint8).reshape(height, width, 4)
                    rect = placement(width, height, image.width, image.height)
                    if rect is None:
                        yield index, {'verdict': 'unjudged', 'reason': f'{width}x{height} is below the {MIN_OUTPUT_SIZE}px minimum: no mark is drawn'}
                    else:
                        x, y, rw, rh = rect
                        yield index, rgb_to_luma(bgra[y:y + rh, x:x + rw, [2, 1, 0]])
                offset += frame_bytes

    return meta, generate()


def read_shm(path):
    """One complete NV12 frame from the vcam mapping (seqlock-safe, read-only): (info, luma) or (None, None)."""
    for _ in range(50):
        with open(path, 'rb') as f:
            head = f.read(SHM_HEADER.size)
            if len(head) < SHM_HEADER.size:
                return None, None
            magic, seq, w, h, fps, length, number = SHM_HEADER.unpack(head)
            if magic != SHM_MAGIC or seq % 2 or w <= 0 or h <= 0 or length < w * h * 3 // 2:
                time.sleep(0.005)
                continue
            luma = f.read(w * h)
            f.seek(0)
            seq2 = SHM_HEADER.unpack(f.read(SHM_HEADER.size))[1]
        if seq2 == seq and len(luma) == w * h:
            return {'width': w, 'height': h, 'fps': fps, 'frameNumber': number}, np.frombuffer(luma, np.uint8).reshape(h, w)
        time.sleep(0.005)
    return None, None


def judge_shm(path, image, reads, interval):
    """Frame lines for the vcam mapping; a frame number that never advances is stale (inconclusive)."""
    seen = {}
    meta = {}
    for attempt in range(max(1, reads)):
        info, luma = read_shm(path)
        if info is None:
            raise RuntimeError(f'{path}: no complete frame (magic, seqlock or size)')
        meta = {'width': info['width'], 'height': info['height']}
        if info['frameNumber'] not in seen:
            seen[info['frameNumber']] = judge_luma(luma, image)
        if attempt + 1 < reads and interval > 0:
            time.sleep(interval)
    lines = []
    stale = len(seen) == 1 and reads > 1
    for number, result in seen.items():
        if stale:
            result = dict(result, verdict='unjudged', reason=f'stale mapping: frame {number} never advanced over {reads} reads (no live core)')
        meta['rect'] = result.get('rect')
        lines.append(dict(result, frame=number, frameNumber=number))
    return meta, lines


# ---------------------------------------------------------------- render sample

def render_sample(source, out, height, at, image):
    if height not in (1080, 720):
        raise ValueError('--height must be 1080 or 720')
    if not shutil.which('ffmpeg'):
        raise RuntimeError('ffmpeg and ffprobe must be on PATH to render a sample')
    width = height * 16 // 9
    seek = ['-ss', str(at)] if at else []
    decode = ['ffmpeg', '-v', 'error', '-nostdin', *seek, '-i', str(source), '-frames:v', '1', '-an', '-vf',
              f'scale={width}:{height}:force_original_aspect_ratio=increase,crop={width}:{height},{_limited_709()}',
              '-pix_fmt', 'yuv420p', '-f', 'rawvideo', '-']
    raw = subprocess.run(decode, capture_output=True)
    need = width * height * 3 // 2
    if raw.returncode != 0 or len(raw.stdout) < need:
        raise RuntimeError(f'ffmpeg could not decode a frame of {source}: {raw.stderr.decode(errors="replace").strip()[:200]}')
    buf = np.frombuffer(raw.stdout[:need], np.uint8)
    y = buf[:width * height].reshape(height, width).copy()
    u = buf[width * height:width * height * 5 // 4].reshape(height // 2, width // 2).copy()
    v = buf[width * height * 5 // 4:].reshape(height // 2, width // 2).copy()
    rect = placement(width, height, image.width, image.height)
    blend_i420(image, rect, y, u, v)
    from PIL import Image
    rgb = i420_to_rgb(y, u, v)
    out = pathlib.Path(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    Image.fromarray(rgb).save(out)
    x, top, rw, rh = rect
    pad = 10
    crop = rgb[max(0, top - pad):top + rh + pad, max(0, x - pad):x + rw + pad]
    region = out.with_name(out.stem + '-region.png')
    Image.fromarray(crop).resize((crop.shape[1] * 3, crop.shape[0] * 3), Image.NEAREST).save(region)
    return {'out': str(out), 'region': str(region), 'width': width, 'height': height, 'rect': {'x': x, 'y': top, 'w': rw, 'h': rh},
            'source': str(source), 'verdict': judge_luma(y, image)['verdict']}


# ---------------------------------------------------------------- main

def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0], formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__)
    parser.add_argument('files', nargs='*', help='recordings, ISO files, captures, stills, <name>.bgra NDI captures or the vcam .shm')
    parser.add_argument('--png', default=str(DEFAULT_PNG), help='the approved watermark PNG (default: the one compiled into the core)')
    parser.add_argument('--expect', choices=('marked', 'clean'))
    parser.add_argument('--every', type=int, default=1, help='judge every Nth frame of a file (default 1: every frame)')
    parser.add_argument('--size', help='WxH of a .bgra capture with no sibling .ndjson')
    parser.add_argument('--shm-reads', type=int, default=5, help='frames read from a .shm mapping (default 5)')
    parser.add_argument('--shm-interval', type=float, default=0.5, help='seconds between .shm reads (default 0.5)')
    parser.add_argument('--quiet-frames', action='store_true', help='print only the summary line')
    parser.add_argument('--inconclusive', choices=('fail', 'allow'), default='fail',
                        help='whether a partial match (inconclusive frame) fails the run (default fail)')
    parser.add_argument('--json', help='also write the summary to this file')
    parser.add_argument('--key', action='store_true',
                        help='the inputs are NDI graphics keys: a flat (transparent) clean rect counts as clean with a picture')
    parser.add_argument('--render-sample', help='image or video to composite the mark into')
    parser.add_argument('--out', help='--render-sample: the PNG to write')
    parser.add_argument('--height', type=int, default=1080, help='--render-sample: 1080 or 720')
    parser.add_argument('--at', type=float, default=0.0, help='--render-sample: seconds into a video')
    args = parser.parse_args(argv)
    image = load_watermark(args.png)

    if args.render_sample:
        if not args.out:
            parser.error('--render-sample needs --out')
        try:
            print(json.dumps(render_sample(args.render_sample, args.out, args.height, args.at, image)))
        except (RuntimeError, ValueError) as error:
            print(json.dumps({'error': str(error)}))
            return 2
        return 0

    if not args.expect or not args.files:
        parser.error('judging needs --expect marked|clean and at least one file')
    every = max(1, args.every)
    keys = ('marked', 'clean', 'cleanFlat', 'inconclusive', 'unjudged')
    totals = dict.fromkeys(keys, 0)
    files = []
    failed = False
    for name in args.files:
        path = pathlib.Path(name)
        counts = dict.fromkeys(keys, 0)
        entry = {'file': str(path), 'counts': counts, 'frames': 0}
        try:
            if not path.exists():
                raise RuntimeError(f'{path} does not exist')
            if path.suffix.lower() == '.shm':
                meta, lines = judge_shm(path, image, args.shm_reads, args.shm_interval)
                frames = ((line['frame'], line) for line in lines)
            else:
                if path.suffix.lower() == '.bgra':
                    meta, source = frames_from_bgra(path, image, every, args.size)
                else:
                    if not shutil.which('ffmpeg') or not shutil.which('ffprobe'):
                        raise RuntimeError('ffmpeg and ffprobe must be on PATH to decode ' + str(path))
                    meta, source = frames_from_ffmpeg(path, image, every)
                frames = ((index, region if isinstance(region, dict) else judge_region(region, image)) for index, region in source)
            entry.update(meta)
            for index, result in frames:
                result = dict(result)
                result.pop('rect', None)
                counts[result['verdict']] += 1
                if result.get('flat'):
                    counts['cleanFlat'] += 1
                entry['frames'] += 1
                if not args.quiet_frames:
                    print(json.dumps(dict({'file': str(path), 'frame': index}, **result)))
        except RuntimeError as error:
            entry['error'] = str(error)
            failed = True
        if not entry['frames']:
            # Fix round 2: a file that yields no frame fails the run in either mode; it never hides behind another file's frames.
            if 'error' not in entry:
                small = entry.get('rect') is None and entry.get('width')
                entry['error'] = 'no frames decoded' + (f" ({entry['width']}x{entry['height']} carries no mark: below {MIN_OUTPUT_SIZE}px)" if small else '')
            elif 'no frames' not in entry['error']:
                entry['error'] = 'no frames decoded: ' + entry['error']
            failed = True
        for key in totals:
            totals[key] += counts[key]
        files.append(entry)
    judged = sum(totals[k] for k in ('marked', 'clean', 'inconclusive', 'unjudged'))
    allowed = 0 if args.inconclusive == 'fail' else totals['inconclusive']
    passed = judged > 0 and not failed and totals['unjudged'] == 0 and totals[args.expect] + allowed == judged
    if args.expect == 'clean' and not args.key:
        # Every file must show at least one clean frame with a picture: an all-black or all-flat file proves nothing. A graphics key's
        # clean corner is transparent (flat) by design, so --key skips this.
        for entry in files:
            if entry['frames'] and entry['counts']['clean'] - entry['counts']['cleanFlat'] == 0:
                entry['problem'] = 'no clean frame with a picture: every clean frame was flat (black or a flat fill)'
                passed = False
    summary = {'summary': True, 'expect': args.expect, 'key': args.key, 'files': files, 'counts': totals, 'frames': judged, 'pass': passed}
    print(json.dumps(summary))
    if args.json:
        pathlib.Path(args.json).write_text(json.dumps(summary, indent=2), encoding='utf-8')
    if failed or judged == 0:
        return 2
    return 0 if passed else 1


if __name__ == '__main__':
    sys.exit(main())

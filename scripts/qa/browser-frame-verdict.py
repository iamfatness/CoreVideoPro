"""Judge a Program recording of scripts/qa/assets/frame-counter.html, frame by frame.

OGraf lane 1, Task 8 (#1571; spec 2026-12-24-ograf-cef-design.md section 9.1).
The page draws its requestAnimationFrame count as a binary code at its top-left:
row 0 holds 32 blocks of 8x8 px (bit b at x = 8b, LSB first, white = 1), row 1
is a validity pattern (even blocks white, odd blocks black). On the CEF host
every Program tick drives exactly one begin frame, so in a Program recording the
code must advance by exactly one per recorded frame.

Each --region names where one browser source's code lands in the recording
(name:x,y[,block], in recording pixels; block 8 when the page is composited at
1:1). Every coded frame is decoded (ffmpeg, -fps_mode passthrough, so nothing is
padded or dropped on the way) and judged:

  strict (default, --expect-gaps 0): every frame after the first decodable one
  and before the last must be the previous value + 1. The first defect is named
  (repeat / skip / reorder / invalid at frame <i>, frames counted from the first
  decodable frame of that region) with every count. Undecodable frames before
  the first and after the last decodable frame (the slate before the page
  painted, the tail) are trimmed and counted, never judged.

  gaps (--expect-gaps N, rig run C): a gap is a run of defects that ends when the
  counter has advanced by one for --resume-frames frames in a row. It passes when
  there are exactly N gaps and each holds the last picture for at most
  --max-hold-ms before anything else. Each gap is described: held frames,
  undecodable (slate) frames, whether the counter restarted (a new host) or
  jumped forward (missing frames), and the defects after the restart.

Prints PASS or FAIL per region and overall; --json writes the full report.
Exit 0 on PASS, 1 on FAIL, 2 when the recording cannot be read.
"""
import argparse
import json
import shutil
import subprocess
import sys
from dataclasses import dataclass

import numpy as np

WRAP = 1 << 32
WHITE_MIN = 160
BLACK_MAX = 96


@dataclass(frozen=True)
class Region:
    name: str
    x: int
    y: int
    block: int = 8

    @property
    def right(self):
        return self.x + 32 * self.block

    @property
    def bottom(self):
        return self.y + 2 * self.block


def parse_region(text):
    name, sep, rest = text.partition(":")
    parts = rest.split(",") if sep else []
    if not name or len(parts) not in (2, 3):
        raise ValueError(f"region must be name:x,y[,block], got {text!r}")
    x, y = int(parts[0]), int(parts[1])
    block = int(parts[2]) if len(parts) == 3 else 8
    if x < 0 or y < 0 or block < 2:
        raise ValueError(f"region out of range: {text!r}")
    return Region(name, x, y, block)


def decode(frame, region):
    """The page's counter at region in a grey frame (2-D uint8), or None when the code is not there."""
    b = region.block
    if frame.shape[0] < region.bottom or frame.shape[1] < region.right:
        return None
    inner = slice(b // 4, b - b // 4)
    strip = frame[region.y:region.bottom, region.x:region.right].astype(np.float32)
    # Mean of the centre of each block: rows (bits, validity) x 32 blocks.
    cells = strip.reshape(2, b, 32, b)[:, inner, :, inner].mean(axis=(1, 3))
    validity = cells[1]
    if not (np.all(validity[0::2] > WHITE_MIN) and np.all(validity[1::2] < BLACK_MAX)):
        return None
    bits = cells[0]
    if np.any((bits >= BLACK_MAX) & (bits <= WHITE_MIN)):
        return None
    value = 0
    for index, level in enumerate(bits):
        if level > WHITE_MIN:
            value |= 1 << index
    return value


def _step(previous, value):
    """Forward distance from previous to value modulo 2^32, or a negative number for a step backwards."""
    forward = (value - previous) % WRAP
    return forward if forward < WRAP // 2 else forward - WRAP


def judge(values, expect_gaps=0, max_hold_frames=150, resume_frames=60):
    """Judge one region's decoded values (None = undecodable). Pure: the tests drive it directly."""
    first = next((i for i, v in enumerate(values) if v is not None), None)
    result = {"verdict": "FAIL", "frames": 0, "leadingInvalid": len(values), "trailingInvalid": 0,
              "repeats": 0, "skips": 0, "missing": 0, "reorders": 0, "invalid": 0,
              "firstValue": None, "lastValue": None, "firstDefect": None, "gaps": []}
    if first is None:
        result["firstDefect"] = "no decodable frame"
        return result
    last = max(i for i, v in enumerate(values) if v is not None)
    run = values[first:last + 1]
    result.update(frames=len(run), leadingInvalid=first, trailingInvalid=len(values) - last - 1,
                  firstValue=run[0], lastValue=run[-1])

    defects = []  # (frame index in run, kind)
    previous = run[0]
    for index in range(1, len(run)):
        value = run[index]
        if value is None:
            result["invalid"] += 1
            defects.append((index, "invalid"))
            continue
        step = _step(previous, value)
        if step == 1:
            pass
        elif step == 0:
            result["repeats"] += 1
            defects.append((index, "repeat"))
        elif step > 1:
            result["skips"] += 1
            result["missing"] += step - 1
            defects.append((index, "skip"))
        else:
            result["reorders"] += 1
            defects.append((index, "reorder"))
        previous = value

    if expect_gaps == 0:
        if defects:
            index, kind = defects[0]
            result["firstDefect"] = f"{kind} at frame {index}"
        else:
            result["verdict"] = "PASS"
        return result

    gaps = _gaps(run, resume_frames)
    result["gaps"] = gaps
    problems = []
    if len(gaps) != expect_gaps:
        problems.append(f"{len(gaps)} gaps, expected {expect_gaps}")
    for number, gap in enumerate(gaps, 1):
        if gap["heldFrames"] > max_hold_frames:
            problems.append(f"gap {number} at frame {gap['startFrame']} held {gap['heldFrames']} frames "
                            f"(limit {max_hold_frames})")
        if gap["openAtEnd"]:
            problems.append(f"gap {number} at frame {gap['startFrame']} never recovered")
    if problems:
        result["firstDefect"] = "; ".join(problems)
    else:
        result["verdict"] = "PASS"
    return result


def _gaps(run, resume_frames):
    gaps = []
    index = 1
    previous = run[0]
    while index < len(run):
        value = run[index]
        if value is not None and _step(previous, value) == 1:
            previous = value
            index += 1
            continue
        # A gap starts at index; the last good value before it is `previous`.
        gap = {"startFrame": index, "endFrame": None, "lastValueBefore": previous, "heldFrames": 0,
               "invalidFrames": 0, "restarted": False, "restartValue": None, "missing": 0,
               "defectsAfterRestart": 0, "openAtEnd": False}
        holding = True
        streak = 0
        cursor = index
        current = previous
        while cursor < len(run):
            value = run[cursor]
            if value is None:
                holding = False
                gap["invalidFrames"] += 1
                streak = 0
            else:
                step = _step(current, value)
                if step == 1:
                    streak += 1
                    holding = False
                    current = value
                    if streak >= resume_frames:
                        break
                else:
                    streak = 0
                    if step == 0 and holding and value == gap["lastValueBefore"]:
                        gap["heldFrames"] += 1
                    else:
                        holding = False
                        if gap["restarted"]:
                            gap["defectsAfterRestart"] += 1
                        elif step < 0 or (step > 0 and gap["invalidFrames"] > 0 and value < gap["lastValueBefore"]):
                            gap["restarted"] = True
                            gap["restartValue"] = value
                        elif step > 1:
                            gap["missing"] += step - 1
                current = value
            cursor += 1
        if cursor >= len(run):
            gap["openAtEnd"] = streak < resume_frames
            cursor = len(run)
        resume_start = cursor - streak + 1 if streak else cursor
        gap["endFrame"] = resume_start
        gaps.append(gap)
        previous = current
        index = cursor + 1
    return gaps


def probe_size(path):
    out = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                          "stream=width,height,avg_frame_rate,nb_frames", "-of", "json", path],
                         capture_output=True, text=True, check=True)
    stream = json.loads(out.stdout)["streams"][0]
    return int(stream["width"]), int(stream["height"]), stream.get("avg_frame_rate"), stream.get("nb_frames")


def _passthrough():
    """Every coded frame once, never padded or dropped: -fps_mode (ffmpeg 5.1+) or the older -vsync."""
    options = subprocess.run(["ffmpeg", "-hide_banner", "-h", "long"], capture_output=True, text=True).stdout
    return ["-fps_mode", "passthrough"] if "-fps_mode" in options else ["-vsync", "passthrough"]


def decode_file(path, regions):
    width, height, rate, frames = probe_size(path)
    crop_w = min(width, max(r.right for r in regions))
    crop_h = min(height, max(r.bottom for r in regions))
    command = ["ffmpeg", "-v", "error", "-i", path, "-map", "0:v:0", *_passthrough(),
               "-vf", f"crop={crop_w}:{crop_h}:0:0,format=gray", "-f", "rawvideo", "-"]
    values = {r.name: [] for r in regions}
    size = crop_w * crop_h
    with subprocess.Popen(command, stdout=subprocess.PIPE) as proc:
        while True:
            chunk = proc.stdout.read(size)
            if len(chunk) < size:
                break
            frame = np.frombuffer(chunk, dtype=np.uint8).reshape(crop_h, crop_w)
            for region in regions:
                values[region.name].append(decode(frame, region))
        code = proc.wait()
    if code != 0:
        raise RuntimeError(f"ffmpeg exited {code} decoding {path}")
    return {"width": width, "height": height, "avgFrameRate": rate, "containerFrames": frames}, values


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--recording", required=True)
    parser.add_argument("--region", action="append", default=[],
                        help="name:x,y[,block] where a source's code lands (default program:0,0)")
    parser.add_argument("--expect-gaps", type=int, default=0)
    parser.add_argument("--max-hold-ms", type=float, default=2500.0)
    parser.add_argument("--fps", type=float, default=60.0)
    parser.add_argument("--resume-frames", type=int, default=60)
    parser.add_argument("--json")
    args = parser.parse_args(argv)
    if not shutil.which("ffmpeg") or not shutil.which("ffprobe"):
        print("FAIL ffmpeg and ffprobe must be on PATH", file=sys.stderr)
        return 2
    try:
        regions = [parse_region(r) for r in (args.region or ["program:0,0"])]
        info, values = decode_file(args.recording, regions)
    except (ValueError, RuntimeError, subprocess.CalledProcessError, KeyError, IndexError) as error:
        print(f"FAIL cannot read {args.recording}: {error}", file=sys.stderr)
        return 2
    max_hold = int(round(args.max_hold_ms * args.fps / 1000.0))
    report = {"schema": "browser-frame-verdict-v1", "recording": args.recording, **info,
              "decodedFrames": len(next(iter(values.values()))), "expectGaps": args.expect_gaps,
              "maxHoldFrames": max_hold, "regions": {}}
    for region in regions:
        result = judge(values[region.name], args.expect_gaps, max_hold, args.resume_frames)
        result["region"] = {"x": region.x, "y": region.y, "block": region.block}
        report["regions"][region.name] = result
        line = (f"{result['verdict']} {region.name}: frames={result['frames']} repeats={result['repeats']} "
                f"skips={result['skips']} missing={result['missing']} reorders={result['reorders']} "
                f"invalid={result['invalid']} leading={result['leadingInvalid']} trailing={result['trailingInvalid']}")
        if result["gaps"]:
            line += " gaps=" + ",".join(
                f"[at {g['startFrame']} held={g['heldFrames']} slate={g['invalidFrames']} "
                f"restarted={'yes' if g['restarted'] else 'no'} missing={g['missing']} "
                f"afterRestart={g['defectsAfterRestart']}]" for g in result["gaps"])
        if result["firstDefect"]:
            line += f" first defect: {result['firstDefect']}"
        print(line)
    report["verdict"] = "PASS" if all(r["verdict"] == "PASS" for r in report["regions"].values()) else "FAIL"
    print(report["verdict"])
    if args.json:
        with open(args.json, "w", encoding="utf-8") as handle:
            json.dump(report, handle, indent=2)
    return 0 if report["verdict"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())

"""Decode QA Program identities from finalized MP4 pixels, without FPS padding.

This proves recorded pixel continuity only, never display presentation or camera
delivery. Run after qualification so decoding does not compete with the show.
"""
import argparse
import json
import subprocess
import tempfile
from fractions import Fraction


def _decode_at(pixels, width, columns):
    identity = 0
    for cell in range(36):
        x = columns[cell]
        top, bottom = pixels[x], pixels[width + x]
        if not ((top < 64 and bottom > 192) or (top > 192 and bottom < 64)):
            return None
        bit = top > 192
        if cell in (0, 1, 34, 35):
            if bit != (cell in (0, 35)):
                return None
        elif bit:
            identity |= 1 << (cell - 2)
    return identity


def decode_rows(pixels, width=1920):
    """Decode the QA Program counter from one top row and one bottom row (2 * width bytes).

    Two layouts are tried, because both exist in the wild: (1) the counter painted
    natively at this width (cell = (width // 36) & ~1, what the compositors paint), and
    (2) the 1920x1080 counter scaled to this width (cell centres at (52 * c + 26) * width
    / 1920), which is what an output encoded smaller than Program carries. At 1920 the two
    are the same sample positions, so 1080p results are unchanged. A frame that decodes
    under both layouts to different values is rejected, never guessed. The PAINTED
    pattern is not touched by any of this.
    """
    if len(pixels) != width * 2:
        return None
    cell_width = (width // 36) & ~1
    native_geometry = [(c * cell_width, cell_width) for c in range(36)]
    scaled_geometry = [(c * 52 * width / 1920, 52 * width / 1920) for c in range(36)]
    native = _decode_at(pixels, width, _centres(native_geometry, width))
    if width == 1920:
        return native
    scaled = _decode_at(pixels, width, _centres(scaled_geometry, width))
    if native is None:
        return scaled
    if scaled is None or scaled == native:
        return native
    # Both layouts read a valid but different value (a wrong layout can land its guard
    # cells on the right colours by luck). Break the tie with a finer test: the right
    # layout is constant across each whole cell, not only at its centre.
    native_ok = _consistent(pixels, width, native_geometry)
    scaled_ok = _consistent(pixels, width, scaled_geometry)
    if native_ok and not scaled_ok:
        return native
    if scaled_ok and not native_ok:
        return scaled
    return None


def _centres(geometry, width):
    return [min(width - 1, int(start + size / 2)) for start, size in geometry]


def _consistent(pixels, width, geometry):
    for start, size in geometry:
        for fraction in (0.3, 0.7):
            x = min(width - 1, int(start + size * fraction))
            centre = min(width - 1, int(start + size / 2))
            for offset in (0, width):
                a, b = pixels[offset + x], pixels[offset + centre]
                if (a > 127) != (b > 127):
                    return False
    return True


# ffprobe format_name for each --allow-container value.
CONTAINER_FORMATS = {"mp4": "mov,mp4,m4a,3gp,3g2,mj2", "ts": "mpegts", "flv": "flv"}


def judge(path, ffmpeg="ffmpeg", ffprobe="ffprobe", minimum_seconds=1800, first_identity=None, last_identity=None,
          width=1920, height=1080, step=1, allow_container=None, samples_out=None, frame_rate=None):
    """Defaults reproduce the historical behaviour exactly (callers such as
    outputs-drill-judge.py import this and pass none of the new parameters).
    `allow_container` is None for those callers: no container check. The CLI
    below defaults it to mp4. `step` is the identity stride a recording of a
    Program at 60 Hz is expected to have (2 for a 30 fps stream); the expected
    frame rate follows it, unless `frame_rate` overrides it ("any" skips the
    check: a variable-frame-rate MP4, such as the Mac AVFoundation writer's
    600 Hz time base, reports r_frame_rate 600/1 whatever it holds; its timing
    is judged from per-frame PTS instead). `samples_out`, if a list, receives (identity, ptsNs)
    for every decoded frame, for judges that need the sequence itself.
    """
    if minimum_seconds <= 0 or (first_identity is None) != (last_identity is None):
        raise ValueError("Use a positive duration and both identity boundaries or neither")
    if step < 1 or 60 % step != 0 or width < 144 or height < 64:
        raise ValueError("Invalid step or geometry")
    if allow_container is not None and allow_container not in CONTAINER_FORMATS:
        raise ValueError("Unknown container")
    if first_identity is not None and not (0 <= first_identity <= last_identity <= 0xffffffff):
        raise ValueError("Invalid identity interval")
    entries = "stream=width,height,r_frame_rate,time_base"
    if allow_container is not None:
        entries += ":format=format_name"
    probe = subprocess.run([ffprobe, "-v", "error", "-select_streams", "v:0",
        "-show_entries", entries, "-of", "json", path],
        capture_output=True, text=True, check=True)
    probed = json.loads(probe.stdout)
    streams = probed.get("streams", [])
    expected_rate = frame_rate or f"{60 // step}/1"
    wanted = {"width": width, "height": height}
    if expected_rate != "any":
        wanted["r_frame_rate"] = expected_rate
    if len(streams) != 1 or any(streams[0].get(key) != value for key, value in wanted.items()):
        raise ValueError(f"Expected a finalized {width}x{height} {expected_rate} Program recording")
    if allow_container is not None and probed.get("format", {}).get("format_name") != CONTAINER_FORMATS[allow_container]:
        raise ValueError(f"Expected a {allow_container} container")
    time_base = str(Fraction(streams[0].get("time_base", "0")))
    if Fraction(time_base) <= 0:
        raise ValueError("Missing recording time base")
    # Luma guard rows only; the decoder still observes every real encoded frame.
    # The guard rows sit 16 rows in from each edge at 1080p; the rows scale with the height
    # (a row inside the band both for a native small Program and for a scaled 1080p one).
    row = round(16 * height / 1080)
    filters = ("format=gray,split[t][b];[t]crop=%d:1:0:%d[top];"
               "[b]crop=%d:1:0:%d[bottom];[top][bottom]vstack" % (width, row, width, height - row))
    samples = invalid = repeated = missing = reordered = decoded = 0
    first = previous = last = None
    interval_ended = False
    range_violations = 0
    with tempfile.TemporaryFile() as errors:
        process = subprocess.Popen([ffmpeg, "-nostdin", "-v", "error", "-i", path,
            "-filter_complex", filters, "-an", "-fps_mode", "passthrough",
            # Keep the source time base: rawvideo's default 1/60 encoder clock
            # can round two distinct tail timestamps onto the same output DTS.
            "-enc_time_base", time_base, "-pix_fmt", "gray", "-f", "rawvideo", "pipe:1"],
            stdout=subprocess.PIPE, stderr=errors)
        try:
            while True:
                pixels = process.stdout.read(width * 2)
                if not pixels:
                    break
                decoded += 1
                if decoded > 2_000_000:
                    raise ValueError("Recording exceeds bounded verifier capacity")
                identity = decode_rows(pixels, width)
                if samples_out is not None:
                    samples_out.append(identity)
                if first_identity is not None:
                    if first is None and (identity is None or identity < first_identity):
                        continue
                    if interval_ended:
                        if identity is not None and identity <= last_identity:
                            range_violations += 1
                        continue
                samples += 1
                if identity is None:
                    invalid += 1
                elif previous is not None:
                    delta = identity - previous
                    repeated += delta == 0
                    reordered += delta < 0
                    if delta > 0 and delta % step:
                        invalid += 1  # off the stride grid
                    else:
                        missing += max(0, delta // step - 1)
                if first is None and identity is not None:
                    first = identity
                last = previous = identity
                if first_identity is not None and identity == last_identity:
                    interval_ended = True
            result = process.wait(timeout=30)
            errors.seek(0)
            error_text = errors.read(4096).decode("utf-8", errors="replace")
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
    range_complete = first_identity is None or (first == first_identity and last == last_identity
        and samples == last_identity - first_identity + 1)
    complete = result == 0 and not error_text and samples >= minimum_seconds * 60 // step and range_complete
    return {"schema": "recording-pixel-verdict-v1", "path": path,
        "recordedPixelContinuityPassed": complete and not (invalid or repeated or missing or reordered or range_violations),
        "samples": samples, "firstIdentity": first, "lastIdentity": last,
        "decodedFrames": decoded, "requestedFirstIdentity": first_identity,
        "requestedLastIdentity": last_identity, "identityRangeComplete": range_complete,
        "invalid": invalid, "repeated": repeated, "missing": missing, "reordered": reordered,
        "rangeViolations": range_violations,
        "decoderComplete": result == 0, "decoderErrors": error_text,
        "minimumSeconds": minimum_seconds,
        "sourceTimeBase": time_base,
        "limitation": "Finalized recording pixels only; does not establish real-time output deadlines, audio or display presentation."}


def frame_pts_ns(path, ffprobe="ffprobe"):
    """Presentation time of every video frame, in presentation order (the order ffprobe
    reports decoded frames, which is the order the decoder emits them), in nanoseconds;
    None for a frame with no timestamp."""
    out = subprocess.run([ffprobe, "-v", "error", "-select_streams", "v:0", "-show_entries",
        "frame=best_effort_timestamp_time", "-of", "csv=p=0", path],
        capture_output=True, text=True, check=True).stdout
    return [int(Fraction(line.strip().rstrip(",")) * 1_000_000_000) if line.strip().rstrip(",") not in ("", "N/A") else None
            for line in out.splitlines() if line.strip() != ""]


def build_parser():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("recording")
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--ffprobe", default="ffprobe")
    parser.add_argument("--minimum-seconds", type=int, default=1800)
    parser.add_argument("--first-identity", type=int)
    parser.add_argument("--last-identity", type=int)
    parser.add_argument("--width", type=int, default=1920)
    parser.add_argument("--height", type=int, default=1080)
    parser.add_argument("--step", type=int, default=1, help="identity stride (2 for a 30 fps stream of a 60 Hz Program)")
    # CLI-only default: judge() callers keep no container check.
    parser.add_argument("--allow-container", choices=sorted(CONTAINER_FORMATS), default="mp4")
    parser.add_argument("--frame-rate", help='expected r_frame_rate (default 60/1 divided by step); "any" skips it')
    parser.add_argument("--dump-samples", help="write {identities, ptsNs} for every decoded frame to this JSON file")
    return parser


if __name__ == "__main__":
    parser = build_parser()
    args = parser.parse_args()
    try:
        dump = [] if args.dump_samples else None
        verdict = judge(args.recording, args.ffmpeg, args.ffprobe, args.minimum_seconds, args.first_identity,
                        args.last_identity, args.width, args.height, args.step, args.allow_container, dump, args.frame_rate)
        if dump is not None:
            pts = frame_pts_ns(args.recording, args.ffprobe)
            with open(args.dump_samples, "w") as handle:
                json.dump({"identities": dump, "ptsNs": pts}, handle)
        print(json.dumps(verdict, indent=2))
        raise SystemExit(0 if verdict["recordedPixelContinuityPassed"] else 1)
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        print(json.dumps({"recordedPixelContinuityPassed": False, "error": str(error)}))
        raise SystemExit(2)

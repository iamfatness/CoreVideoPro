"""Compare the --cut-timeline fixture's XML with independently decoded Program pixels."""
import json
import subprocess
import sys
from fractions import Fraction
from itertools import groupby
from pathlib import Path
from urllib.parse import unquote, urlparse
import xml.etree.ElementTree as ET


def decode(path):
    # Sample both camera positions. Keep native frame timestamps even when
    # the encoder emitted a longer sample or the camera delivered late.
    pixels = subprocess.check_output([
        "ffmpeg", "-v", "error", "-i", str(path), "-map", "0:v:0", "-vf", "scale=16:8",
        "-fps_mode", "passthrough", "-pix_fmt", "rgb24", "-f", "rawvideo", "-",
    ])
    frames = json.loads(subprocess.check_output([
        "ffprobe", "-v", "error", "-select_streams", "v:0", "-show_frames",
        "-show_entries", "frame=best_effort_timestamp_time", "-of", "json", str(path),
    ]))["frames"]
    stride = 16 * 8 * 3
    assert len(pixels) == len(frames) * stride
    for index, sample in enumerate(frames):
        colors = []
        for x in (3, 12):
            start = index * stride + (4 * 16 + x) * 3
            rgb = pixels[start:start + 3]
            colors.append(rgb.index(max(rgb)) if max(rgb) - min(rgb) > 40 else None)
        yield round(60 * Fraction(sample["best_effort_timestamp_time"])), tuple(colors)


def frames(time):
    return int(Fraction(time.removesuffix("s")) * 60)


def verify(folder):
    tree = ET.parse(folder / "Program cuts.fcpxml")
    assets = {
        asset.get("id"): Path(unquote(urlparse(asset.find("media-rep").get("src")).path)).name
        for asset in tree.findall("./resources/asset")
    }
    cameras = sorted(folder.glob("ISO-*.mp4"))[:2]
    assert len(cameras) == 2
    colors = {}
    for path in cameras:
        color = next(c for _, c in decode(path) if None not in c)
        colors[color] = path.name
    assert len(colors) == 2
    program = folder / "Program.mp4"
    shots = [(next(group)[0], name) for name, group in groupby(
        decode(program), key=lambda f: colors.get(f[1], program.name))]
    sequence = tree.find(".//sequence")
    clips = sequence.findall("./spine/clip")
    imported = [(frames(c.get("offset")), assets[c.find("video").get("ref")]) for c in clips]
    print("Decoded Program", shots)
    print("Recorder XML   ", imported)
    assert [name for _, name in shots] == [cameras[0].name, cameras[1].name, program.name, cameras[0].name]
    length = frames(sequence.get("duration"))
    assert [(0, 0, length, program.name)] == [
        (frames(c.get("offset")), frames(c.get("start")), frames(c.get("duration")), assets[c.find("audio").get("ref")])
        for c in sequence.findall("./spine/clip/clip")
    ]
    # A late ISO or early ISO stop can add a short Program section at either
    # edge. The actual three shot changes must still be exact.
    interior = [(at, name) for at, name in imported if 2 < at < length - 2]
    assert interior == shots[1:], (interior, shots)
    multicam = ET.parse(folder / "Program multicam.fcpxml")
    master = multicam.find("./resources/media")
    angles = {a.get("angleID"): a.find("asset-clip").get("ref")
              for a in master.findall("multicam/mc-angle")}
    assert set(angles.values()) == {asset_id for asset_id in assets if asset_id != "mix"}
    segments = multicam.findall(".//spine/mc-clip")
    assert len(segments) == len(clips)
    for segment, original in zip(segments, clips):
        assert segment.get("ref") == master.get("id")
        assert all(segment.get(k) == original.get(k) for k in ("start", "offset", "duration"))
        source = segment.find("mc-source")
        assert source.get("srcEnable") == "video"
        assert angles[source.get("angleID")] == original.find("video").get("ref")
    mix, = multicam.findall(".//spine/mc-clip/clip")
    assert mix.get("lane") == "1" and mix.find("audio").get("ref") == "mix"
    assert frames(mix.get("start")) == frames(mix.get("offset")) == 0
    assert frames(mix.get("duration")) == length
    cursor = 0
    for c in clips:
        assert frames(c.get("start")) == frames(c.get("offset")) == cursor
        cursor += frames(c.get("duration"))
    assert cursor == length
    assert any(name == cameras[0].name and at <= 2 for at, name in imported)
    print(f"PASS: {len(shots)} recorded shots at 60 fps and a continuous Program mix.")


if __name__ == "__main__":
    verify(Path(sys.argv[1]))

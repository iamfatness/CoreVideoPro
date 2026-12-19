"""Isolate where the fixed latency lives in the H.264 -> mux -> SRT -> decode chain.

Generates 480x270 gray frames carrying the steady clock (perf_counter_ns, same
encoding as the C++ harness but on Python's clock), encodes with h264_nvenc
(ultra-low-latency, no B-frames), and measures arrival at a low-delay receiver.

mode=direct : encoder ffmpeg writes mpegts to srt itself
mode=mux    : encoder ffmpeg writes raw h264 to a pipe; a second ffmpeg with the
              CVP muxer arguments (buildMultiviewSrtMuxArgv) sends srt
mode=udp    : like direct, but over udp (no SRT)
"""
import subprocess, sys, threading, time, struct, statistics

W, H, COLS, ROWS = 480, 270, 8, 8
RW, RH = 160, 90
mode = sys.argv[1]
lat = sys.argv[2] if len(sys.argv) > 2 else "1000"
port = 39120
seconds = 8

def now_us():
    return time.perf_counter_ns() // 1000

def chk(ts):
    return ((ts & 0xFFFF) ^ ((ts >> 16) & 0xFFFF) ^ ((ts >> 32) & 0xFFFF) ^ 0xA5C3) & 0xFFFF

def frame(ts):
    word = (ts & 0xFFFFFFFFFFFF) | (chk(ts) << 48)
    rows = []
    for y in range(H):
        r = y * ROWS // H
        row = bytearray(W)
        for c in range(COLS):
            v = 255 if (word >> (r * COLS + c)) & 1 else 0
            row[c * W // COLS:(c + 1) * W // COLS] = bytes([v]) * (W // COLS)
        rows.append(bytes(row))
    return b"".join(rows)

if mode == "udp":
    rx_url = f"udp://127.0.0.1:{port}?listen=1&fifo_size=0&overrun_nonfatal=1"
    tx_url = f"udp://127.0.0.1:{port}?pkt_size=1316"
else:
    rx_url = f"srt://127.0.0.1:{port}?mode=listener&latency={lat}"
    tx_url = f"srt://127.0.0.1:{port}?mode=caller&latency={lat}&pkt_size=1316"

rx = subprocess.Popen(["ffmpeg", "-hide_banner", "-loglevel", "error", "-fflags", "nobuffer", "-flags", "low_delay",
                       "-probesize", "32768", "-analyzeduration", "0", "-i", rx_url, "-map", "0:v:0",
                       "-fps_mode", "passthrough", "-vf", f"scale={RW}:{RH}:flags=neighbor", "-pix_fmt", "gray",
                       "-f", "rawvideo", "-flush_packets", "1", "pipe:1"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
lat_ms = []
stop = False

def reader():
    n = RW * RH
    while True:
        buf = rx.stdout.read(n)
        if not buf or len(buf) < n:
            return
        t = now_us()
        word = 0
        for r in range(ROWS):
            for c in range(COLS):
                x = c * RW // COLS + RW // COLS // 2
                y = r * RH // ROWS + RH // ROWS // 2
                if buf[y * RW + x] > 128:
                    word |= 1 << (r * COLS + c)
        ts = word & 0xFFFFFFFFFFFF
        if (word >> 48) == chk(ts) and not stop:
            lat_ms.append((t - ts) / 1000)

threading.Thread(target=reader, daemon=True).start()
time.sleep(0.5)
enc_in = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-f", "rawvideo", "-pix_fmt", "gray", "-s", f"{W}x{H}",
          "-r", "30", "-i", "pipe:0", "-c:v", "h264_nvenc", "-preset", "p1", "-tune", "ull", "-bf", "0",
          "-delay", "0", "-zerolatency", "1", "-g", "30", "-b:v", "2M"]
if mode == "mux":
    enc = subprocess.Popen(enc_in + ["-f", "h264", "-flush_packets", "1", "pipe:1"], stdin=subprocess.PIPE,
                           stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    mux = subprocess.Popen(["ffmpeg", "-hide_banner", "-nostdin", "-loglevel", "warning", "-fflags", "+nobuffer",
                            "-use_wallclock_as_timestamps", "1", "-r", "30", "-f", "h264", "-probesize", "65536",
                            "-analyzeduration", "1", "-i", "pipe:0", "-map", "0:v:0", "-c:v", "copy", "-f", "mpegts",
                            "-flush_packets", "1", "-muxdelay", "0", "-muxpreload", "0", tx_url],
                           stdin=enc.stdout, stderr=subprocess.DEVNULL)
else:
    enc = subprocess.Popen(enc_in + ["-f", "mpegts", "-flush_packets", "1", "-muxdelay", "0", "-muxpreload", "0", tx_url],
                           stdin=subprocess.PIPE, stderr=subprocess.DEVNULL)
start = time.perf_counter()
next_t = start
i = 0
while time.perf_counter() - start < seconds + 3:
    if time.perf_counter() - start > 3 and not lat_ms and i > 200:
        pass
    enc.stdin.write(frame(now_us()))
    enc.stdin.flush()
    i += 1
    next_t += 1 / 30
    time.sleep(max(0, next_t - time.perf_counter()))
    if i == 90:
        lat_ms.clear()  # discard the first 3 s
stop = True
enc.stdin.close()
time.sleep(0.5)
for p in [enc, rx] + ([mux] if mode == "mux" else []):
    p.kill()
s = sorted(lat_ms)
if s:
    print(f"mode={mode} lat={lat} n={len(s)} p50={s[len(s)//2]:.1f} p95={s[int(len(s)*0.95)]:.1f} min={s[0]:.1f}")
else:
    print(f"mode={mode} no samples")

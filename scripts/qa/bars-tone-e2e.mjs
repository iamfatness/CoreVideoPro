/**
 * Bars & tone end-to-end check (#1429), headless, owner-safe.
 *
 * Spawns the built native core with no Zoom engine and an isolated app-data
 * folder, routes Bars & tone full frame to Program (a `capture-input` route,
 * captureDeviceId "builtin.bars"), gives its strip unity sends to the Program
 * buses, records Program to MP4 for --seconds, then decodes the file with
 * ffmpeg and reports:
 *   - every RP 219 patch's mean Y / Cb / Cr code values (8-bit, as stored) next
 *     to the RP 219 Rec.709 target, and the BT.601 value the same R'G'B' gives;
 *   - the tone's frequency (zero crossings), peak and RMS dBFS, and the largest
 *     sample-to-sample step against a clean sine's (a discontinuity detector).
 *
 * Usage: node scripts/qa/bars-tone-e2e.mjs --out <dir> [--seconds 65] [--build-dir native/build-dev]
 *        [--ffmpeg C:\ffmpeg\bin\ffmpeg.exe] [--level -20]
 * Writes <out>/bars-tone-e2e.json. Exit 1 when a measurement misses its bound.
 */
import { spawn, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, readFileSync, writeFileSync, readdirSync, statSync } from "node:fs";
import { dirname, join, resolve, isAbsolute } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const repoRoot = resolve(here, "..", "..");
const args = process.argv.slice(2);
const arg = (name, fallback) => { const i = args.indexOf(`--${name}`); return i >= 0 && args[i + 1] ? args[i + 1] : fallback; };
const out = resolve(arg("out", ""));
if (!arg("out", "")) throw new Error("--out <dir> is required");
const seconds = Number(arg("seconds", 65));
const level = Number(arg("level", -20));
const buildDir = resolve(arg("build-dir", join(repoRoot, "native", "build-dev")));
const ffmpeg = arg("ffmpeg", "C:\\ffmpeg\\bin\\ffmpeg.exe");
const core = join(buildDir, "corevideo-native.exe");
if (!existsSync(core)) throw new Error(`missing ${core}`);
mkdirSync(out, { recursive: true });
const appData = join(out, "appdata");
const recordings = join(out, "recordings");
mkdirSync(appData, { recursive: true });
mkdirSync(recordings, { recursive: true });

const env = Object.fromEntries(Object.entries(process.env).filter(([k]) => !k.startsWith("COREVIDEO_")));
const child = spawn(core, [], {
  cwd: buildDir,
  env: { ...env, COREVIDEO_APP_DATA_DIR: appData, COREVIDEO_PROGRAM_BUFFER_FRAMES: "2" },
  stdio: ["pipe", "pipe", "pipe"],
});
let buffer = "", handshake = null, nextId = 1;
const pending = new Map();
child.stdout.on("data", (chunk) => {
  buffer += chunk.toString();
  let i;
  while ((i = buffer.indexOf("\n")) >= 0) {
    const line = buffer.slice(0, i).trim(); buffer = buffer.slice(i + 1);
    if (!line) continue;
    let msg; try { msg = JSON.parse(line); } catch { continue; }
    if (msg.type === "handshake" && msg.ok === true) handshake = msg;
    if (typeof msg.id === "string" && pending.has(msg.id)) { const p = pending.get(msg.id); pending.delete(msg.id); clearTimeout(p.t); p.r(msg); }
  }
});
const stderrLines = [];
child.stderr.on("data", (c) => { for (const l of c.toString().split(/\r?\n/)) if (l) stderrLines.push(l); });
const send = (type, payload = {}) => new Promise((r, j) => {
  const id = `bars-${nextId++}`;
  const t = setTimeout(() => { pending.delete(id); j(new Error(`${type} timed out`)); }, 30000);
  pending.set(id, { r, t });
  child.stdin.write(`${JSON.stringify({ id, type, ...payload })}\n`);
}).then((m) => { if (m.ok === false) throw new Error(`${type} failed: ${m.error?.message ?? "?"}`); return m; });
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const started = Date.now();
const sync = (commands) => send("media-core-sync", { elapsedMs: Date.now() - started, commands });

const report = { seconds, level, core, coreBytes: statSync(core).size, failures: [] };
try {
  for (let i = 0; i < 200 && !handshake; i += 1) await sleep(50);
  if (!handshake) throw new Error("no handshake");
  report.profile = handshake.profile ?? null;
  const bars = "capture:builtin.bars";
  const sends = ["master", "pgm-l", "pgm-r", "stream", "mon"].map((busId) => ({ sourceId: bars, busId, gainDb: 0 }));
  const profile = { width: 1920, height: 1080, fps: 60, codec: "h264" };
  await sync([
    { type: "set-output-profile", width: 1920, height: 1080, fps: 60 },
    { type: "set-bars-tone", levelDbfs: level },
    { type: "load-scene-graph", sceneId: "bars", routes: [{ routeId: "bars", mode: "capture-input", captureDeviceId: "builtin.bars", rect: { x: 0, y: 0, width: 1, height: 1 } }] },
    { type: "sync-participant-audio-mix", limiterEnabled: true, channels: [{ participantId: bars, muted: false }] },
    { type: "sync-audio-routing-matrix", sends },
    { type: "prepare-encoder-session", preparedAtMs: Date.now() - started, reason: "bars e2e warmup" },
    { type: "start-program-output", destinations: ["recording"] },
    { type: "set-recording-targets", renderProfile: profile, targetFolder: recordings, filenamePrefix: "bars", format: "mp4", quality: "high" },
  ]);
  await sleep(2000);
  await sync([{ type: "start-recording-session", renderProfile: profile, sessionId: "bars-e2e", startedAtMs: Date.now(), targetFolder: recordings, filenamePrefix: "bars", format: "mp4", quality: "high" }]);
  await sleep(seconds * 1000);
  const live = (await sync([])).snapshot;
  report.sourceRow = (live?.sources ?? []).find((s) => s.sourceId === bars) ?? null;
  let stop = (await sync([{ type: "stop-recording-session", reason: "bars e2e" }])).snapshot;
  for (let i = 0; i < 200 && !["completed", "failed"].includes(stop?.recording?.lifecycle?.state); i += 1) {
    await sleep(250); stop = (await sync([])).snapshot;
  }
  report.recordingState = stop?.recording?.lifecycle?.state ?? null;
  report.programPathReported = stop?.recording?.programPath ?? (stop?.recording?.streams ?? []).find((s) => s.kind === "program")?.path ?? null;
  report.programNv12 = stop?.recording?.programNv12 ?? null;
} finally {
  try { child.stdin.end(); } catch {}
  await sleep(1500);
  try { child.kill(); } catch {}
}

const findMp4 = (dir) => {
  const found = [];
  for (const name of readdirSync(dir)) {
    const p = join(dir, name);
    if (statSync(p).isDirectory()) found.push(...findMp4(p));
    else if (name.toLowerCase().endsWith(".mp4")) found.push(p);
  }
  return found;
};
const programPath = report.programPathReported && existsSync(isAbsolute(report.programPathReported) ? report.programPathReported : resolve(buildDir, report.programPathReported))
  ? (isAbsolute(report.programPathReported) ? report.programPathReported : resolve(buildDir, report.programPathReported))
  : findMp4(recordings).sort((a, b) => statSync(b).size - statSync(a).size)[0];
report.programPath = programPath ?? null;
if (!programPath) { report.failures.push("no Program MP4"); finish(); }

const probe = spawnSync(ffmpeg.replace(/ffmpeg(\.exe)?$/i, "ffprobe$1"), ["-v", "error", "-print_format", "json", "-show_streams", programPath], { encoding: "utf8" });
const streams = JSON.parse(probe.stdout || "{}").streams ?? [];
const v = streams.find((s) => s.codec_type === "video"), a = streams.find((s) => s.codec_type === "audio");
report.video = v ? { codec: v.codec_name, width: v.width, height: v.height, pix_fmt: v.pix_fmt, color_range: v.color_range ?? null, color_space: v.color_space ?? null, color_primaries: v.color_primaries ?? null, color_transfer: v.color_transfer ?? null } : null;
report.audio = a ? { codec: a.codec_name, sample_rate: a.sample_rate, channels: a.channels, duration: a.duration } : null;

// --- picture: one decoded frame 10 s in, as STORED 4:2:0 code values (no range/matrix conversion)
const W = 1920, H = 1080;
const yuv = spawnSync(ffmpeg, ["-v", "error", "-ss", "10", "-i", programPath, "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "yuv420p", "-"], { maxBuffer: 64 * 1024 * 1024 });
const frame = yuv.stdout;
const patches = [
  ["gray40", 120, 300, [104, 128, 128]], ["white75", 343, 300, [180, 128, 128]], ["yellow75", 548, 300, [168, 44, 136]],
  ["cyan75", 754, 300, [145, 147, 44]], ["green75", 960, 300, [134, 63, 52]], ["magenta75", 1166, 300, [63, 193, 204]],
  ["red75", 1371, 300, [51, 109, 212]], ["blue75", 1577, 300, [28, 212, 120]], ["cyan100", 120, 675, [188, 154, 16]],
  ["blue100", 1800, 675, [32, 240, 118]], ["yellow100", 120, 765, [219, 16, 138]], ["red100", 1800, 765, [63, 102, 240]],
  ["gray15", 120, 945, [49, 128, 128]], ["black0", 395, 945, [16, 128, 128]], ["white100", 754, 945, [235, 128, 128]],
  ["pluge-2", 1165, 945, [12, 128, 128]], ["pluge+2", 1302, 945, [20, 128, 128]], ["pluge+4", 1439, 945, [25, 128, 128]],
];
const rgbOf = { gray40: [102, 102, 102], white75: [191, 191, 191], yellow75: [191, 191, 0], cyan75: [0, 191, 191], green75: [0, 191, 0], magenta75: [191, 0, 191], red75: [191, 0, 0], blue75: [0, 0, 191], cyan100: [0, 255, 255], blue100: [0, 0, 255], yellow100: [255, 255, 0], red100: [255, 0, 0], gray15: [38, 38, 38], black0: [0, 0, 0], white100: [255, 255, 255], "pluge-2": [0, 0, 0], "pluge+2": [5, 5, 5], "pluge+4": [10, 10, 10] };
const bt601 = ([r, g, b]) => [Math.round(16 + (65.481 * r + 128.553 * g + 24.966 * b) / 255), Math.round(128 + (-37.797 * r - 74.203 * g + 112 * b) / 255), Math.round(128 + (112 * r - 93.786 * g - 18.214 * b) / 255)];
const mean = (plane, w, x0, y0, n) => { let s = 0, c = 0; for (let y = y0 - n; y <= y0 + n; y += 1) for (let x = x0 - n; x <= x0 + n; x += 1) { s += plane(x, y); c += 1; } return s / c; };
report.patches = [];
if (frame && frame.length >= W * H * 3 / 2) {
  const Y = (x, y) => frame[y * W + x], U = (x, y) => frame[W * H + (y >> 1) * (W / 2) + (x >> 1)], V = (x, y) => frame[W * H + (W * H) / 4 + (y >> 1) * (W / 2) + (x >> 1)];
  for (const [name, x, y, target] of patches) {
    const got = [mean(Y, W, x, y, 6), mean(U, W, x, y, 6), mean(V, W, x, y, 6)].map((n) => Math.round(n * 10) / 10);
    const err = got.map((g, i) => Math.round((g - target[i]) * 10) / 10);
    report.patches.push({ name, got, rp219_709: target, err709: err, bt601FromSameRgb: bt601(rgbOf[name]), within1: err.every((e) => Math.abs(e) <= 1) });
  }
} else report.failures.push("could not decode a video frame");

// --- tone: decode the whole audio as f32le stereo 48 kHz
const pcmRaw = spawnSync(ffmpeg, ["-v", "error", "-i", programPath, "-vn", "-f", "f32le", "-acodec", "pcm_f32le", "-ar", "48000", "-ac", "2", "-"], { maxBuffer: 512 * 1024 * 1024 }).stdout;
if (pcmRaw && pcmRaw.length > 48000 * 8) {
  const f = new Float32Array(pcmRaw.buffer, pcmRaw.byteOffset, Math.floor(pcmRaw.length / 4));
  const L = [], R = [];
  for (let i = 0; i + 1 < f.length; i += 2) { L.push(f[i]); R.push(f[i + 1]); }
  // Skip the first and last second (encoder priming, fade-in on first emit).
  const s0 = 48000, s1 = L.length - 48000;
  let peak = 0, sq = 0, maxStep = 0, ups = 0, first = -1, last = -1, lrDiff = 0, gaps = 0;
  for (let i = s0; i < s1; i += 1) {
    const x = L[i]; peak = Math.max(peak, Math.abs(x)); sq += x * x;
    lrDiff = Math.max(lrDiff, Math.abs(x - R[i]));
    const step = Math.abs(x - L[i - 1]); maxStep = Math.max(maxStep, step);
    if (L[i - 1] < 0 && x >= 0) { if (first < 0) first = i; last = i; ups += 1; }
  }
  const peakDb = 20 * Math.log10(peak), rmsDb = 20 * Math.log10(Math.sqrt(sq / (s1 - s0)));
  const sineStep = 2 * Math.pow(10, level / 20) * Math.sin(Math.PI / 48);
  // Count 1 ms windows whose RMS falls 3 dB below the run's mean: a dropout or click detector.
  const win = 48, meanRms = Math.sqrt(sq / (s1 - s0));
  for (let i = s0; i + win < s1; i += win) { let w = 0; for (let k = 0; k < win; k += 1) w += L[i + k] * L[i + k]; if (Math.sqrt(w / win) < meanRms * 0.707) gaps += 1; }
  report.tone = {
    analysedSeconds: Math.round(((s1 - s0) / 48000) * 10) / 10,
    frequencyHz: Math.round(((ups - 1) * 48000 / (last - first)) * 1000) / 1000,
    peakDbfs: Math.round(peakDb * 100) / 100,
    rmsDbfs: Math.round(rmsDb * 100) / 100,
    maxStep: Math.round(maxStep * 1e5) / 1e5,
    cleanSineMaxStep: Math.round(sineStep * 1e5) / 1e5,
    leftRightMaxDiff: Math.round(lrDiff * 1e5) / 1e5,
    lowRmsMillisecondWindows: gaps,
  };
  if (Math.abs(report.tone.frequencyHz - 1000) > 1) report.failures.push(`tone frequency ${report.tone.frequencyHz} Hz`);
  if (Math.abs(report.tone.peakDbfs - level) > 0.2) report.failures.push(`tone peak ${report.tone.peakDbfs} dBFS`);
  if (gaps > 0) report.failures.push(`${gaps} low-RMS 1 ms windows (dropouts)`);
} else report.failures.push("no decodable audio");
for (const p of report.patches) if (!p.within1 && p.name !== "pluge-2") report.failures.push(`${p.name} off RP 219 709 target by ${p.err709.join("/")}`);
finish();

function finish() {
  report.coreStderrTail = stderrLines.slice(-30);
  writeFileSync(join(out, "bars-tone-e2e.json"), JSON.stringify(report, null, 2));
  console.log(JSON.stringify({ ...report, coreStderrTail: undefined }, null, 2));
  process.exit(report.failures.length ? 1 : 0);
}

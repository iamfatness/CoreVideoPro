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
 *
 * #1452 (every output BT.709 limited): --outputs adds the other headless outputs,
 * each judged the same way (every RP 219 bar within +-1, and the label):
 *   iso     an ISO of the Bars source itself (the BGRA capture-ISO path: Media
 *           Foundation's own R'G'B' -> Y'CbCr step);
 *   srt     Program streamed over SRT (caller) to a local `ffmpeg -i srt://...
 *           ?mode=listener -c copy` listener; --raw-stream forces the FFmpeg
 *           raw-video path (COREVIDEO_GPU_ENCODE=0) instead of GPU-direct;
 *   ndi     Program over NDI (own source name, never the operator's), received
 *           by scripts/qa/ndi-bars-probe.py: wire Y'CbCr and the NDI runtime's RGB.
 * Each file is also decoded to RGB by ffmpeg HONOURING ITS TAGS (`rgbFromTags`):
 * a correctly labelled output gives back the canvas R'G'B' (191, 0, 255...).
 * The virtual camera is NOT driven here: starting it creates an OS camera next
 * to the operator's. It carries the same tap bytes the Program recording does.
 *
 * Usage: node scripts/qa/bars-tone-e2e.mjs --out <dir> [--seconds 65] [--build-dir native/build-dev]
 *        [--core <exe>] [--ffmpeg C:\ffmpeg\bin\ffmpeg.exe] [--level -20]
 *        [--outputs recording,iso,srt,ndi] [--raw-stream] [--srt-port 19452]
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
const core = resolve(arg("core", join(buildDir, "corevideo-native.exe")));
const outputs = new Set(arg("outputs", "recording").split(",").map((o) => o.trim()).filter(Boolean));
outputs.add("recording");
const rawStream = args.includes("--raw-stream");
const srtPort = Number(arg("srt-port", 19452));
const ndiName = `CVP 1452 bars ${process.pid}`;
if (!existsSync(core)) throw new Error(`missing ${core}`);
mkdirSync(out, { recursive: true });
const appData = join(out, "appdata");
const recordings = join(out, "recordings");
mkdirSync(appData, { recursive: true });
mkdirSync(recordings, { recursive: true });

const env = Object.fromEntries(Object.entries(process.env).filter(([k]) => !k.startsWith("COREVIDEO_")));
const child = spawn(core, [], {
  cwd: buildDir,
  env: { ...env, COREVIDEO_APP_DATA_DIR: appData, COREVIDEO_PROGRAM_BUFFER_FRAMES: "2",
    COREVIDEO_FFMPEG_BIN_DIR: dirname(ffmpeg), ...(rawStream ? { COREVIDEO_GPU_ENCODE: "0" } : {}) },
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

const report = { seconds, level, core, coreBytes: statSync(core).size, outputs: [...outputs], rawStream, failures: [] };
const srtFile = join(out, "srt-program.ts");
let srtListener = null, ndiProbe = null;
if (outputs.has("srt")) {
  srtListener = spawn(ffmpeg, ["-v", "error", "-y", "-i", `srt://127.0.0.1:${srtPort}?mode=listener&transtype=live`, "-c", "copy", "-t", String(Math.min(seconds, 30)), srtFile], { stdio: ["ignore", "ignore", "pipe"] });
  srtListener.stderr.on("data", (c) => stderrLines.push(`[srt-listener] ${c.toString().trim()}`));
}
const destinations = ["recording", ...(outputs.has("srt") ? ["srt"] : []), ...(outputs.has("ndi") ? ["ndi"] : [])];
const destinationSettings = [
  ...(outputs.has("srt") ? [{ id: "srt", protocol: "srt", mode: "caller", host: "127.0.0.1", port: srtPort, latencyMs: 120, ffmpegBinDirectory: dirname(ffmpeg), videoCodec: "h264", targetBitrateMbps: 20, fps: 60 }] : []),
  ...(outputs.has("ndi") ? [{ id: "ndi", protocol: "ndi", ndiName }] : []),
];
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
    { type: "start-program-output", destinations, destinationSettings, ...(outputs.has("iso") ? { isoSourceIds: [bars] } : {}) },
    { type: "set-recording-targets", renderProfile: profile, targetFolder: recordings, filenamePrefix: "bars", format: "mp4", quality: "high" },
  ]);
  await sleep(2000);
  await sync([{ type: "start-recording-session", renderProfile: profile, sessionId: "bars-e2e", startedAtMs: Date.now(), targetFolder: recordings, filenamePrefix: "bars", format: "mp4", quality: "high", ...(outputs.has("iso") ? { isoSourceIds: [bars] } : {}) }]);
  if (outputs.has("ndi")) {
    await sleep(3000);
    ndiProbe = spawnSync("python", [join(here, "ndi-bars-probe.py"), "--match", ndiName, "--timeout", "20"], { encoding: "utf8", timeout: 90000 });
  }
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
  report.isoStreams = (stop?.recording?.streams ?? []).filter((s) => s.kind !== "program").map((s) => ({ kind: s.kind, path: s.path, sourceId: s.sourceId }));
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

const ffprobe = ffmpeg.replace(/ffmpeg(\.exe)?$/i, "ffprobe$1");
const W = 1920, H = 1080;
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
const mean = (plane, x0, y0, n) => { let s = 0, c = 0; for (let y = y0 - n; y <= y0 + n; y += 1) for (let x = x0 - n; x <= x0 + n; x += 1) { s += plane(x, y); c += 1; } return s / c; };
const round1 = (n) => Math.round(n * 10) / 10;

// One output file: its colour label, every bar's STORED code values (an identity
// range conversion, no matrix), and the RGB ffmpeg decodes when it honours the label.
function analysePicture(label, path, at) {
  const result = { path, label: null, patches: [], rgbFromTags: [], failures: [] };
  const probe = spawnSync(ffprobe, ["-v", "error", "-print_format", "json", "-show_streams", path], { encoding: "utf8" });
  const streams = JSON.parse(probe.stdout || "{}").streams ?? [];
  const v = streams.find((s) => s.codec_type === "video");
  if (!v) { result.failures.push(`${label}: no video stream`); return result; }
  result.label = { codec: v.codec_name, width: v.width, height: v.height, pix_fmt: v.pix_fmt, color_range: v.color_range ?? null, color_space: v.color_space ?? null, color_primaries: v.color_primaries ?? null, color_transfer: v.color_transfer ?? null };
  const range = v.color_range === "pc" ? "pc" : "tv";
  const stored = spawnSync(ffmpeg, ["-v", "error", "-ss", String(at), "-i", path, "-frames:v", "1", "-vf", `scale=in_range=${range}:out_range=${range}`, "-f", "rawvideo", "-pix_fmt", "yuv420p", "-"], { maxBuffer: 64 * 1024 * 1024 }).stdout;
  if (stored && stored.length >= W * H * 3 / 2) {
    const Y = (x, y) => stored[y * W + x], U = (x, y) => stored[W * H + (y >> 1) * (W / 2) + (x >> 1)], V = (x, y) => stored[W * H + (W * H) / 4 + (y >> 1) * (W / 2) + (x >> 1)];
    for (const [name, x, y, target] of patches) {
      const got = [mean(Y, x, y, 6), mean(U, x, y, 6), mean(V, x, y, 6)].map(round1);
      const err = got.map((g, i) => round1(g - target[i]));
      result.patches.push({ name, got, rp219_709: target, err709: err, bt601FromSameRgb: bt601(rgbOf[name]), within1: err.every((e) => Math.abs(e) <= 1) });
    }
  } else result.failures.push(`${label}: could not decode a video frame`);
  const rgb = spawnSync(ffmpeg, ["-v", "error", "-ss", String(at), "-i", path, "-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgb24", "-"], { maxBuffer: 64 * 1024 * 1024 }).stdout;
  if (rgb && rgb.length >= W * H * 3) {
    for (const [name, x, y] of patches) {
      const got = [0, 1, 2].map((c) => round1(mean((px, py) => rgb[(py * W + px) * 3 + c], x, y, 6)));
      const err = got.map((g, i) => round1(g - rgbOf[name][i]));
      result.rgbFromTags.push({ name, got, canvas: rgbOf[name], err, within3: err.every((e) => Math.abs(e) <= 3) });
    }
  }
  for (const p of result.patches) if (!p.within1 && p.name !== "pluge-2") result.failures.push(`${label}: ${p.name} off RP 219 709 target by ${p.err709.join("/")}`);
  const l = result.label;
  if (l.color_space !== "bt709" || l.color_range !== "tv" || l.color_primaries !== "bt709" || l.color_transfer !== "bt709")
    result.failures.push(`${label}: labelled ${l.color_primaries}/${l.color_transfer}/${l.color_space}/${l.color_range}, want bt709/bt709/bt709/tv`);
  return result;
}

const program = analysePicture("program", programPath, 10);
report.video = program.label;
report.patches = program.patches;
report.rgbFromTags = program.rgbFromTags;
report.failures.push(...program.failures);
if (outputs.has("iso")) {
  const isoPath = findMp4(recordings).filter((p) => p !== programPath).sort((a, b) => statSync(b).size - statSync(a).size)[0];
  if (!isoPath) report.failures.push("iso: no ISO MP4");
  else { report.iso = analysePicture("iso", isoPath, 10); report.failures.push(...report.iso.failures); }
}
if (outputs.has("srt")) {
  if (srtListener && srtListener.exitCode === null) await new Promise((r) => { const t = setTimeout(() => { try { srtListener.kill(); } catch {} r(); }, 15000); srtListener.on("exit", () => { clearTimeout(t); r(); }); });
  if (!existsSync(srtFile) || statSync(srtFile).size < 100000) report.failures.push("srt: listener captured nothing");
  else { report.srt = analysePicture("srt", srtFile, 5); report.failures.push(...report.srt.failures); }
}
if (outputs.has("ndi")) {
  let parsed = null; try { parsed = JSON.parse((ndiProbe?.stdout ?? "").trim().split(/\r?\n/).pop() || "null"); } catch {}
  report.ndi = parsed ?? { error: `probe produced no JSON: ${(ndiProbe?.stderr ?? "").slice(-400)}` };
  if (report.ndi.error) report.failures.push(`ndi: ${report.ndi.error}`);
  else {
    report.ndi.patches = Object.entries(report.ndi.uyvy).map(([name, got]) => {
      const target = patches.find((p) => p[0] === name)[3];
      const err = got.map((g, i) => round1(g - target[i]));
      return { name, got, rp219_709: target, err709: err, within2: err.every((e) => Math.abs(e) <= 2) };
    });
    report.ndi.rgbFromRuntime = Object.entries(report.ndi.rgb).map(([name, got]) => {
      const err = got.map((g, i) => round1(g - rgbOf[name][i]));
      return { name, got, canvas: rgbOf[name], err, within3: err.every((e) => Math.abs(e) <= 3) };
    });
    // SpeedHQ is lossy: the wire is judged +-2, and the runtime's RGB is reported.
    for (const p of report.ndi.patches) if (!p.within2) report.failures.push(`ndi: ${p.name} wire Y'CbCr off RP 219 by ${p.err709.join("/")}`);
  }
}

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
finish();

function finish() {
  report.coreStderrTail = stderrLines.slice(-30);
  writeFileSync(join(out, "bars-tone-e2e.json"), JSON.stringify(report, null, 2));
  console.log(JSON.stringify({ ...report, coreStderrTail: undefined }, null, 2));
  process.exit(report.failures.length ? 1 : 0);
}

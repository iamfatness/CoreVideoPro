#!/usr/bin/env node
// CEF browser host rig acceptance (OGraf lane 1, Task 8, #1571; spec section 9.1 and 9.3).
//
// Drives a Release corevideo-native over its JSON-line RPC (no shell): browser sources
// showing scripts/qa/assets/frame-counter.html on Program, optional fake Zoom feeds
// (corevideo-zoom-engine-fake, never a real meeting), a Program recording, and for rig
// run C scheduled kills of the CEF host, a CEF renderer and the CEF GPU process. After the
// run it judges the recording with browser-frame-verdict.py and writes summary.json.
//
// Machine activity (#1609): from start to end a sampler (machine-activity.ps1 -Sample, read-only)
// records every process outside this run that uses CPU; after the recording stops, -Judge reads the
// event logs and scheduled tasks for the run window. A run that overlaps Windows maintenance
// (Defender scan, VSS snapshot, registry hive reorganisation, servicing, maintenance tasks) or other
// heavy load (other worktrees' builds and tests) can only add defects: a PASS stays PASS with the
// overlapping load listed (loadDuringRun); a FAIL becomes TAINTED, keeping the recording's own verdict
// as judgedVerdict, and the exit code is 4 (machine-activity-verdict.mjs, ruling 2026-12-26).
//
// Never run this directly: scripts/qa/browser-acceptance.ps1 builds the isolated profile,
// checks it with the outputs drill's owner-data guard, clears every inherited COREVIDEO_*
// variable and starts this script with only the isolated ones. This script refuses to
// start unless that wrapper's marker variable is set.
//
// Safety: every process it touches is the core it started or a descendant of it (found by
// parent pid from that core, and for hosts also by `--core-pid <our core pid>` on the
// command line). If the owner's installed CoreVideo Pro starts (CoreVideoPro.WinUI.exe from
// %LOCALAPPDATA%\Programs\CoreVideoPro, or any CoreVideoPro.WinUI.exe) the run stops at once,
// ends its own processes only, and exits 3. Nothing is sent to any window; no input.
import { spawn, spawnSync } from 'node:child_process';
import { createWriteStream, existsSync, mkdirSync, openSync, readFileSync, readdirSync, statSync, writeFileSync, appendFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { applyMachineActivity, exitCodeFor } from './machine-activity-verdict.mjs';

const here = dirname(fileURLToPath(import.meta.url));
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

function parseArgs(argv) {
  const o = { seconds: 1800, buffer: 2, browsers: 1, zoom: 0, canvas: '1920x1080', kills: [], killAt: [], settle: 10, warmup: 15 };
  for (let i = 0; i < argv.length; i += 2) {
    const k = argv[i], v = argv[i + 1];
    if (v === undefined) throw new Error(`missing value for ${k}`);
    switch (k) {
      case '--core': o.core = resolve(v); break;
      case '--fake-engine': o.fakeEngine = resolve(v); break;
      case '--out': o.out = resolve(v); break;
      case '--run': o.run = v; break;
      case '--seconds': o.seconds = Number(v); break;
      case '--buffer': o.buffer = Number(v); break;
      case '--browsers': o.browsers = Number(v); break;
      case '--zoom': o.zoom = Number(v); break;
      case '--canvas': o.canvas = v; break;
      case '--kills': o.kills = v ? v.split(',') : []; break;
      case '--kill-at': o.killAt = v ? v.split(',').map(Number) : []; break;
      case '--settle': o.settle = Number(v); break;
      case '--warmup': o.warmup = Number(v); break;
      case '--python': o.python = v; break;
      default: throw new Error(`unknown argument ${k}`);
    }
  }
  const m = /^(\d+)x(\d+)$/.exec(o.canvas);
  if (!m) throw new Error('--canvas must be WxH');
  o.width = Number(m[1]); o.height = Number(m[2]);
  if (!o.core || !existsSync(o.core)) throw new Error('--core must name corevideo-native.exe');
  if (!o.out || !existsSync(o.out)) throw new Error('--out must be the folder the wrapper created');
  if (!o.run) throw new Error('--run is required');
  if (![2, 3].includes(o.buffer)) throw new Error('--buffer must be 2 or 3');
  if (!(o.browsers >= 1 && o.browsers <= 8)) throw new Error('--browsers must be 1..8');
  if (!(o.zoom >= 0 && o.zoom <= 10)) throw new Error('--zoom must be 0..10');
  if (o.zoom > 0 && (!o.fakeEngine || !existsSync(o.fakeEngine))) throw new Error('--fake-engine is required with --zoom');
  if (o.kills.length !== o.killAt.length) throw new Error('--kills and --kill-at must have the same length');
  for (const kind of o.kills) if (!['host', 'renderer', 'gpu'].includes(kind)) throw new Error(`unknown kill ${kind}`);
  if (!(o.seconds >= 30 && o.seconds <= 7200)) throw new Error('--seconds must be 30..7200');
  return o;
}

// ---------------------------------------------------------------- the core

function startCore(o, log) {
  const env = { ...process.env,
    COREVIDEO_PROGRAM_BUFFER_FRAMES: String(o.buffer),
    COREVIDEO_CPU_SOURCE_PREPARATION: '1',
    COREVIDEO_ISOLATE_MONITORS: '1',
    COREVIDEO_GPU_CAPTURE: '0',
    COREVIDEO_QA_RENDER_WORK_DISTRIBUTION: '1',
  };
  if (o.zoom > 0) Object.assign(env, {
    COREVIDEO_ZOOM_ENGINE_PATH: o.fakeEngine,
    COREVIDEO_FAKE_NO_CHURN: '1',
    COREVIDEO_FAKE_ENGINE_FPS: '60',
    COREVIDEO_FAKE_ENGINE_PARTICIPANTS: String(o.zoom),
    COREVIDEO_FAKE_ENGINE_AUTOSUBSCRIBE: '0',
    COREVIDEO_FAKE_ENGINE_RES: '2',
  });
  const child = spawn(o.core, [], { cwd: dirname(o.core), env, stdio: ['pipe', 'pipe', 'pipe'], windowsHide: true });
  const stderr = createWriteStream(join(o.out, 'core.stderr.log'));
  child.stderr.pipe(stderr);
  const pending = new Map();
  let buffer = '', nextId = 0, failure = null, handshake = null, closed = false, exitInfo = null;
  const failAll = (e) => { failure ??= e; for (const p of pending.values()) { clearTimeout(p.timer); p.reject(e); } pending.clear(); };
  const exited = new Promise((r) => child.once('close', (code, signal) => { closed = true; exitInfo = { code, signal }; failAll(new Error(`core exited (${code ?? signal})`)); r(exitInfo); }));
  child.on('error', failAll);
  child.stdin.on('error', failAll);
  child.stdout.on('data', (chunk) => {
    buffer += chunk.toString();
    let nl;
    while ((nl = buffer.indexOf('\n')) >= 0) {
      const line = buffer.slice(0, nl).trim(); buffer = buffer.slice(nl + 1);
      if (!line) continue;
      let msg; try { msg = JSON.parse(line); } catch { continue; }
      if (msg.type === 'handshake') handshake = msg;
      const p = pending.get(String(msg.id));
      if (!p) continue;
      clearTimeout(p.timer); pending.delete(String(msg.id));
      if (msg.ok === false) p.reject(new Error(`${p.type} refused: ${JSON.stringify(msg.error ?? msg).slice(0, 600)}`));
      else p.resolve(msg);
    }
    if (buffer.length > 64 * 1024 * 1024) failAll(new Error('RPC line over bound'));
  });
  const request = (type, fields = {}, timeoutMs = 30000) => new Promise((res, rej) => {
    if (failure) { rej(failure); return; }
    const id = `cef-acceptance-${++nextId}`;
    const timer = setTimeout(() => { pending.delete(id); rej(new Error(`${type} timed out after ${timeoutMs} ms`)); }, timeoutMs);
    pending.set(id, { res, rej, timer, type, resolve: res, reject: rej });
    try { child.stdin.write(JSON.stringify({ id, type, ...fields }) + '\n'); } catch (e) { clearTimeout(timer); pending.delete(id); rej(e); }
  });
  log(`core pid ${child.pid}`);
  return {
    child, request,
    get handshake() { return handshake; },
    get closed() { return closed; },
    exitInfo: () => exitInfo,
    sync: (commands, timeoutMs) => request('media-core-sync', { commands }, timeoutMs),
    snapshot: async (timeoutMs = 15000) => (await request('snapshot', {}, timeoutMs)).snapshot,
    async stop() {
      const report = { forced: false };
      if (!closed) { try { child.stdin.end(); } catch { /* closed */ } await Promise.race([exited, sleep(15000)]); }
      if (!closed) { report.forced = true; taskkillTree(child.pid); await Promise.race([exited, sleep(5000)]); }
      report.exit = exitInfo; report.confirmed = closed;
      stderr.end();
      return report;
    },
  };
}

function taskkillTree(pid) {
  // Only ever called with the core this script started, or a descendant of it.
  spawnSync('taskkill', ['/T', '/F', '/PID', String(pid)], { windowsHide: true });
}

// ---------------------------------------------------------------- processes (read-only CIM)

function processTable() {
  const ps = spawnSync('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command',
    'Get-CimInstance Win32_Process | Select-Object ProcessId,ParentProcessId,Name,ExecutablePath,CommandLine,WorkingSetSize,PrivatePageCount | ConvertTo-Json -Compress -Depth 2'],
    { encoding: 'utf8', windowsHide: true, maxBuffer: 64 * 1024 * 1024, timeout: 30000 });
  if (ps.status !== 0 || !ps.stdout) return null;
  try { return JSON.parse(ps.stdout); } catch { return null; }
}

function descendants(table, rootPid) {
  const byParent = new Map();
  for (const p of table) { if (!byParent.has(p.ParentProcessId)) byParent.set(p.ParentProcessId, []); byParent.get(p.ParentProcessId).push(p); }
  const out = [], stack = [rootPid], seen = new Set();
  while (stack.length) {
    const pid = stack.pop();
    for (const c of byParent.get(pid) ?? []) { if (seen.has(c.ProcessId)) continue; seen.add(c.ProcessId); out.push(c); stack.push(c.ProcessId); }
  }
  return out;
}

const ownerInstallRoot = process.env.CVP_ACCEPTANCE_OWNER_INSTALL ? process.env.CVP_ACCEPTANCE_OWNER_INSTALL.toLowerCase() : null;

// Another agent's headless shell check runs a dev build from a D:\dev\cvp-* worktree; that is not the
// owner's app. The installed app (%LOCALAPPDATA%\Programs\CoreVideoPro) always is, and so is a shell
// whose path cannot be read (strict when unsure).
export function isDevWorktreeShell(executablePath) {
  return /^d:\\dev\\cvp-[^\\]+\\/i.test(String(executablePath ?? ''));
}

function ownerAppRunning(table) {
  // Any CoreVideo Pro shell outside a dev worktree, and any core/host running from the owner's install.
  return table.filter((p) => (/^corevideopro\.winui\.exe$/i.test(p.Name ?? '') && !isDevWorktreeShell(p.ExecutablePath)) ||
    (ownerInstallRoot && (p.ExecutablePath ?? '').toLowerCase().startsWith(ownerInstallRoot)));
}

function quickShellCheck() {
  const r = spawnSync('tasklist', ['/FI', 'IMAGENAME eq CoreVideoPro.WinUI.exe', '/FO', 'CSV', '/NH'], { encoding: 'utf8', windowsHide: true, timeout: 10000 });
  if (!/CoreVideoPro\.WinUI\.exe/i.test(r.stdout ?? '')) return false;
  // A shell is running: read its path (only now, so the 1 s poll stays cheap). Unreadable = the owner's.
  const ps = spawnSync('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command',
    "Get-CimInstance Win32_Process -Filter \"Name = 'CoreVideoPro.WinUI.exe'\" | ForEach-Object { if ($_.ExecutablePath) { $_.ExecutablePath } else { '?' } }"],
    { encoding: 'utf8', windowsHide: true, timeout: 15000 });
  const paths = (ps.stdout ?? '').split(/\r?\n/).map((x) => x.trim()).filter(Boolean);
  if (ps.status !== 0 || paths.length === 0) return true;
  return paths.some((p) => !isDevWorktreeShell(p));
}

function classifyOurs(table, corePid) {
  const mine = descendants(table, corePid);
  const hosts = mine.filter((p) => /^corevideo-browser-host\.exe$/i.test(p.Name ?? '') && (p.CommandLine ?? '').includes(`--core-pid ${corePid}`) && !(p.CommandLine ?? '').includes('--type='));
  const cef = mine.filter((p) => /^corevideo-browser-host\.exe$/i.test(p.Name ?? '') && (p.CommandLine ?? '').includes('--type='));
  const typeOf = (p) => (/--type=([\w-]+)/.exec(p.CommandLine ?? '') ?? [])[1] ?? 'host';
  return { mine, hosts, cef, typeOf };
}

function gpuSample() {
  const r = spawnSync('nvidia-smi', ['--query-gpu=name,utilization.gpu,memory.used,memory.total,temperature.gpu', '--format=csv,noheader,nounits'], { encoding: 'utf8', windowsHide: true, timeout: 10000 });
  if (r.status !== 0) return null;
  const [name, util, used, total, temp] = r.stdout.trim().split(/\s*,\s*/);
  return { name, utilizationPct: Number(util), memoryUsedMiB: Number(used), memoryTotalMiB: Number(total), temperatureC: Number(temp) };
}

// ---------------------------------------------------------------- measurement helpers

function distributionCounts(snapshot) {
  const d = snapshot?.realtimeEvidence?.render?.workDistribution;
  if (!d?.enabled || !Array.isArray(d.bins)) return null;
  const m = new Map();
  for (const [bucket, count] of d.bins) m.set(bucket, count);
  return { widthNs: d.bucketWidthNs, bins: m };
}

export function percentiles(start, end) {
  if (!start || !end) return null;
  const delta = [];
  let total = 0;
  for (const [bucket, count] of end.bins) {
    const c = count - (start.bins.get(bucket) ?? 0);
    if (c > 0) { delta.push([bucket, c]); total += c; }
  }
  delta.sort((a, b) => a[0] - b[0]);
  if (!total) return { samples: 0 };
  const at = (q) => { let acc = 0; const target = q * total; for (const [b, c] of delta) { acc += c; if (acc >= target) return ((b + 1) * end.widthNs) / 1e6; } return null; };
  let sum = 0; for (const [b, c] of delta) sum += (b + 0.5) * c;
  return { samples: total, meanMs: (sum * end.widthNs) / total / 1e6, p50Ms: at(0.5), p99Ms: at(0.99), p999Ms: at(0.999),
    maxMs: ((delta[delta.length - 1][0] + 1) * end.widthNs) / 1e6, over16_7ms: delta.filter(([b]) => (b * end.widthNs) / 1e6 >= 16.667).reduce((a, [, c]) => a + c, 0) };
}

const browserFields = ['id', 'health', 'steady', 'running', 'gaveUp', 'restartCount', 'consecutiveFailures', 'lastError', 'generation',
  'framesPainted', 'framesHeld', 'framesLate', 'framesMissed', 'framesDropped', 'framesReceived', 'measuredFps', 'width', 'height', 'adapterLuid', 'engine'];
const pick = (o, keys) => Object.fromEntries(keys.filter((k) => o && k in o).map((k) => [k, o[k]]));

function compact(snapshot, elapsedMs) {
  const rt = snapshot?.realtimeEvidence ?? {};
  return {
    t: elapsedMs,
    browsers: (snapshot?.browserSources ?? []).map((b) => pick(b, browserFields)),
    programBuffer: pick(snapshot?.programBuffer, ['status', 'activeFrames', 'generation', 'produced', 'delivered', 'underruns', 'overflows', 'gpuNotReady', 'deadlineMisses', 'outputSequenceGaps']),
    render: pick(rt.render, ['completedSlots', 'skippedSlots', 'deadlineMisses', 'maximumLatenessNs', 'workMaximumNs', 'workTotalNs']),
    programFrame: pick(snapshot?.programFrame, ['frameNumber', 'fps', 'width', 'height', 'health']),
    recording: { state: snapshot?.recording?.lifecycle?.state, proof: pick(snapshot?.recording?.proof, ['programFrameCount', 'recordingMuxVideoFrameCount', 'droppedVideoFrames', 'videoFramesDropped']) },
    zoomSources: (snapshot?.sources ?? []).filter((s) => s.kind === 'zoom').map((s) => pick(s, ['sourceId', 'health', 'width', 'height', 'framesIngested', 'droppedFrames', 'sinceLastNewFrameMs'])),
  };
}

function counterDelta(start, end) {
  const out = {};
  for (const b of end.browsers ?? []) {
    const a = (start.browsers ?? []).find((x) => x.id === b.id) ?? {};
    out[b.id] = {};
    for (const k of ['framesPainted', 'framesHeld', 'framesLate', 'framesMissed', 'framesDropped', 'restartCount']) out[b.id][k] = (b[k] ?? 0) - (a[k] ?? 0);
    out[b.id].generationStart = a.generation; out[b.id].generationEnd = b.generation; out[b.id].healthEnd = b.health; out[b.id].lastErrorEnd = b.lastError;
  }
  return out;
}

// ---------------------------------------------------------------- the run

async function main() {
  const o = parseArgs(process.argv.slice(2));
  if (process.env.CVP_ACCEPTANCE_WRAPPER !== '1') throw new Error('Start this through scripts/qa/browser-acceptance.ps1 (isolated profile, owner-data guard).');
  const logPath = join(o.out, 'run.log');
  const log = (m) => { const line = `${new Date().toISOString()} ${m}`; console.log(line); appendFileSync(logPath, line + '\n'); };
  const result = { schema: 'cef-browser-acceptance-v1', run: o.run, options: { ...o, python: undefined }, startedAt: new Date().toISOString(),
    errors: [], notes: [], kills: [], gpu: [], memory: [], verdict: null };
  const samplesPath = join(o.out, 'samples.ndjson');
  const stopFile = join(o.out, 'STOP');
  let core = null;
  let ownerStop = false;
  const browserIds = [];
  const recordingsDir = join(o.out, 'recordings');
  mkdirSync(recordingsDir, { recursive: true });

  const t0 = Date.now();
  const elapsed = () => Date.now() - t0;
  const activity = startActivitySampler(o.out, log);
  const checkStop = () => {
    if (existsSync(stopFile)) { ownerStop = true; throw new Error('STOP file present (the wrapper saw the owner\'s app or was asked to stop)'); }
    if (quickShellCheck()) { ownerStop = true; throw new Error('a CoreVideo Pro shell started; stopping at once'); }
  };

  try {
    checkStop();
    core = startCore(o, log);
    for (let i = 0; i < 200 && !core.handshake; i++) await sleep(50);
    await core.request('handshake', { protocolVersion: { major: 1, minor: 0 } });
    result.profile = core.handshake?.profile ?? null;
    log(`handshake: ${JSON.stringify(result.profile)?.slice(0, 300)}`);
    if (result.profile && /stub/i.test(String(result.profile.name ?? '')) ) throw new Error('stub core');

    // Fake Zoom feeds (never a real meeting).
    let participants = [];
    if (o.zoom > 0) {
      await core.request('zoom-join', { payload: { meetingNumber: '1234567890', displayName: 'cef-acceptance' } });
      for (let attempt = 0; attempt < 30 && participants.length < o.zoom; attempt++) {
        await sleep(1000);
        const snap = (await core.request('zoom-snapshot')).snapshot;
        participants = (snap?.zoom?.participants ?? snap?.participants ?? [])
          .map((p) => ({ id: String(p.userId ?? p.id ?? ''), name: String(p.displayName ?? p.name ?? '') })).filter((p) => p.id);
      }
      if (participants.length < o.zoom) throw new Error(`fake engine presented ${participants.length} of ${o.zoom} participants`);
      participants = participants.slice(0, o.zoom);
      const subscriptions = [
        { participantId: participants[0].id, kind: 'meeting-audio', purpose: 'program', priority: 0 },
        ...participants.map((p, i) => ({ participantId: p.id, kind: 'participant-video', purpose: 'program', priority: 10 + i })),
      ];
      await core.request('zoom-media-spine-sync', { elapsedMs: elapsed(), spinePayload: {
        readiness: { status: 'ready', platform: 'windows', sdkVersion: 'zoom-engine', checks: [], blockers: [], warnings: [], summary: 'cef acceptance' },
        participants: participants.map((p) => ({ sdkUserId: p.id, displayName: p.name, role: 'guest', videoOn: true, muted: false, talking: true, audioLevel: 60, networkQuality: 'good' })),
        subscriptions, startCapture: true, blocked: false, warnings: [], summary: `${participants.length} fake feeds` } });
      log(`fake Zoom feeds: ${participants.map((p) => p.id).join(',')}`);
    }

    // Browser sources, each its own CEF host.
    const page = pathToFileURL(join(here, 'assets', 'frame-counter.html')).href;
    for (let i = 0; i < o.browsers; i++) {
      const reply = await core.request('browser-add', { payload: { url: page, width: o.width, height: o.height, fps: 60 } });
      const rows = reply.browserSources ?? [];
      const added = rows.map((r) => r.id).filter((id) => !browserIds.includes(id));
      if (added.length !== 1) throw new Error(`browser-add ${i + 1} did not add exactly one source: ${JSON.stringify(rows).slice(0, 400)}`);
      browserIds.push(added[0]);
    }
    log(`browser sources: ${browserIds.join(',')} at ${o.width}x${o.height}`);

    // Program: every browser source at 1:1, offset 272 px to the right per source so each page's
    // code (256x16 at its top-left, the only opaque part besides a disc that never reaches rows
    // 0..71) lands side by side on rows 0..15. Zoom feeds as a row of tiles along the bottom.
    const routes = [];
    participants.forEach((p, i) => routes.push({ routeId: `zoom-${i + 1}`, mode: 'fixed', participantId: p.id, audioRole: i === 0 ? 'mix' : 'none',
      fitMode: 'fill', opacity: 1, zIndex: i, rect: { x: i / Math.max(8, o.zoom), y: 0.8, width: 1 / Math.max(8, o.zoom), height: 0.2 } }));
    browserIds.forEach((id, i) => routes.push({ routeId: `browser-${i + 1}`, mode: 'capture-input', captureDeviceId: id, fitMode: 'fill', opacity: 1,
      zIndex: 20 + i, rect: { x: (i * 272) / o.width, y: 0, width: 1, height: 1 } }));
    result.regions = browserIds.map((id, i) => ({ name: id.replace(':', ''), x: i * 272, y: 0, block: 8 }));
    const renderProfile = { width: o.width, height: o.height, fps: 60, codec: 'h264' };
    const recordingTargets = { renderProfile, targetFolder: recordingsDir, filenamePrefix: `cef-${o.run}`, format: 'mp4', quality: 'high', isoSourceIds: [] };
    await core.sync([
      { type: 'set-verbose-diagnostics', enabled: false },
      { type: 'set-output-profile', width: o.width, height: o.height, fps: 60 },
      { type: 'load-scene-graph', sceneId: `cef-acceptance-${o.run}`, routes },
      ...(o.zoom > 0 ? [{ type: 'sync-audio-routing-matrix', sends: [{ sourceId: 'zoom-mix', busId: 'master', gainDb: 0 }] }] : []),
      { type: 'prepare-encoder-session', preparedAtMs: elapsed(), reason: 'cef acceptance warmup' },
      // No `recording` destination (#1638): a writer opened here, without a session, gets no Program
      // audio and fails "preparation timed out" after 15 s; the recording starts only through
      // start-recording-session below, as the shell does.
      { type: 'start-program-output', destinations: [], isoSourceIds: [] },
      { type: 'set-recording-targets', ...recordingTargets },
    ]);

    // Ready: every browser source live and steady; every fake feed ingesting.
    let snap = null, ready = false;
    const readyDeadline = Date.now() + 120000;
    while (Date.now() < readyDeadline) {
      checkStop();
      snap = await core.snapshot();
      const rows = (snap.browserSources ?? []).filter((b) => browserIds.includes(b.id));
      const browsersOk = rows.length === browserIds.length && rows.every((b) => b.health === 'live' && b.steady === true);
      const zoomOk = o.zoom === 0 || compact(snap, 0).zoomSources.filter((s) => s.health === 'producing' && s.width === 1920 && s.height === 1080).length >= o.zoom;
      if (browsersOk && zoomOk && snap.programBuffer?.status === 'running') { ready = true; break; }
      await sleep(500);
    }
    writeFileSync(join(o.out, 'snapshot-ready.json'), JSON.stringify(snap, null, 1));
    if (!ready) throw new Error(`not ready in 120 s: browsers ${JSON.stringify((snap?.browserSources ?? []).map((b) => pick(b, ['id', 'health', 'steady', 'lastError'])))} zoom ${JSON.stringify(compact(snap, 0).zoomSources).slice(0, 400)} buffer ${snap?.programBuffer?.status}`);
    log(`ready; warmup ${o.warmup} s before the recording starts`);
    // The startup window (host creation to recording start) is recorded, never judged by the verdict:
    // the counters at ready and at the end of the warmup show any startup hold (finding, not hidden).
    result.startup = { atReady: (snap.browserSources ?? []).map((b) => pick(b, browserFields)) };
    await sleep(o.warmup * 1000);
    const afterWarmup = await core.snapshot();
    const takeId = `cef-acceptance-${o.run}`;
    result.startup.afterWarmup = (afterWarmup.browserSources ?? []).map((b) => pick(b, browserFields));

    await core.sync([{ type: 'start-recording-session', ...recordingTargets, sessionId: takeId, startedAtMs: Date.now() }]);
    // #1638: only this take's lifecycle counts. A snapshot can still carry an earlier writer's terminal
    // state right after the start (the shell's previous-session guard does the same).
    const recDeadline = Date.now() + 30000;
    while (Date.now() < recDeadline) {
      snap = await core.snapshot();
      const lifecycle = snap.recording?.lifecycle;
      if (isOwnTake(lifecycle, takeId) && lifecycle.state === 'producing') break;
      if (isOwnTake(lifecycle, takeId) && lifecycle.state === 'failed') throw new Error(`recording failed: ${lifecycle.error ?? snap.recording?.warning ?? ''}`);
      await sleep(250);
    }
    if (!isOwnTake(snap.recording?.lifecycle, takeId) || snap.recording?.lifecycle?.state !== 'producing') {
      throw new Error(`recording not producing: ${snap.recording?.lifecycle?.state} (session ${snap.recording?.lifecycle?.sessionId})`);
    }
    log(`recording producing; settle ${o.settle} s`);
    await sleep(o.settle * 1000);

    // Measured interval.
    const startSnap = await core.snapshot();
    writeFileSync(join(o.out, 'snapshot-start.json'), JSON.stringify(startSnap, null, 1));
    const startCompact = compact(startSnap, 0);
    const startDist = distributionCounts(startSnap);
    const measureStart = Date.now();
    result.measureStartedAt = new Date(measureStart).toISOString();
    const killPlan = o.kills.map((kind, i) => ({ kind, atSeconds: o.killAt[i], done: false }));
    let lastSlow = 0;
    let lastCompact = startCompact;
    const samples = createWriteStream(samplesPath);
    log(`measuring ${o.seconds} s`);
    while (Date.now() - measureStart < o.seconds * 1000) {
      checkStop();
      if (core.closed) throw new Error(`core exited during the run: ${JSON.stringify(core.exitInfo())}`);
      const t = Date.now() - measureStart;
      const s = await core.snapshot();
      lastCompact = compact(s, t);
      samples.write(JSON.stringify(lastCompact) + '\n');
      if (isOwnTake(s.recording?.lifecycle, takeId) && s.recording?.lifecycle?.state !== 'producing') {
        throw new Error(`recording left producing: ${s.recording?.lifecycle?.state} ${s.recording?.warning ?? ''}`);
      }
      if (Date.now() - lastSlow >= 30000) {
        lastSlow = Date.now();
        const table = processTable();
        if (table) {
          const owner = ownerAppRunning(table);
          if (owner.length) { ownerStop = true; writeFileSync(stopFile, 'owner app'); throw new Error(`owner's CoreVideo Pro is running (${owner.map((p) => `${p.Name} ${p.ProcessId}`).join(', ')}); stopping at once`); }
          const { mine, typeOf } = classifyOurs(table, core.child.pid);
          const self = table.find((p) => p.ProcessId === core.child.pid);
          const rows = [self, ...mine].filter(Boolean).map((p) => ({ pid: p.ProcessId, name: p.Name, type: p.Name === 'corevideo-native.exe' ? 'core' : typeOf(p), workingSetMB: Math.round(p.WorkingSetSize / 1048576), privateMB: Math.round(Number(p.PrivatePageCount) / 1048576) }));
          result.memory.push({ t, processes: rows, totalPrivateMB: rows.reduce((a, r) => a + r.privateMB, 0) });
        }
        const g = gpuSample();
        if (g) result.gpu.push({ t, ...g });
      }
      for (const k of killPlan) {
        if (k.done || t < k.atSeconds * 1000) continue;
        k.done = true;
        result.kills.push(await killAndObserve(core, k.kind, browserIds[0], log, measureStart, o));
      }
      await sleep(1000);
    }
    samples.end();
    const endSnap = await core.snapshot();
    writeFileSync(join(o.out, 'snapshot-end.json'), JSON.stringify(endSnap, null, 1));
    const endCompact = compact(endSnap, Date.now() - measureStart);
    result.measuredSeconds = (Date.now() - measureStart) / 1000;
    result.renderWork = percentiles(startDist, distributionCounts(endSnap));
    result.browserCounters = counterDelta(startCompact, endCompact);
    const delta = (a, b, keys) => Object.fromEntries(keys.map((k) => [k, (b?.[k] ?? 0) - (a?.[k] ?? 0)]));
    result.programBuffer = { start: startCompact.programBuffer, end: endCompact.programBuffer,
      delta: delta(startCompact.programBuffer, endCompact.programBuffer, ['produced', 'delivered', 'underruns', 'overflows', 'gpuNotReady', 'deadlineMisses', 'outputSequenceGaps']) };
    result.render = delta(startCompact.render, endCompact.render, ['completedSlots', 'skippedSlots', 'deadlineMisses']);
    result.render.maximumLatenessNs = endCompact.render.maximumLatenessNs; result.render.workMaximumNs = endCompact.render.workMaximumNs;
    result.zoomEnd = endCompact.zoomSources;
    log(`measured ${result.measuredSeconds.toFixed(0)} s; render p99 ${result.renderWork?.p99Ms} ms`);
  } catch (e) {
    result.errors.push(e.message);
    log(`ERROR ${e.message}`);
  } finally {
    // The judged window (for machine activity) ends here: the recording stops next.
    result.recordingStoppedAt = new Date().toISOString();
    // Stop the recording, remove the sources, stop the core, then make sure nothing of ours is left.
    if (core && !core.closed) {
      try {
        let s = (await core.sync([{ type: 'stop-recording-session', reason: 'cef acceptance complete' }])).snapshot;
        for (let i = 0; i < 400 && !['completed', 'failed', 'idle', undefined].includes(s?.recording?.lifecycle?.state); i++) { await sleep(250); s = await core.snapshot(); }
        result.recordingFinal = { state: s?.recording?.lifecycle?.state, programPath: s?.recording?.programPath ?? (s?.recording?.streams ?? []).find((x) => x.kind === 'program')?.path ?? null,
          proof: s?.recording?.proof ?? null, warning: s?.recording?.warning ?? null };
        writeFileSync(join(o.out, 'snapshot-final.json'), JSON.stringify(s, null, 1));
      } catch (e) { result.errors.push(`stop recording: ${e.message}`); }
      for (const id of browserIds) { try { await core.request('browser-remove', { payload: { browserId: id } }); } catch (e) { result.notes.push(`browser-remove ${id}: ${e.message}`); } }
    }
    if (core) {
      const corePid = core.child.pid;
      result.coreStop = await core.stop();
      await sleep(2000);
      const table = processTable();
      if (table) {
        const leftovers = table.filter((p) => (p.CommandLine ?? '').includes(`--core-pid ${corePid}`) || p.ParentProcessId === corePid);
        const leftoverTrees = leftovers.flatMap((p) => [p, ...descendants(table, p.ProcessId)]);
        if (leftoverTrees.length) {
          result.errors.push(`leftover processes after core stop: ${leftoverTrees.map((p) => `${p.Name} ${p.ProcessId}`).join(', ')}`);
          for (const p of leftovers) taskkillTree(p.ProcessId);
        }
      }
    }
    result.ownerStop = ownerStop;
  }

  // What else ran on the box in the run window (#1609). Before the verdict decode, which is ours.
  result.machineActivity = await judgeActivity(activity, o.out, result.startedAt, result.recordingStoppedAt ?? new Date().toISOString(), log);
  if (['UNKNOWN', 'INCOMPLETE'].includes(result.machineActivity.verdict)) {
    result.errors.push(`machine activity ${result.machineActivity.verdict}: ${(result.machineActivity.problems ?? []).join('; ') || result.machineActivity.error}`);
  }

  // Judge the recording (after the core has stopped, so decoding never competes with the show).
  const programPath = result.recordingFinal?.programPath ?? findRecording(recordingsDir);
  if (programPath && existsSync(programPath) && !ownerStop) {
    result.recordingPath = programPath;
    result.recordingBytes = statSync(programPath).size;
    const python = o.python ?? 'python';
    const args = [join(here, 'browser-frame-verdict.py'), '--recording', programPath, '--json', join(o.out, 'verdict.json'),
      ...(o.kills.length ? ['--expect-gaps', String(o.kills.length)] : []),
      ...(result.regions ?? []).flatMap((r) => ['--region', `${r.name}:${r.x},${r.y},${r.block}`])];
    log(`verdict: ${python} ${args.join(' ')}`);
    const v = spawnSync(python, args, { encoding: 'utf8', windowsHide: true, maxBuffer: 64 * 1024 * 1024 });
    result.verdictOutput = (v.stdout ?? '') + (v.stderr ?? '');
    result.verdict = v.status === 0 ? 'PASS' : v.status === 1 ? 'FAIL' : 'NOT JUDGED';
    log(result.verdictOutput.trim());
  } else {
    result.verdict = 'NOT JUDGED';
    result.notes.push(ownerStop ? 'stopped for the owner; not judged' : 'no Program recording found');
  }
  // Load can only add defects: a PASS under load is PASS (load listed); a FAIL under load is TAINTED.
  Object.assign(result, applyMachineActivity(result));
  if (result.loadDuringRun?.length) {
    log(result.verdict === 'TAINTED'
      ? `TAINTED (the recording alone judged ${result.judgedVerdict}); overlapping load, see machine-activity.txt:`
      : `${result.verdict} under load; overlapping, see machine-activity.txt:`);
    for (const f of result.loadDuringRun) log(`  [${f.category}] ${f.what}`);
  }
  result.endedAt = new Date().toISOString();
  writeFileSync(join(o.out, 'summary.json'), JSON.stringify(result, null, 2));
  log(`RESULT ${o.run}: verdict ${result.verdict}${result.judgedVerdict ? ` (recording ${result.judgedVerdict})` : ''}; machine activity ${result.machineActivity.verdict}; errors ${result.errors.length ? result.errors.join(' | ') : 'none'}`);
  process.exitCode = exitCodeFor(result, ownerStop);
}

// ---------------------------------------------------------------- machine activity (#1609)

function startActivitySampler(out, log) {
  const stopFile = join(out, 'machine-activity.stop');
  // This runner and the wrapper that started it are the run; the sampler adds their descendants
  // (the core, its hosts and CEF processes) by parent pid and never lists them.
  const args = ['-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', join(here, 'machine-activity.ps1'), '-Sample',
    '-Out', out, '-StopFile', stopFile, '-OwnPids', `${process.pid},${process.ppid}`, '-ParentPid', String(process.pid)];
  const err = openSync(join(out, 'machine-activity.err.log'), 'a');
  const child = spawn('powershell.exe', args, { windowsHide: true, stdio: ['ignore', 'ignore', err] });
  log(`machine activity sampler pid ${child.pid}`);
  return { child, stopFile, exited: new Promise((r) => child.on('exit', (code) => r(code))) };
}

async function judgeActivity(activity, out, from, to, log) {
  try {
    writeFileSync(activity.stopFile, 'stop');
    const code = await Promise.race([activity.exited, sleep(30000).then(() => 'timeout')]);
    if (code === 'timeout') { try { activity.child.kill(); } catch { /* ours */ } }
    const r = spawnSync('powershell.exe', ['-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-File', join(here, 'machine-activity.ps1'),
      '-Judge', '-Out', out, '-From', from, '-To', to], { encoding: 'utf8', windowsHide: true, timeout: 180000, maxBuffer: 16 * 1024 * 1024 });
    const path = join(out, 'machine-activity.json');
    if (r.status !== 0 || !existsSync(path)) return { verdict: 'UNKNOWN', error: `machine-activity.ps1 -Judge exit ${r.status}: ${(r.stderr ?? '').trim().slice(0, 400)}` };
    const a = JSON.parse(readFileSync(path, 'utf8').replace(/^\uFEFF/, ''));
    const problems = a.problems ?? [];
    const verdict = a.verdict === 'CLEAN' && problems.length ? 'INCOMPLETE' : a.verdict;
    log(`machine activity ${verdict} for ${from} .. ${to}: ${(a.overlapping ?? []).length} overlapping, ${(a.informational ?? []).length} informational, samples ${a.samples?.count}${problems.length ? `; problems: ${problems.join('; ')}` : ''}`);
    return { verdict, window: a.window, overlapping: (a.overlapping ?? []).map((f) => ({ category: f.category, start: f.start, end: f.end, what: f.what })),
      informationalCount: (a.informational ?? []).length, samples: a.samples, problems, file: 'machine-activity.json' };
  } catch (e) {
    return { verdict: 'UNKNOWN', error: e.message };
  }
}

// The core names a take's lifecycle `<sessionId>:<epoch>:<generation>` (or exactly the sessionId).
export function isOwnTake(lifecycle, takeId) {
  const id = String(lifecycle?.sessionId ?? '');
  return id === takeId || id.startsWith(`${takeId}:`);
}

function findRecording(dir) {
  const walk = (d) => readdirSync(d, { withFileTypes: true }).flatMap((e) => e.isDirectory() ? walk(join(d, e.name)) : [join(d, e.name)]);
  try { return walk(dir).filter((f) => /program.*\.mp4$/i.test(f) || /\.mp4$/i.test(f)).sort((a, b) => statSync(b).size - statSync(a).size)[0] ?? null; } catch { return null; }
}

// Run C: kill one process of OUR first browser source's host tree and watch the core react.
async function killAndObserve(core, kind, browserId, log, measureStart, o) {
  const record = { kind, browserId, atMs: Date.now() - measureStart };
  const table = processTable();
  if (!table) { record.error = 'process table unavailable'; return record; }
  const { hosts, cef, typeOf } = classifyOurs(table, core.child.pid);
  // The first browser source's host is the oldest host of ours (one source per host).
  const host = hosts.sort((a, b) => a.ProcessId - b.ProcessId)[0];
  if (!host) { record.error = 'no host of ours found'; return record; }
  const tree = descendants(table, host.ProcessId);
  let target = null;
  if (kind === 'host') target = host;
  else if (kind === 'renderer') target = tree.find((p) => typeOf(p) === 'renderer');
  else if (kind === 'gpu') target = tree.find((p) => typeOf(p) === 'gpu-process');
  if (!target) { record.error = `no ${kind} process under host ${host.ProcessId}`; record.tree = tree.map((p) => `${p.ProcessId} ${typeOf(p)}`); return record; }
  if (!(target.CommandLine ?? '').length || !descendants(table, core.child.pid).some((p) => p.ProcessId === target.ProcessId)) { record.error = 'target is not ours'; return record; }
  record.targetPid = target.ProcessId;
  record.targetType = typeOf(target);
  record.hostPid = host.ProcessId;
  const before = await core.snapshot();
  const beforeDist = distributionCounts(before);
  record.before = (before.browserSources ?? []).find((b) => b.id === browserId);
  log(`kill ${kind}: pid ${target.ProcessId} (${record.targetType}) of host ${host.ProcessId}`);
  spawnSync('taskkill', ['/F', '/PID', String(target.ProcessId)], { windowsHide: true });
  record.killedAtMs = Date.now() - measureStart;
  const trace = [];
  const t0 = Date.now();
  let lastHealth = null;
  while (Date.now() - t0 < 30000) {
    const s = await core.snapshot();
    const row = (s.browserSources ?? []).find((b) => b.id === browserId);
    const key = `${row?.health}|${row?.steady}|${row?.generation}|${row?.lastError}`;
    if (key !== lastHealth) { trace.push({ ms: Date.now() - t0, ...pick(row, ['health', 'steady', 'generation', 'restartCount', 'consecutiveFailures', 'lastError', 'running']) }); lastHealth = key; }
    await sleep(100);
  }
  const after = await core.snapshot();
  record.healthTrace = trace;
  record.after = (after.browserSources ?? []).find((b) => b.id === browserId);
  record.renderWorkDuring = percentiles(beforeDist, distributionCounts(after));
  record.recovered = record.after?.health === 'live' && record.after?.steady === true;
  log(`kill ${kind}: ${trace.map((x) => `${x.ms}ms ${x.health}${x.steady ? '/steady' : ''} gen${x.generation} ${x.lastError ?? ''}`).join(' -> ')}`);
  return record;
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  main().catch((e) => { console.error(e.stack ?? e.message); process.exitCode = 2; });
}

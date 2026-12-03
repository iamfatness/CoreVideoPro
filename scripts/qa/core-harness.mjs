// Shared, importable harness for driving a real corevideo-native over its stdio
// JSON-line RPC, and for receiving an output on a LOCAL sink. Written once so a
// QA script never embeds another private copy of the spawn/RPC/shutdown code.
//
// Guarantees (each is pinned by scripts/tests/core-harness.test.mjs):
//   - every request has a timeout and rejects; nothing waits forever;
//   - a core that dies, prints garbage or ignores stdin closing never hangs a run:
//     stop() asks (stdin end), waits up to graceMs, then SIGKILLs, then waits up to
//     killMs, and reports what it had to do;
//   - the sink only ever binds/connects to 127.0.0.1 (callers pass a local URL;
//     no third-party endpoint is reachable from here).
//
// CONSOLIDATION TARGETS (not touched here, they run on the Windows rig and must be
// moved onto this module by a later change made and exercised there): each of these
// has its own private copy of the same spawn/RPC/shutdown code:
//   scripts/validate-gpu-encode.mjs (core spawn + SRT/RTMP/HLS local sinks),
//   scripts/qa/program-buffer-smoke.mjs, scripts/qa/collect-runtime-snapshots.mjs,
//   scripts/validate-record-stream.mjs, scripts/validate-av-clap.mjs,
//   scripts/native-recording-proof.mjs, scripts/validate-multiview.mjs and the
//   other scripts/validate-*.mjs that spawn corevideo-native.
import { spawn } from 'node:child_process';

const MAX_LINE = 4 * 1024 * 1024;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// Process groups. Every child (the core, a sink) is started in its OWN group so that
// killing the group also kills what the child spawned (the core owns a Zoom engine
// child). A SIGINT/SIGTERM to this process, or this process exiting, kills every live
// group: a QA run that is interrupted must not leave a fake engine or a listener behind.
const liveGroups = new Set();
let handlersInstalled = false;
const killGroup = (pid, signal = 'SIGKILL') => {
  try { process.kill(-pid, signal); } catch { /* the group is gone */ }
};
function installSignalHandlers() {
  if (handlersInstalled) return;
  handlersInstalled = true;
  const reapAll = () => { for (const pid of liveGroups) killGroup(pid); };
  process.on('exit', reapAll);
  for (const [signal, code] of [['SIGINT', 130], ['SIGTERM', 143]])
    process.on(signal, () => { reapAll(); process.exit(code); });
}
function track(child) {
  installSignalHandlers();
  liveGroups.add(child.pid);
  child.once('close', () => { killGroup(child.pid); liveGroups.delete(child.pid); });
}

export function startCore({ corePath, args = [], env = {}, cwd, requestTimeoutMs = 30000, stderrLimit = 65536 }) {
  const child = spawn(corePath, args, {
    cwd, env: { ...process.env, ...env }, stdio: ['pipe', 'pipe', 'pipe'], detached: true,
  });
  track(child);
  const pending = new Map();
  let nextId = 0, buffer = '', stderrTail = '', handshake = null, closed = false, exitInfo = null;
  let failure = null;
  const failAll = (error) => {
    failure ??= error;
    for (const entry of pending.values()) { clearTimeout(entry.timer); entry.reject(error); }
    pending.clear();
  };
  const exited = new Promise((resolve) => child.once('close', (code, signal) => {
    closed = true; exitInfo = { code, signal };
    failAll(new Error(`core exited (${code ?? signal})`));
    resolve(exitInfo);
  }));
  child.on('error', (e) => failAll(e));
  child.stdin.on('error', (e) => failAll(e));
  child.stderr.on('data', (c) => { stderrTail = (stderrTail + c.toString()).slice(-stderrLimit); });
  child.stdout.on('data', (chunk) => {
    buffer += chunk.toString();
    let nl;
    while ((nl = buffer.indexOf('\n')) >= 0) {
      const line = buffer.slice(0, nl).trim(); buffer = buffer.slice(nl + 1);
      if (!line) continue;
      let msg;
      try { msg = JSON.parse(line); } catch { continue; }  // a garbled line is ignored, never fatal
      if (msg.type === 'handshake') handshake = msg;
      const entry = pending.get(String(msg.id));
      if (!entry) continue;
      clearTimeout(entry.timer); pending.delete(String(msg.id));
      if (msg.ok === false) entry.reject(new Error(`${entry.type} failed: ${msg.error?.message ?? JSON.stringify(msg.error ?? msg).slice(0, 500)}`));
      else entry.resolve(msg);
    }
    if (buffer.length > MAX_LINE) { failAll(new Error('RPC line exceeds bound')); killGroup(child.pid); }
  });

  const request = (type, fields = {}, timeoutMs = requestTimeoutMs) => new Promise((resolve, reject) => {
    if (failure) { reject(failure); return; }
    const id = `harness-${++nextId}`;
    const timer = setTimeout(() => { pending.delete(id); reject(new Error(`${type} timed out after ${timeoutMs} ms`)); }, timeoutMs);
    pending.set(id, { resolve, reject, timer, type });
    try { child.stdin.write(`${JSON.stringify({ id, type, ...fields })}\n`); }
    catch (e) { clearTimeout(timer); pending.delete(id); reject(e); }
  });

  return {
    child,
    request,
    get handshake() { return handshake; },
    get stderrTail() { return stderrTail; },
    get exited() { return closed; },
    exitInfo: () => exitInfo,
    // Sends a protocol handshake; resolves with the response.
    hello: () => request('handshake', { protocolVersion: { major: 1, minor: 0 } }),
    sync: (commands, timeoutMs) => request('media-core-sync', { commands }, timeoutMs),
    // The core's sessionState object (what GET /snapshot serves).
    snapshot: async (timeoutMs) => (await request('snapshot', {}, timeoutMs)).snapshot,
    // Clean shutdown with a hard bound. Never throws, never hangs.
    async stop({ graceMs = 3000, killMs = 2000 } = {}) {
      const report = { forced: false, confirmed: true };
      if (!closed) {
        try { child.stdin.end(); } catch { /* already closed */ }
        await Promise.race([exited, sleep(graceMs)]);
      }
      if (!closed) {
        report.forced = true;
        killGroup(child.pid);
        await Promise.race([exited, sleep(killMs)]);
      }
      killGroup(child.pid);  // whatever the core left running (its engine child)
      if (!closed) report.confirmed = false;
      report.exit = exitInfo;
      return report;
    },
  };
}

// A receiving process (an ffmpeg listener) on a LOCAL address. The caller supplies
// the binary and arguments; `assertLocalUrl` refuses anything but 127.0.0.1/localhost.
export function assertLocalUrl(url) {
  const m = /^[a-z0-9+.-]+:\/\/([^/:?#]+)/i.exec(url);
  if (!m || !['127.0.0.1', 'localhost'].includes(m[1].toLowerCase()))
    throw new Error(`refusing non-local sink endpoint: ${url}`);
}

export function startLocalSink({ bin, args, url, file }) {
  if (url) assertLocalUrl(url);
  // Every argument that is a URL is checked too: the endpoint may travel in `-i`.
  for (const arg of args) if (/^[a-z][a-z0-9+.-]*:\/\//i.test(arg)) assertLocalUrl(arg);
  const child = spawn(bin, args, { stdio: ['ignore', 'ignore', 'pipe'], detached: true });
  track(child);
  let stderr = '', closed = false, exitInfo = null;
  child.stderr.on('data', (c) => { stderr = (stderr + c.toString()).slice(-65536); });
  const exited = new Promise((resolve) => {
    child.once('error', (e) => { stderr += String(e); closed = true; exitInfo = { code: null, signal: null, error: String(e) }; resolve(exitInfo); });
    child.once('close', (code, signal) => { closed = true; exitInfo = { code, signal }; resolve(exitInfo); });
  });
  return {
    child, file,
    get stderr() { return stderr; },
    get exited() { return closed; },
    exitInfo: () => exitInfo,
    // Waits up to `waitMs` for a natural finish, then terminates (SIGTERM, then SIGKILL).
    async stop({ waitMs = 5000, termMs = 2000, killMs = 2000 } = {}) {
      const report = { forced: false, confirmed: true };
      if (!closed) await Promise.race([exited, sleep(waitMs)]);
      if (!closed) { report.forced = true; killGroup(child.pid, 'SIGTERM'); await Promise.race([exited, sleep(termMs)]); }
      if (!closed) { killGroup(child.pid); await Promise.race([exited, sleep(killMs)]); }
      if (!closed) report.confirmed = false;
      report.exit = exitInfo;
      return report;
    },
  };
}

// FFmpeg SRT listener that records exactly what arrives (-c copy: no re-encode that
// could hide a gap), bound to loopback only.
export function srtListenerArgs({ port, file, seconds, listenTimeoutSec = 30 }) {
  const url = `srt://127.0.0.1:${port}?mode=listener&transtype=live&listen_timeout=${listenTimeoutSec * 1_000_000}`;
  return { url, args: ['-hide_banner', '-loglevel', 'warning', '-y', '-fflags', '+genpts', '-i', url,
    '-t', String(seconds), '-c', 'copy', '-f', 'mpegts', file] };
}

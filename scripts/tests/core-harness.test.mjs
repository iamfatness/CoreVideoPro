import test from 'node:test';
import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { spawn, spawnSync } from 'node:child_process';
import { randomUUID } from 'node:crypto';
import { startCore, startLocalSink, assertLocalUrl, srtListenerArgs } from '../qa/core-harness.mjs';

const fake = fileURLToPath(new URL('./fixtures/fake-core.mjs', import.meta.url));
const core = (mode, extra = {}) => startCore({ corePath: process.execPath, args: [fake], env: { FAKE_CORE_MODE: mode }, ...extra });

test('request/response, snapshot and a rejected command', async () => {
  const c = core('ok');
  try {
    const hello = await c.hello();
    assert.equal(hello.ok, true);
    assert.equal((await c.snapshot()).programBuffer.status, 'running');
    await assert.rejects(c.request('bad'), /nope/);
    assert.equal(c.handshake.profile, 'fake');
  } finally { assert.equal((await c.stop()).forced, false); }
});

test('a request to a core that never answers times out instead of hanging', async () => {
  const c = core('hang');
  const started = Date.now();
  await assert.rejects(c.request('snapshot', {}, 200), /timed out/);
  assert.ok(Date.now() - started < 3000);
  assert.equal((await c.stop({ graceMs: 200 })).confirmed, true);
});

test('stop() force-kills a core that ignores stdin closing, within the bound', async () => {
  const c = core('ignore-stdin-close');
  await c.hello();
  const started = Date.now();
  const report = await c.stop({ graceMs: 300, killMs: 2000 });
  assert.equal(report.forced, true);
  assert.equal(report.confirmed, true);
  assert.ok(Date.now() - started < 4000);
  assert.equal(c.exited, true);
});

test('a core that dies fails the pending and later requests', async () => {
  const c = core('die');
  await assert.rejects(c.request('snapshot', {}, 5000), /core exited/);
  await assert.rejects(c.request('snapshot', {}, 5000), /core exited/);
  await c.stop();
});

test('a garbled stdout line is ignored, the handshake after it still counts', async () => {
  const c = core('garbage');
  await new Promise((r) => setTimeout(r, 300));
  assert.equal(c.handshake?.profile, 'fake');
  await c.stop();
});

test('the sink refuses any endpoint that is not loopback', () => {
  assert.doesNotThrow(() => assertLocalUrl('srt://127.0.0.1:9000?mode=listener'));
  assert.doesNotThrow(() => assertLocalUrl('http://localhost:9000/x'));
  for (const bad of ['srt://example.com:9000', 'rtmp://a.rtmp.youtube.com/live2', 'srt://0.0.0.0:9000', 'srt://10.0.0.5:1'])
    assert.throws(() => startLocalSink({ bin: process.execPath, args: ['-e', ''], url: bad }), /non-local/);
  assert.match(srtListenerArgs({ port: 9000, file: '/x.ts', seconds: 5 }).url, /^srt:\/\/127\.0\.0\.1:9000/);
});

test('sink stop() terminates a receiver that never finishes, within the bound', async () => {
  const sink = startLocalSink({ bin: process.execPath, args: ['-e', 'setInterval(()=>{},1000)'], url: 'srt://127.0.0.1:1' });
  const started = Date.now();
  const report = await sink.stop({ waitMs: 200, termMs: 1500, killMs: 1500 });
  assert.equal(report.forced, true);
  assert.equal(report.confirmed, true);
  assert.ok(Date.now() - started < 4000);
});

const alive = (pid) => { try { process.kill(pid, 0); return true; } catch { return false; } };
const waitDead = async (pids, ms = 3000) => {
  const end = Date.now() + ms;
  while (Date.now() < end && pids.some(alive)) await new Promise((r) => setTimeout(r, 50));
  return pids.filter(alive);
};
const runnerPath = fileURLToPath(new URL('./fixtures/harness-runner.mjs', import.meta.url));

for (const signal of ['SIGTERM', 'SIGINT']) {
  test(`${signal} to the harness's process kills the core and the core's child (no orphans)`, async () => {
    const marker = randomUUID();
    const runner = spawn(process.execPath, [runnerPath], { env: { ...process.env, FAKE_MARKER: marker }, stdio: ['ignore', 'pipe', 'inherit'] });
    let out = '';
    const ready = new Promise((resolve, reject) => {
      runner.stdout.on('data', (c) => { out += c; const m = /READY (\d+) (\d+)/.exec(out); if (m) resolve([Number(m[1]), Number(m[2])]); });
      runner.once('exit', () => reject(new Error(`runner exited early: ${out}`)));
      setTimeout(() => reject(new Error('runner never became ready')), 10000);
    });
    const [corePid, grandchildPid] = await ready;
    assert.ok(alive(corePid) && alive(grandchildPid));
    assert.equal(spawnSync('pgrep', ['-f', marker]).status, 0, 'the marker process exists before the signal');
    const exited = new Promise((r) => runner.once('exit', (code, sig) => r({ code, sig })));
    runner.kill(signal);
    await exited;
    const survivors = await waitDead([corePid, grandchildPid]);
    if (survivors.length) for (const p of survivors) { try { process.kill(p, 'SIGKILL'); } catch { /* gone */ } }
    assert.deepEqual(survivors, [], 'core and grandchild must be gone');
    assert.equal(spawnSync('pgrep', ['-f', marker]).status, 1, 'no process with the marker remains');
  });
}

test('stop() also reaps the core\'s children, not only the core', async () => {
  const marker = randomUUID();
  const c = startCore({ corePath: process.execPath, args: [fake], env: { FAKE_CORE_MODE: 'spawn-grandchild', FAKE_MARKER: marker } });
  for (let i = 0; i < 100 && !c.handshake; i += 1) await new Promise((r) => setTimeout(r, 50));
  const grandchildPid = c.handshake?.grandchildPid;
  assert.ok(alive(grandchildPid));
  await c.stop();
  assert.deepEqual(await waitDead([grandchildPid]), []);
});

test('the sink checks every argument that is a URL, not only `url`', () => {
  assert.throws(() => startLocalSink({ bin: process.execPath, args: ['-e', '', 'srt://example.com:1'] }), /non-local/);
  assert.throws(() => startLocalSink({ bin: process.execPath, args: ['-i', 'rtmp://live.example.com/x'], url: 'srt://127.0.0.1:1' }), /non-local/);
  assert.doesNotThrow(() => { const s = startLocalSink({ bin: process.execPath, args: ['-e', ''], url: 'srt://127.0.0.1:1' }); s.child.kill(); });
});

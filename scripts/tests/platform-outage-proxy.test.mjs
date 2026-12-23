// Platform outage proxy and the drill's CoreVideo account guard (platform phase 2, Task 12; docs/qa/outputs-drill.md
// "Owner data", docs/reference/cvp-licence.md "QA tools").
//
// The proxy is an HTTP CONNECT proxy for COREVIDEO_PLATFORM_HTTP_PROXY. It tunnels only to manage.corevideo.io:443, so TLS stays
// end to end and it never sees a token. These tests inject the upstream connect (a local echo server stands in for the platform),
// so they need no network. The owner-folder test dot-sources scripts/qa/outputs-drill-lib.ps1 in Windows PowerShell 5.1
// (powershell.exe; this PC and CI's Windows runner have no pwsh) and is skipped off Windows.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdtempSync, rmSync, writeFileSync, mkdirSync } from 'node:fs';
import net from 'node:net';
import { tmpdir } from 'node:os';
import { dirname, join } from 'node:path';
import { test } from 'node:test';
import { fileURLToPath } from 'node:url';

import { PLATFORM_HOST, PLATFORM_PORT, startOutageProxy } from '../qa/platform-outage-proxy.mjs';

const repoRoot = join(dirname(fileURLToPath(import.meta.url)), '..', '..');
const SECRET = 'cvr_not-a-real-refresh-credential';

// A local stand-in for the platform: echoes every byte back.
async function startEcho() {
  const sockets = new Set();
  const server = net.createServer((socket) => {
    sockets.add(socket);
    socket.on('close', () => sockets.delete(socket));
    socket.on('error', () => {});
    socket.pipe(socket);
  });
  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
  return {
    port: server.address().port,
    close: () => {
      for (const s of sockets) s.destroy();
      return new Promise((resolve) => server.close(resolve));
    },
  };
}

async function startProxy(mode, echoPort) {
  const events = [];
  const dialled = [];
  const proxy = await startOutageProxy({
    port: 0,
    mode,
    log: (event) => events.push(event),
    connect: (port, host) => {
      dialled.push(`${host}:${port}`);
      return net.connect(echoPort, '127.0.0.1');
    },
  });
  return { proxy, events, dialled };
}

// Opens a socket, sends a CONNECT, and resolves with what happened within `ms`:
// { status, head, closed, socket } (status null when nothing was answered).
function connectThrough(port, target, ms = 400) {
  return new Promise((resolve) => {
    const socket = net.connect(port, '127.0.0.1');
    let head = '';
    let closed = false;
    let settled = false;
    const finish = () => {
      if (settled) return;
      settled = true;
      const match = /^HTTP\/1\.[01] (\d{3})/.exec(head);
      resolve({ status: match ? Number(match[1]) : null, head, closed, socket });
    };
    socket.on('data', (chunk) => {
      head += chunk.toString('latin1');
      if (head.includes('\r\n\r\n')) finish();
    });
    socket.on('error', () => { closed = true; finish(); });
    socket.on('close', () => { closed = true; finish(); });
    socket.on('connect', () => socket.write(`CONNECT ${target} HTTP/1.1\r\nHost: ${target}\r\n\r\n`));
    setTimeout(finish, ms);
  });
}

function roundTrip(socket, text, ms = 400) {
  return new Promise((resolve) => {
    let got = '';
    const onData = (chunk) => { got += chunk.toString('latin1'); if (got.length >= text.length) done(); };
    const done = () => { socket.off('data', onData); resolve(got); };
    socket.on('data', onData);
    socket.write(text);
    setTimeout(done, ms);
  });
}

async function setMode(port, mode) {
  const answer = await fetch(`http://127.0.0.1:${port}/__mode`, { method: 'POST', body: JSON.stringify({ mode }) });
  return { status: answer.status, body: await answer.json() };
}

test('proxy tunnels only manage.corevideo.io:443', async () => {
  const echo = await startEcho();
  const { proxy, events, dialled } = await startProxy('pass', echo.port);
  try {
    assert.equal(PLATFORM_HOST, 'manage.corevideo.io');
    assert.equal(PLATFORM_PORT, 443);
    for (const target of ['example.com:443', 'manage.corevideo.io:80', 'corevideo.iamfatness.us:443', 'manage.corevideo.io.evil.test:443',
      '127.0.0.1:443', 'manage.corevideo.io']) {
      const refused = await connectThrough(proxy.port, target);
      assert.equal(refused.status, 403, `${target} must be refused`);
      refused.socket.destroy();
    }
    assert.deepEqual(dialled, [], 'a refused target is never dialled');

    // A plain (non-CONNECT) proxy request is refused too: the proxy forwards nothing but the one tunnel.
    const plain = await fetch(`http://127.0.0.1:${proxy.port}/`, { method: 'GET' });
    assert.equal(plain.status, 403);

    const tunnel = await connectThrough(proxy.port, 'MANAGE.corevideo.io:443');
    assert.equal(tunnel.status, 200);
    assert.deepEqual(dialled, ['manage.corevideo.io:443']);
    assert.equal(await roundTrip(tunnel.socket, SECRET), SECRET, 'bytes pass both ways untouched');
    tunnel.socket.destroy();

    // The log holds the mode, the connection count and the outcome only: never a byte of the tunnel, never a target.
    const text = JSON.stringify(events);
    assert.ok(!text.includes(SECRET), 'tunnel bytes were logged');
    assert.ok(!text.includes('example.com'), 'a refused target was logged');
    for (const event of events) {
      for (const key of Object.keys(event)) assert.ok(['event', 'mode', 'connections', 'outcome', 'port'].includes(key), `unexpected log field ${key}`);
    }
    assert.ok(events.some((e) => e.outcome === 'refused-target'));
    assert.ok(events.some((e) => e.outcome === 'tunnelled'));
  } finally {
    await proxy.close();
    await echo.close();
  }
});

test('hang mode accepts and never forwards; reset destroys; 503 answers 503', async () => {
  const echo = await startEcho();
  const { proxy, events, dialled } = await startProxy('pass', echo.port);
  try {
    // A tunnel opened in pass mode, as .NET's pooled connection would be.
    const pooled = await connectThrough(proxy.port, 'manage.corevideo.io:443');
    assert.equal(pooled.status, 200);
    assert.equal(await roundTrip(pooled.socket, 'before'), 'before');

    assert.deepEqual(await setMode(proxy.port, 'hang'), { status: 200, body: { mode: 'hang' } });
    // The pooled tunnel goes silent but stays open.
    assert.equal(await roundTrip(pooled.socket, 'during-hang'), '', 'a hung tunnel still forwarded');
    assert.equal(pooled.socket.destroyed, false, 'hang must not close the pooled tunnel');
    // A new CONNECT is accepted and never answered, and nothing is dialled.
    const dialledBefore = dialled.length;
    const hung = await connectThrough(proxy.port, 'manage.corevideo.io:443', 600);
    assert.equal(hung.status, null);
    assert.equal(hung.closed, false);
    assert.equal(dialled.length, dialledBefore, 'hang mode dialled the platform');
    hung.socket.destroy();

    assert.equal((await setMode(proxy.port, 'reset')).body.mode, 'reset');
    const reset = await connectThrough(proxy.port, 'manage.corevideo.io:443');
    assert.equal(reset.status, null);
    assert.equal(reset.closed, true, 'reset must destroy the socket');
    await new Promise((resolve) => setTimeout(resolve, 50));
    assert.equal(pooled.socket.destroyed || pooled.closed, true, 'reset must also drop the hung pooled tunnel');

    assert.equal((await setMode(proxy.port, '503')).body.mode, '503');
    const unavailable = await connectThrough(proxy.port, 'manage.corevideo.io:443');
    assert.equal(unavailable.status, 503);
    unavailable.socket.destroy();

    assert.equal((await setMode(proxy.port, 'pass')).body.mode, 'pass');
    const again = await connectThrough(proxy.port, 'manage.corevideo.io:443');
    assert.equal(again.status, 200);
    assert.equal(await roundTrip(again.socket, 'after'), 'after');
    again.socket.destroy();

    const bad = await setMode(proxy.port, 'sometimes');
    assert.equal(bad.status, 400);
    assert.equal(proxy.mode, 'pass', 'an unknown mode changes nothing');

    const outcomes = events.filter((e) => e.event === 'connection').map((e) => e.outcome);
    for (const expected of ['tunnelled', 'hung', 'reset', '503']) assert.ok(outcomes.includes(expected), `no ${expected} outcome logged`);
    assert.deepEqual(events.filter((e) => e.event === 'mode').map((e) => e.mode), ['hang', 'reset', '503', 'pass']);
    const counts = events.filter((e) => e.event === 'connection').map((e) => e.connections);
    assert.deepEqual(counts, [...counts].sort((a, b) => a - b), 'the connection count only rises');
  } finally {
    await proxy.close();
    await echo.close();
  }
});

test('proxy binds loopback only and refuses an unknown starting mode', async () => {
  await assert.rejects(startOutageProxy({ port: 0, mode: 'flaky' }), /mode/);
  const proxy = await startOutageProxy({ port: 0, mode: 'hang', log: () => {} });
  try {
    assert.equal(proxy.address, '127.0.0.1');
  } finally {
    await proxy.close();
  }
});

// ------------------------------------------------------------------ the drill's account folder (PowerShell lib)

// The script goes through a temporary .ps1 file so no quoting survives Windows command-line escaping; -Command runs it.
function runLib(script) {
  const lib = join(repoRoot, 'scripts', 'qa', 'outputs-drill-lib.ps1').replace(/'/g, "''");
  const dir = mkdtempSync(join(tmpdir(), 'cvp-drill-lib-'));
  try {
    const file = join(dir, 'case.ps1');
    writeFileSync(file, `﻿$ErrorActionPreference = 'Stop'\n. '${lib}'\n${script}\n`, 'utf8');
    const result = spawnSync('powershell.exe', ['-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass', '-Command',
      `& '${file.replace(/'/g, "''")}'`], { encoding: 'utf8' });
    assert.equal(result.status, 0, `powershell failed: ${result.stderr}`);
    return JSON.parse(result.stdout);
  } finally {
    rmSync(dir, { recursive: true, force: true });
  }
}

test('drill refuses the owner account folder', { skip: process.platform !== 'win32' && 'Windows PowerShell only' }, () => {
  const root = mkdtempSync(join(tmpdir(), 'cvp-drill-account-'));
  try {
    const owner = join(root, 'Local');
    const out = join(root, 'evidence');
    const q = (s) => `'${s.replace(/'/g, "''")}'`;
    const cases = {
      owner: join(owner, 'CoreVideoPro'),
      ownerSlash: join(owner, 'CoreVideoPro') + '\\',
      ownerCase: join(owner, 'COREVIDEOPRO'),
      inside: join(owner, 'CoreVideoPro', 'account'),
      dotdot: join(owner, 'elsewhere', '..', 'CoreVideoPro', 'account'),
      parent: owner,
      relative: 'drill-account',
      blank: '',
      evidence: join(out, 'account'),
      sibling: join(owner, 'CoreVideoPro-drill-account'),
      elsewhere: join(root, 'D', 'drill-account'),
    };
    const script = `$r = [ordered]@{}; ` + Object.entries(cases).map(([name, path]) =>
      `$r.${name} = @(Test-DrillAccountFolder -Path ${q(path)} -OwnerLocalAppData ${q(owner)} -Out ${q(out)})`).join('; ') +
      `; $r.default = Get-DrillDefaultAccountFolder -OwnerLocalAppData ${q(owner)}` +
      `; $env1 = [ordered]@{ COREVIDEO_ACCOUNT_DIR = ${q(join(owner, 'CoreVideoPro', 'account'))} }` +
      `; $r.isolation = @(Test-DrillOwnerDataIsolation -Environment $env1 -Out ${q(out)} -OwnerLocalAppData ${q(owner)} | Where-Object { $_ -like '*COREVIDEO_ACCOUNT_DIR*' })` +
      `; $r | ConvertTo-Json -Depth 4 -Compress`;
    const r = runLib(script);
    for (const name of ['owner', 'ownerSlash', 'ownerCase', 'inside', 'dotdot']) {
      assert.ok(r[name].length > 0 && r[name].some((p) => /owner/i.test(p)), `${name} was not refused as the owner's folder: ${JSON.stringify(r[name])}`);
    }
    assert.ok(r.parent.length > 0, 'a folder holding the owner\'s CoreVideoPro must be refused');
    assert.ok(r.relative.some((p) => /absolute/.test(p)));
    assert.ok(r.blank.some((p) => /absolute/.test(p)));
    assert.ok(r.evidence.some((p) => /evidence/.test(p)), 'the account must live outside the evidence folder');
    assert.deepEqual(r.sibling, [], 'the default sibling folder is not the owner\'s');
    assert.deepEqual(r.elsewhere, []);
    assert.equal(r.default, cases.sibling);
    assert.ok(r.isolation.length > 0, 'the launch guard must refuse COREVIDEO_ACCOUNT_DIR in the owner\'s folder');
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
});

test('a run without a usable drill account names the one-time step', { skip: process.platform !== 'win32' && 'Windows PowerShell only' }, () => {
  const root = mkdtempSync(join(tmpdir(), 'cvp-drill-account-'));
  try {
    const q = (s) => `'${s.replace(/'/g, "''")}'`;
    const empty = join(root, 'empty');
    const signedOut = join(root, 'signed-out');
    const usable = join(root, 'usable');
    const otherOrigin = join(root, 'other-origin');
    for (const dir of [empty, signedOut, usable, otherOrigin]) mkdirSync(dir);
    const account = { v: 1, origin: 'https://manage.corevideo.io', machine_id: 'm', org: { id: 'o', name: 'Drill org' }, lease: 'x.y.z', refresh: 'dpapi:AAAA' };
    writeFileSync(join(usable, 'account.json'), JSON.stringify(account));
    writeFileSync(join(signedOut, 'account.json'), JSON.stringify({ ...account, refresh: null, signed_out_reason: 'invalid_grant' }));
    writeFileSync(join(otherOrigin, 'account.json'), JSON.stringify({ ...account, origin: 'http://127.0.0.1:8787' }));
    const r = runLib(`$r = [ordered]@{}; ` + Object.entries({ empty, signedOut, usable, otherOrigin }).map(([name, path]) =>
      `$r.${name} = Get-DrillCoreVideoSignInNeeded -Path ${q(path)}`).join('; ') + '; $r | ConvertTo-Json -Compress');
    for (const name of ['empty', 'signedOut', 'otherOrigin']) {
      assert.match(String(r[name]), /-SignInCoreVideo/, `${name}: the one-time step is not named`);
      assert.match(String(r[name]), /manage\.corevideo\.io\/activate/);
    }
    assert.equal(r.usable, null);
    assert.ok(!JSON.stringify(r).includes('dpapi:'), 'the credential leaked into the message');
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
});

test('outage schedule and verdict', { skip: process.platform !== 'win32' && 'Windows PowerShell only' }, () => {
  const start = "([pscustomobject]@{ signedIn = $true; runningTier = 'trial'; watermark = 'on' })";
  const rec = (phase, at, outcome, extra = '') =>
    `[pscustomobject]@{ phase = '${phase}'; at = ${at}; started = $true; reason = $null; outcome = ${outcome === null ? '$null' : `'${outcome}'`}; account = [pscustomobject]@{ signedIn = $true; runningTier = 'trial'; watermark = 'on' ${extra} } }`;
  const verdict = (records) => `(Get-DrillOutageVerdict -Mode hang -StartAccount ${start} -Records @(${records.join(', ')}))`;
  const good = [rec('control', 0, 'renewed'), rec('outage', 120, 'unreachable'), rec('outage', 180, 'unreachable')];
  const r = runLib(`$r = [ordered]@{}
    $r.schedule = @((Get-DrillOutageSchedule -Seconds 180).renewals | ForEach-Object { "$($_.phase)@$($_.at)" })
    $r.switchAt = (Get-DrillOutageSchedule -Seconds 180).switchAt
    $r.good = ${verdict(good)}
    $r.controlFailed = ${verdict([rec('control', 0, 'unreachable'), good[1], good[2]])}
    $r.renewedDuring = ${verdict([good[0], good[1], rec('outage', 180, 'renewed')])}
    $r.signedOut = ${verdict([good[0], good[1], rec('outage', 180, 'signed-out')])}
    $r.tooFew = ${verdict([good[0], good[1], rec('outage', 180, null)])}
    $r.tierChanged = ${verdict([good[0], good[1], rec('outage', 180, 'unreachable').replace("runningTier = 'trial'", "runningTier = 'licensed'")])}
    $r.expectOn = Get-DrillWatermarkExpectation ([pscustomobject]@{ watermark = 'on' })
    $r.expectOff = Get-DrillWatermarkExpectation ([pscustomobject]@{ watermark = 'off' })
    $r.expectNone = Get-DrillWatermarkExpectation ([pscustomobject]@{ watermark = 'unsupported' })
    $r.proxyOk = Test-DrillPlatformProxyUrl 'http://127.0.0.1:50123'
    $r.proxyRemote = Test-DrillPlatformProxyUrl 'http://10.0.0.2:8080'
    $r | ConvertTo-Json -Depth 6 -Compress`);
  assert.deepEqual(r.schedule, ['control@0', 'outage@120', 'outage@180']);
  assert.equal(r.switchAt, 120);
  assert.equal(r.good.passed, true, JSON.stringify(r.good.problems));
  for (const name of ['controlFailed', 'renewedDuring', 'signedOut', 'tooFew', 'tierChanged']) assert.equal(r[name].passed, false, name);
  assert.match(r.renewedDuring.problems.join(' '), /did not cut the platform off/);
  assert.match(r.tierChanged.problems.join(' '), /running tier changed/);
  assert.equal(r.expectOn, 'marked');
  assert.equal(r.expectOff, 'clean');
  assert.equal(r.expectNone, null);
  assert.equal(r.proxyOk, true);
  assert.equal(r.proxyRemote, false);
});

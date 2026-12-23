// Platform outage proxy and the drill's CoreVideo account guard (platform phase 2, Task 12; docs/qa/outputs-drill.md
// "Owner data", docs/reference/cvp-licence.md "QA tools").
//
// The proxy is an HTTP CONNECT proxy for COREVIDEO_PLATFORM_HTTP_PROXY. It tunnels only to manage.corevideo.io:443, so TLS stays
// end to end and it never sees a token. These tests inject the upstream connect (a local echo server stands in for the platform),
// so they need no network. The owner-folder test dot-sources scripts/qa/outputs-drill-lib.ps1 in Windows PowerShell 5.1
// (powershell.exe; this PC and CI's Windows runner have no pwsh) and is skipped off Windows.
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdtempSync, rmSync, writeFileSync, mkdirSync, readFileSync } from 'node:fs';
import http from 'node:http';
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
    assert.doesNotMatch(text, /example\.com/, 'a refused target was logged');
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

// ------------------------------------------------------------------ fix round 1

// A control request with chosen headers (fetch would not let a test forge Host or Origin).
function control(port, { path = '/__status', method = 'GET', headers = {}, body } = {}) {
  return new Promise((resolve, reject) => {
    const req = http.request({ host: '127.0.0.1', port, path, method, headers: { host: `127.0.0.1:${port}`, ...headers } }, (res) => {
      res.resume();
      res.on('end', () => resolve(res.statusCode));
    });
    req.on('error', reject);
    req.end(body);
  });
}

test('the control endpoints answer only a loopback Host and no Origin', async () => {
  const proxy = await startOutageProxy({ port: 0, mode: 'pass', log: () => {} });
  try {
    assert.equal(await control(proxy.port), 200);
    assert.equal(await control(proxy.port, { headers: { host: 'evil.test' } }), 403, 'a foreign Host (DNS rebinding) must be refused');
    assert.equal(await control(proxy.port, { headers: { host: `localhost:${proxy.port}` } }), 403);
    assert.equal(await control(proxy.port, { headers: { origin: 'https://evil.test' } }), 403, 'a browser page (Origin) must be refused');
    assert.equal(await control(proxy.port, { path: '/__mode', method: 'POST', headers: { origin: 'null' }, body: '{"mode":"hang"}' }), 403);
    assert.equal(proxy.mode, 'pass', 'a refused request changed the mode');
    assert.equal(await control(proxy.port, { path: '/__mode', method: 'POST', body: '{"mode":"hang"}' }), 200);
    assert.equal(proxy.mode, 'hang');
  } finally {
    await proxy.close();
  }
});

test('pass mode gives up on an upstream that never connects: 502, logged', async () => {
  const events = [];
  const stuck = [];
  const proxy = await startOutageProxy({
    port: 0, mode: 'pass', upstreamTimeoutMs: 300, log: (e) => events.push(e),
    connect: () => { const s = new net.Socket(); stuck.push(s); return s; },   // never connects
  });
  try {
    const tunnel = await connectThrough(proxy.port, 'manage.corevideo.io:443', 1500);
    assert.equal(tunnel.status, 502);
    tunnel.socket.destroy();
    assert.ok(events.some((e) => e.event === 'connection' && e.outcome === 'upstream-timeout'), JSON.stringify(events));
    assert.ok(stuck.every((s) => s.destroyed), 'the stuck upstream socket was left open');
  } finally {
    await proxy.close();
  }
});

const BS = '\\';
test('the owner-folder guard sees through extended, UNC, device, 8.3 and junction paths', { skip: process.platform !== 'win32' && 'Windows PowerShell only' }, () => {
  const root = mkdtempSync(join(tmpdir(), 'cvp-drill-account-long-name-'));
  try {
    const q = (s) => `'${s.replace(/'/g, "''")}'`;
    const owner = join(root, 'LocalAppDataStandIn');
    const ownerApp = join(owner, 'CoreVideoPro');
    mkdirSync(join(ownerApp, 'account'), { recursive: true });
    const drive = root.slice(0, 1);
    const cases = {
      extended: `${BS}${BS}?${BS}${ownerApp}${BS}x`,
      unc: `${BS}${BS}localhost${BS}${drive}$${ownerApp.slice(2)}${BS}x`,
      devicePath: `${BS}${BS}.${BS}${ownerApp}${BS}x`,
      junctionOnFolder: join(root, 'link-to-app', 'account'),
      junctionOnAncestor: join(root, 'link-to-local', 'CoreVideoPro', 'new', 'deeper'),
      sibling: join(owner, 'CoreVideoPro-drill-account'),
      siblingViaJunction: join(root, 'link-to-local', 'CoreVideoPro-drill-account'),
    };
    const r = runLib([
      // Junctions under the temp root, pointing at the temp stand-in (never at a real owner folder).
      `$null = New-Item -ItemType Junction -Path ${q(join(root, 'link-to-app'))} -Target ${q(ownerApp)}`,
      `$null = New-Item -ItemType Junction -Path ${q(join(root, 'link-to-local'))} -Target ${q(owner)}`,
      `Add-Type -Namespace DrillTest -Name Short -MemberDefinition '[DllImport("kernel32.dll", CharSet = CharSet.Unicode)] public static extern uint GetShortPathName(string l, System.Text.StringBuilder s, uint n);'`,
      `$sb = New-Object System.Text.StringBuilder 1024; $null = [DrillTest.Short]::GetShortPathName(${q(ownerApp)}, $sb, 1024); $short = $sb.ToString()`,
      `$r = [ordered]@{ shortDiffers = ($short -ne ${q(ownerApp)}); shortValue = $short }`,
      `$r.short = @(Test-DrillAccountFolder -Path ($short + '${BS}account') -OwnerLocalAppData ${q(owner)} -Out ${q(join(root, 'evidence'))})`,
      ...Object.entries(cases).map(([k, v]) => `$r.${k} = @(Test-DrillAccountFolder -Path ${q(v)} -OwnerLocalAppData ${q(owner)} -Out ${q(join(root, 'evidence'))})`),
      // The owner side is canonicalised too: an owner LOCALAPPDATA given through a junction still guards its real folder.
      `$r.ownerViaJunction = @(Test-DrillAccountFolder -Path ${q(join(ownerApp, 'account'))} -OwnerLocalAppData ${q(join(root, 'link-to-local'))} -Out ${q(join(root, 'evidence'))})`,
      `$r | ConvertTo-Json -Depth 4 -Compress`,
    ].join('\n'));
    for (const name of ['extended', 'unc', 'devicePath']) {
      assert.ok(r[name].length > 0 && r[name].some((p) => /local drive path/.test(p)), `${name} was not refused: ${JSON.stringify(r[name])}`);
    }
    if (r.shortDiffers) assert.ok(r.short.some((p) => /owner/.test(p)), `the 8.3 name ${r.shortValue} got past the guard: ${JSON.stringify(r.short)}`);
    else console.log(`# 8.3 names are off on this volume (${r.shortValue}); the short-name case could not be exercised`);
    assert.ok(r.junctionOnFolder.some((p) => /owner/.test(p)), `junction on the folder: ${JSON.stringify(r.junctionOnFolder)}`);
    assert.ok(r.junctionOnAncestor.some((p) => /owner/.test(p)), `junction on an ancestor: ${JSON.stringify(r.junctionOnAncestor)}`);
    assert.ok(r.ownerViaJunction.some((p) => /owner/.test(p)), `owner given through a junction: ${JSON.stringify(r.ownerViaJunction)}`);
    assert.deepEqual(r.sibling, []);
    assert.deepEqual(r.siblingViaJunction, []);
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
});

test('renewal outcome matching and the in-progress wait', { skip: process.platform !== 'win32' && 'Windows PowerShell only' }, () => {
  const r = runLib([
    `$sent = [DateTime]::Parse('2026-12-23T10:00:05.400Z').ToUniversalTime()`,
    `$o = { param($at, $outcome) [pscustomobject]@{ at = $at; outcome = $outcome } }`,
    `$r = [ordered]@{}`,
    `$r.firstEver = Test-DrillRenewalResolved -Before $null -After (& $o '2026-12-23T10:00:07Z' 'unreachable') -SentUtc $sent`,
    `$r.sameObject = Test-DrillRenewalResolved -Before (& $o '2026-12-23T10:00:05Z' 'renewed') -After (& $o '2026-12-23T10:00:05Z' 'renewed') -SentUtc $sent`,
    `$r.outcomeChangedSameSecond = Test-DrillRenewalResolved -Before (& $o '2026-12-23T10:00:05Z' 'renewed') -After (& $o '2026-12-23T10:00:05Z' 'unreachable') -SentUtc $sent`,
    `$r.appTickBeforeSend = Test-DrillRenewalResolved -Before (& $o '2026-12-23T09:58:00Z' 'renewed') -After (& $o '2026-12-23T10:00:04Z' 'renewed') -SentUtc $sent`,
    `$r.noneYet = Test-DrillRenewalResolved -Before (& $o '2026-12-23T09:58:00Z' 'renewed') -After $null -SentUtc $sent`,
    `$r.waitInProgress = Test-DrillRenewalWait -Started $false -Reason 'in-progress' -Waited 3`,
    `$r.waitedLongEnough = Test-DrillRenewalWait -Started $false -Reason 'in-progress' -Waited 30`,
    `$r.notStartedOther = Test-DrillRenewalWait -Started $false -Reason 'not-signed-in' -Waited 0`,
    `$r.started = Test-DrillRenewalWait -Started $true -Reason $null -Waited 0`,
    `$r | ConvertTo-Json -Compress`,
  ].join('\n'));
  assert.deepEqual(r, {
    firstEver: true, sameObject: false, outcomeChangedSameSecond: true, appTickBeforeSend: false, noneYet: false,
    waitInProgress: true, waitedLongEnough: false, notStartedOther: false, started: false,
  });
});

test('drill evidence keeps only the sign-in kind, never signed_in_by', { skip: process.platform !== 'win32' && 'Windows PowerShell only' }, () => {
  const root = mkdtempSync(join(tmpdir(), 'cvp-drill-account-'));
  try {
    const q = (s) => `'${s.replace(/'/g, "''")}'`;
    const base = { v: 1, origin: 'https://manage.corevideo.io', org: { id: 'o', name: 'Drill org' }, lease: 'x.y.z', refresh: 'dpapi:AAAA' };
    const kinds = { device: 'device', enrolment: 'enrolment', other: 'someone@example.com' };
    for (const [name, value] of Object.entries(kinds)) {
      mkdirSync(join(root, name));
      writeFileSync(join(root, name, 'account.json'), JSON.stringify({ ...base, signed_in_by: value }));
    }
    const r = runLib(`$r = [ordered]@{}; foreach ($n in 'device', 'enrolment', 'other') { $r[$n] = Get-DrillCoreVideoAccount -Path (Join-Path ${q(root)} $n) }; $r | ConvertTo-Json -Compress`);
    assert.equal(r.device.SignInKind, 'device');
    assert.equal(r.enrolment.SignInKind, 'enrolment');
    assert.equal(r.other.SignInKind, null);
    for (const a of Object.values(r)) assert.ok(!('SignedInBy' in a), 'signed_in_by is still carried');
    assert.doesNotMatch(JSON.stringify(r), /example\.com/);
    const drill = readFileSync(join(repoRoot, 'scripts', 'qa', 'outputs-drill.ps1'), 'utf8');
    assert.ok(!/SignedInBy|signedInBy/.test(drill), 'outputs-drill.ps1 still writes signedInBy into evidence');
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
});

// ------------------------------------------------------------------ fix round 2

test('a client that leaves before the upstream connects is logged client-gone, not upstream-timeout', async () => {
  const events = [];
  const stuck = [];
  const proxy = await startOutageProxy({
    port: 0, mode: 'pass', upstreamTimeoutMs: 500, log: (e) => events.push(e),
    connect: () => { const s = new net.Socket(); stuck.push(s); return s; },   // never connects
  });
  try {
    const leaving = await connectThrough(proxy.port, 'manage.corevideo.io:443', 100);
    leaving.socket.destroy();
    await new Promise((resolve) => setTimeout(resolve, 800));   // past the 500 ms timeout
    const outcomes = events.filter((e) => e.event === 'connection').map((e) => e.outcome);
    assert.deepEqual(outcomes, ['client-gone'], JSON.stringify(events));
    assert.ok(stuck.every((s) => s.destroyed), 'the upstream was left open after the client left');
  } finally {
    await proxy.close();
  }
});

test('an unresolvable owner or evidence path is a problem, never a pass', { skip: process.platform !== 'win32' && 'Windows PowerShell only' }, () => {
  const root = mkdtempSync(join(tmpdir(), 'cvp-drill-account-'));
  try {
    const q = (s) => `'${s.replace(/'/g, "''")}'`;
    const owner = join(root, 'Local');
    const evidence = join(root, 'evidence-existing');
    mkdirSync(join(owner, 'CoreVideoPro'), { recursive: true });
    mkdirSync(evidence);
    const account = join(root, 'drill-account');
    const r = runLib([
      `$real = \${function:Get-DrillFinalPath}`,
      // The owner's folder cannot be resolved (as if CreateFile failed on it).
      `function Get-DrillFinalPath { param([string]$Path) if ($Path -like '*CoreVideoPro*') { return $null }; & $real -Path $Path }`,
      `$r = [ordered]@{}`,
      `$r.owner = @(Test-DrillAccountFolder -Path ${q(account)} -OwnerLocalAppData ${q(owner)} -Out ${q(evidence)})`,
      // Only the evidence folder cannot be resolved.
      `function Get-DrillFinalPath { param([string]$Path) if ($Path -like '*evidence-existing*') { return $null }; & $real -Path $Path }`,
      `$r.evidence = @(Test-DrillAccountFolder -Path ${q(account)} -OwnerLocalAppData ${q(owner)} -Out ${q(evidence)})`,
      `$r.control = @(Test-DrillAccountFolder -Path ${q(account)} -OwnerLocalAppData ${q(owner)} -Out ${q(join(root, 'elsewhere'))})`,
      `$r | ConvertTo-Json -Compress`,
    ].join('\n'));
    assert.ok(r.owner.length > 0 && r.owner.some((p) => /could not be resolved/.test(p)), `owner: ${JSON.stringify(r.owner)}`);
    assert.ok(r.evidence.length > 0 && r.evidence.some((p) => /evidence folder/.test(p) && /resolved/.test(p)), `evidence: ${JSON.stringify(r.evidence)}`);
    assert.deepEqual(r.control, []);
  } finally {
    rmSync(root, { recursive: true, force: true });
  }
});

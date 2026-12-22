// node --test test/pages/lease-note.test.js — the switcher lock note (engine.js paintLease).
// Rehearsal 2026-12-20: before the gateway's hello names the role, the page is "locked" with no lease,
// and the note read lease.holderName of null. The throw escaped mountChrome before client.start(), so
// the TD and Framing pages never opened their socket ("Connecting to the show…" forever).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { leaseNote } from '../../public/client.js';

test('before hello (no role, no lease) the note is empty and never throws', () => {
  assert.equal(leaseNote({ roleOk: true, locked: true, lease: null, role: undefined }), '');
  // engine.js computes roleOk from mayInvoke, which is false before hello: still no "Your role ()" note
  assert.equal(leaseNote({ roleOk: false, locked: true, lease: null, role: undefined }), '');
});

test('another holder: names them, and the CVP desk when local', () => {
  assert.equal(leaseNote({ roleOk: true, locked: true, lease: { holderName: 'Sam', local: false }, role: 'td' }),
    'Sam has the switcher — your switcher controls are off until you take it.');
  assert.equal(leaseNote({ roleOk: true, locked: true, lease: { holderName: 'Desk', local: true }, role: 'td' }),
    'Desk at the CVP desk has the switcher — your switcher controls are off until you take it.');
});

test('a role without the switcher is told so; an unlocked TD sees nothing', () => {
  assert.equal(leaseNote({ roleOk: false, locked: true, lease: null, role: 'producer' }),
    "Your role (PRODUCER) can't use the switcher. These controls are view-only.");
  assert.equal(leaseNote({ roleOk: true, locked: false, lease: null, role: 'td' }), '');
});

// Owner ruling 2026-12-20: graphics and Q&A are not switcher actions. The TD page's lock (another client
// holds the switcher, or the role has no switcher) must grey the switcher, not the lower-third and Q&A buttons.
test('the TD page lock greys switcher controls (Tile names included) but never the overlay graphics or Q&A buttons', async () => {
  const { readFile } = await import('node:fs/promises');
  const html = (await readFile(new URL('../../public/td.html', import.meta.url), 'utf8')).replace(/\r\n/g, '\n');
  const rule = html.split('\n').find((l) => l.startsWith('body.locked'));
  assert.ok(rule, 'td.html has a body.locked rule');
  const selectors = rule.slice(0, rule.indexOf('{')).split(',').map((s) => s.trim().replace(/^body\.locked\s+/, ''));
  // Switcher controls (scenes, multiview tiles, Cut/Take/transition/FTB, outputs, Tile names) carry .sw-ctl; graphics
  // and Q&A buttons carry .gx and stay live when they are .lease-free.
  for (const s of ['.sw-ctl', '.gx:not(.lease-free)'])
    assert.ok(selectors.includes(s), `still locks ${s}`);
  assert.ok(!selectors.includes('.gx'), 'must not lock every graphics button');
  for (const id of ['id="cut"', 'id="auto"', 'id="transBtn"', 'id="ftb"', 'id="qfBtn"']) {
    const tag = html.split('\n').find((l) => l.includes(id));
    assert.match(tag ?? '', /class="[^"]*sw-ctl/, `${id} is a switcher control`);
  }
  // td.js marks a button lease-free through leaseFree (the role AND an exempt call); Tile names is a switcher call.
  const js = (await readFile(new URL('../../public/td.js', import.meta.url), 'utf8')).replace(/\r\n/g, '\n');
  assert.match(js, /className = 'sc sw-ctl /, 'scene cards are switcher controls');
  assert.match(js, /'tile sw-ctl'/, 'multiview input tiles are switcher controls');
  assert.match(js, /'sw tn sw-ctl'/, 'Tile names is a switcher control');
  assert.ok(js.includes("leaseFreeFor(me()?.role, action, args, client.leaseRules)"), 'leaseFree needs the role and this client\'s advertised rules');
  for (const a of ["'scene.tiles.names.set'", "'qa.out'", "'qa.approve'", "r.on ? 'graphics.playOut' : 'graphics.playIn'", "onAir ? 'qa.next' : 'qa.in'"])
    assert.ok(js.includes(`leaseFree(${a})`), a);
  const { isSwitcherAction } = await import('../../public/client.js');
  assert.equal(isSwitcherAction('scene.tiles.names.set', [], 2), true, 'Tile names stays locked');
  for (const a of ['graphics.playIn', 'graphics.playOut', 'qa.in', 'qa.next', 'qa.out', 'qa.approve']) assert.equal(isSwitcherAction(a, [], 2), false, a);
});

test('lower thirds and Q&A still work is said only when CVP advertises the rules 2 lease', () => {
  assert.equal(leaseNote({ roleOk: false, locked: true, lease: { holderName: 'Sam', local: false }, role: 'gfx', rules: 2 }),
    "Your role (GFX) can't use the switcher. Lower thirds and Q&A still work.");
  assert.equal(leaseNote({ roleOk: true, locked: true, lease: { holderName: 'Sam', local: false }, role: 'td', rules: 2 }),
    'Sam has the switcher — your switcher controls are off until you take it. Lower thirds and Q&A still work.');
  // An older CVP (no leaseRules): exactly the old notes.
  assert.equal(leaseNote({ roleOk: false, locked: true, lease: { holderName: 'Sam', local: false }, role: 'gfx', rules: 1 }),
    "Your role (GFX) can't use the switcher. These controls are view-only.");
  assert.equal(leaseNote({ roleOk: true, locked: true, lease: { holderName: 'Sam', local: false }, role: 'td' }),
    'Sam has the switcher — your switcher controls are off until you take it.');
  assert.equal(leaseNote({ roleOk: false, locked: true, lease: null, role: 'a1', rules: 2 }),
    "Your role (A1) can't use the switcher. These controls are view-only.");
});

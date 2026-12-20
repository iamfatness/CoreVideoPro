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
    'Sam has the switcher — your switcher controls are off until you take it. Graphics and Q&A still work.');
  assert.equal(leaseNote({ roleOk: true, locked: true, lease: { holderName: 'Desk', local: true }, role: 'td' }),
    'Desk at the CVP desk has the switcher — your switcher controls are off until you take it. Graphics and Q&A still work.');
});

test('a role without the switcher is told so; an unlocked TD sees nothing', () => {
  assert.equal(leaseNote({ roleOk: false, locked: true, lease: null, role: 'producer' }),
    "Your role (PRODUCER) can't use the switcher. These controls are view-only.");
  assert.equal(leaseNote({ roleOk: true, locked: false, lease: null, role: 'td' }), '');
});

// Owner ruling 2026-12-20: graphics and Q&A are not switcher actions. The TD page's lock (another client
// holds the switcher, or the role has no switcher) must grey the switcher, not the lower-third and Q&A buttons.
test('the TD page lock greys switcher controls but never the graphics or Q&A buttons', async () => {
  const { readFile } = await import('node:fs/promises');
  const html = await readFile(new URL('../../public/td.html', import.meta.url), 'utf8');
  const rule = html.split('\n').find((l) => l.startsWith('body.locked'));
  assert.ok(rule, 'td.html has a body.locked rule');
  const selectors = rule.slice(0, rule.indexOf('{')).split(',').map((s) => s.trim().replace(/^body\.locked\s+/, ''));
  for (const s of ['.rail .b', '.tbar', '.sc', '.cell']) assert.ok(selectors.includes(s), `still locks ${s}`);
  for (const s of ['.gr .b', '.qa .b', '.qrow .b']) assert.ok(!selectors.includes(s), `must not lock ${s}`);
});

test('a GFX operator is told graphics and Q&A still work (they are outside the lease)', () => {
  assert.equal(leaseNote({ roleOk: false, locked: true, lease: { holderName: 'Sam', local: false }, role: 'gfx' }),
    "Your role (GFX) can't use the switcher. Graphics and Q&A still work.");
});

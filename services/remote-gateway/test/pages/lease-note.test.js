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

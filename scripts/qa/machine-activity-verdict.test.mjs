// scripts/qa/machine-activity-verdict.test.mjs
import test from 'node:test';
import assert from 'node:assert/strict';
import { applyMachineActivity, exitCodeFor } from './machine-activity-verdict.mjs';
import { isOwnTake, isDevWorktreeShell } from './browser-acceptance.mjs';

const load = [{ category: 'concurrent-load', what: 'node at up to 284 % of one core' }];

test('a PASS under load stays PASS and lists the load', () => {
  const out = applyMachineActivity({ verdict: 'PASS', machineActivity: { verdict: 'TAINTED', overlapping: load } });
  assert.equal(out.verdict, 'PASS');
  assert.equal(out.judgedVerdict, undefined);
  assert.deepEqual(out.loadDuringRun, load);
  assert.equal(exitCodeFor({ ...out, errors: [] }, false), 0);
});

test('a FAIL under load is TAINTED and keeps the recording verdict', () => {
  const out = applyMachineActivity({ verdict: 'FAIL', machineActivity: { verdict: 'TAINTED', overlapping: load } });
  assert.equal(out.verdict, 'TAINTED');
  assert.equal(out.judgedVerdict, 'FAIL');
  assert.deepEqual(out.loadDuringRun, load);
  assert.equal(exitCodeFor({ ...out, errors: [] }, false), 4);
});

test('a clean window changes nothing', () => {
  for (const verdict of ['PASS', 'FAIL', 'NOT JUDGED']) {
    const out = applyMachineActivity({ verdict, machineActivity: { verdict: 'CLEAN', overlapping: [] } });
    assert.equal(out.verdict, verdict);
    assert.equal(out.loadDuringRun, undefined);
  }
  assert.equal(exitCodeFor({ verdict: 'FAIL', errors: [] }, false), 1);
});

test('NOT JUDGED stays NOT JUDGED under load', () => {
  const out = applyMachineActivity({ verdict: 'NOT JUDGED', machineActivity: { verdict: 'TAINTED', overlapping: load } });
  assert.equal(out.verdict, 'NOT JUDGED');
  assert.equal(exitCodeFor({ ...out, errors: ['recording failed'] }, false), 1);
});

test('a PASS with run errors is not exit 0; the owner stop wins', () => {
  assert.equal(exitCodeFor({ verdict: 'PASS', errors: ['machine activity INCOMPLETE'] }, false), 1);
  assert.equal(exitCodeFor({ verdict: 'PASS', errors: [] }, true), 3);
});

test('#1638: only the harness take\'s lifecycle is trusted', () => {
  assert.equal(isOwnTake({ sessionId: 'cef-acceptance-C:698777118622300:2', state: 'failed' }, 'cef-acceptance-C'), true);
  assert.equal(isOwnTake({ sessionId: 'cef-acceptance-C', state: 'producing' }, 'cef-acceptance-C'), true);
  // The warm-up writer (or any earlier take) never stops the run.
  assert.equal(isOwnTake({ sessionId: 'native-recording-session:698777118622300:1', state: 'failed' }, 'cef-acceptance-C'), false);
  assert.equal(isOwnTake({ sessionId: 'cef-acceptance-C-retry:1:2' }, 'cef-acceptance-C'), false);
  assert.equal(isOwnTake(undefined, 'cef-acceptance-C'), false);
});

test('owner-app guard: a dev worktree shell is not the owner app; the installed app and unknown paths are', () => {
  assert.equal(isDevWorktreeShell('D:\\dev\\cvp-1646\\native-shell\\CoreVideoPro.WinUI\\bin\\x64\\Release\\CoreVideoPro.WinUI.exe'), true);
  assert.equal(isDevWorktreeShell('d:\\DEV\\cvp-1571-t8\\x\\CoreVideoPro.WinUI.exe'), true);
  assert.equal(isDevWorktreeShell('C:\\Users\\walla\\AppData\\Local\\Programs\\CoreVideoPro\\CoreVideoPro.WinUI.exe'), false);
  assert.equal(isDevWorktreeShell('D:\\dev\\CoreVideoPro\\native-shell\\CoreVideoPro.WinUI.exe'), false);
  assert.equal(isDevWorktreeShell('D:\\dev\\cvp-'), false);
  assert.equal(isDevWorktreeShell(''), false);
  assert.equal(isDevWorktreeShell(undefined), false);
});

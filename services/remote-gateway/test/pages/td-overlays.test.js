// node --test test/pages/td-overlays.test.js — the TD page never draws its own graphics over CVP's video (owner, 2026-12-20, #1512).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { qaMissingNote } from '../../public/client.js';

test('while CVP video plays, the page hides its stand-in lower third, Q&A and fade to black', async () => {
  const css = (await readFile(new URL('../../public/td.html', import.meta.url), 'utf8')).replace(/\r\n/g, '\n');
  const rule = css.split('\n').find((l) => l.startsWith('body.video-playing') && l.includes('display: none'));
  assert.ok(rule, 'a video-playing rule hides the stand-ins');
  for (const cls of ['.gfx-l3', '.gfx-q', '.ftb']) {
    assert.ok(rule.includes(`body.video-playing .mvpic ${cls}`), cls);
    assert.ok(rule.includes(`body:not(.synthetic) .mvpic ${cls}`), `${cls}: never drawn outside the demo's stand-in show`);
  }
  const feed = css.split('\n').find((l) => l.includes('.mvpic .feed') && l.includes('visibility: hidden'));
  assert.ok(feed?.includes('body.video-playing .mvpic .feed'), 'the stand-in pictures never cover the video');
});

test('Q&A: an offline CVP or one that has not sent its state is never reported as having no queue', () => {
  assert.match(qaMissingNote({ cvpUp: false, hasState: true }), /Not connected/);
  assert.match(qaMissingNote({ cvpUp: true, hasState: false }), /Waiting/);
  assert.match(qaMissingNote({ cvpUp: true, hasState: true }), /does not report/);
});

// node --test test/pages/td-overlays.test.js — the TD page never draws its own graphics over CVP's video (owner, 2026-12-20).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';

test('while CVP video plays, the page hides its stand-in lower third, Q&A and fade to black', async () => {
  const css = await readFile(new URL('../../public/td.html', import.meta.url), 'utf8');
  const rule = css.split('\n').find((l) => l.startsWith('body.video-playing') && l.includes('display: none'));
  assert.ok(rule, 'a video-playing rule hides the stand-ins');
  for (const cls of ['.gfx-l3', '.gfx-q', '.ftb']) assert.ok(rule.includes(`.mv .layer ${cls}`), cls);
});

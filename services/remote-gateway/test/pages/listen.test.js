// node --test test/pages/listen.test.js — anyone on remote can hear the show (owner, 2026-12-21): they may not be in the Zoom room.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';

test('TD and Framing ask for Program audio and have a listen button; the picture never waits for it', async () => {
  for (const page of ['td', 'frame']) {
    const js = (await readFile(new URL(`../../public/${page}.js`, import.meta.url), 'utf8')).replace(/\r\n/g, '\n');
    const at = js.indexOf('mountVideo({'), call = js.slice(at, js.indexOf('});', at));
    assert.match(call, /tracks: \['multiview', 'pgm-audio'\]/, page);
    assert.match(call, /monitorButton: \$\('#pgmAudio'\)/, page);
    assert.match(call, /listenTrack: 'pgm-audio'/, page);
    assert.ok(!/syncPicture: true/.test(call), `${page}: the picture never waits for the audio`);
    assert.match(await readFile(new URL(`../../public/${page}.html`, import.meta.url), 'utf8'), /id="pgmAudio"/, page);
  }
});

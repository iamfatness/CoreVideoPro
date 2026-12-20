// node --test test/pages/mvlayout.test.js — TD overlays placed on CVP's own multiview geometry (rehearsal 2026-12-20:
// the page drew its own fixed layout over the video, so tap targets, tally and labels did not line up).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { contentBox, placeCells } from '../../public/mvlayout.js';
import { toView } from '../../public/map.js';

const MV = { width: 1920, height: 1080, tiles: [
  { role: 'pvw', slot: null, sourceId: null, label: 'Preview', x: 0.006, y: 0.006, w: 0.488, h: 0.488, tally: 'pvw' },
  { role: 'pgm', slot: null, sourceId: null, label: 'Program', x: 0.506, y: 0.006, w: 0.488, h: 0.488, tally: 'pgm' },
  { role: 'source', slot: 1, sourceId: 'zoom:101', label: 'mv1', x: 0.006, y: 0.631, w: 0.238, h: 0.238, tally: 'pgm' },
  { role: 'source', slot: 3, sourceId: 'zoom:103', label: 'Producer', x: 0.506, y: 0.631, w: 0.238, h: 0.238, tally: 'none' },
] };

test('contentBox: object-fit contain letterboxes or pillarboxes a 16:9 picture', () => {
  assert.deepEqual(contentBox(1482, 522, 1920, 1080), { x: (1482 - 928) / 2, y: 0, w: 928, h: 522 });
  assert.deepEqual(contentBox(1600, 1000, 1920, 1080), { x: 0, y: 50, w: 1600, h: 900 });
  assert.deepEqual(contentBox(1600, 900, 0, 0), { x: 0, y: 0, w: 1600, h: 900 }, 'no picture size yet: the whole box');
});

test('placeCells: every tile lands on its rect inside the picture, in container percent', () => {
  const cells = placeCells(MV, contentBox(1482, 522, 1920, 1080), { w: 1482, h: 522 });
  const pvw = cells.find(c => c.kind === 'pvw'), pgm = cells.find(c => c.kind === 'pgm'), in1 = cells.find(c => c.slot === 1);
  const near = (a, b) => assert.ok(Math.abs(a - b) < 0.01, `${a} != ${b}`);
  near(pvw.left, (277 + 0.006 * 928) / 1482 * 100); near(pvw.top, 0.006 * 100); near(pvw.width, 0.488 * 928 / 1482 * 100); near(pvw.height, 48.8);
  near(pgm.left, (277 + 0.506 * 928) / 1482 * 100);
  near(in1.top, 63.1); assert.equal(in1.sourceId, 'zoom:101'); assert.equal(in1.tally, 'pgm');
  assert.equal(cells.filter(c => c.kind === 'input').length, 2);
});

test('placeCells: no geometry, or no Program/Preview tile, means keep the page layout (null)', () => {
  assert.equal(placeCells(null, contentBox(100, 100, 16, 9), { w: 100, h: 100 }), null);
  assert.equal(placeCells({ width: 1920, height: 1080, tiles: [MV.tiles[2]] }, contentBox(100, 100, 16, 9), { w: 100, h: 100 }), null);
});

test('toView carries state.multiview, dropping tiles without a rect; absent stays null', () => {
  const v = toView({ multiview: { width: 1920, height: 1080, tiles: [...MV.tiles, { role: 'source', slot: 9, x: null }] } });
  assert.equal(v.mv.width, 1920); assert.equal(v.mv.tiles.length, 4);
  assert.equal(toView({}).mv, null);
  assert.equal(toView({ multiview: { width: 0, height: 0, tiles: MV.tiles } }).mv, null);
});

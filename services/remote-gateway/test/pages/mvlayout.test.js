// node --test test/pages/mvlayout.test.js — the TD multiview drawn on CVP's own geometry (state.multiview), and the same
// layout computed by the page when CVP reports none (rehearsal 2026-12-20: the page's own fixed layout did not line up).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { contentBox, coreLayout, multiviewTiles, tileForInput } from '../../public/mvlayout.js';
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

test('with state.multiview the tiles are CVP\'s own, keyed by slot; inputs without a tile are listed untiled', () => {
  const plan = multiviewTiles({ mv: MV, inputs: [{ slot: 1, sourceId: 'zoom:101' }, { slot: 2, sourceId: 'zoom:102' }, { slot: 3, sourceId: 'zoom:103' }] });
  assert.equal(plan.from, 'cvp');
  assert.deepEqual(plan.tiles.map(t => t.id), ['pvw', 'pgm', 'in:1', 'in:3']);
  assert.deepEqual(plan.tiles.find(t => t.id === 'in:3'), { id: 'in:3', kind: 'input', slot: 3, sourceId: 'zoom:103', label: 'Producer', x: 0.506, y: 0.631, w: 0.238, h: 0.238 });
  assert.deepEqual(plan.untiled.map(i => i.slot), [2]);
});

test('no Program/Preview tile in the geometry: the page computes the layout instead', () => {
  const plan = multiviewTiles({ mv: { width: 1920, height: 1080, tiles: [MV.tiles[2]] }, inputs: [{ slot: 1, sourceId: 'zoom:101', online: true }] });
  assert.equal(plan.from, 'page');
  assert.deepEqual(plan.tiles.map(t => t.id), ['pvw', 'pgm', 'in:1']);
});

test('coreLayout matches the core: Preview left, Program right, sources centred below in 16:9 tiles', () => {
  const four = coreLayout('pgmPvwTop', 4);
  assert.deepEqual(four.pvw, { x: 0.006, y: 0.006, w: 0.488, h: 0.488 });
  assert.deepEqual(four.pgm, { x: 0.506, y: 0.006, w: 0.488, h: 0.488 });
  assert.deepEqual(four.sources[0], { x: 0.006, y: 0.631, w: 0.238, h: 0.238 }, 'one row of four, centred in the lower half');
  assert.deepEqual(coreLayout('pgmPvwTop', 0).pvw, { x: 0.006, y: 0.256, w: 0.488, h: 0.488 }, 'nothing below: the buses centre');
  const side = coreLayout('pgmPvwSide', 3);
  assert.ok(side.pgm.y < side.pvw.y, 'side: Program over Preview');
  assert.equal(coreLayout('grid', 4).pvw, null);
});

test('toView carries state.multiview and the multiview mode, dropping tiles without a rect; absent stays null', () => {
  const v = toView({ multiview: { width: 1920, height: 1080, tiles: [...MV.tiles, { role: 'source', slot: 9, x: null }] }, multiviewLayoutMode: 'pgmPvwSide', multiviewTileCount: 8 });
  assert.equal(v.mv.width, 1920); assert.equal(v.mv.tiles.length, 4);
  assert.equal(v.mvMode, 'pgmPvwSide'); assert.equal(v.mvTileCount, 8);
  assert.equal(toView({}).mv, null);
  assert.equal(toView({ multiview: { width: 0, height: 0, tiles: MV.tiles } }).mv, null);
});

test('an input finds its tile by slot first; sourceId only when no tile has that slot', () => {
  const tiles = [
    { kind: 'input', slot: 1, sourceId: 'zoom:A' },
    { kind: 'input', slot: 2, sourceId: 'zoom:B' },
    { kind: 'input', slot: null, sourceId: 'zoom:C' },
  ];
  assert.equal(tileForInput(tiles, { slot: 2, sourceId: 'zoom:A' }), tiles[1], 'slot wins over another slot\'s sourceId');
  assert.equal(tileForInput(tiles, { slot: 7, sourceId: 'zoom:C' }), tiles[2], 'no tile for slot 7: fall back to the source');
  assert.equal(tileForInput(tiles, { slot: 9, sourceId: 'zoom:A' }), null, 'a source whose tile belongs to another slot is not stolen');
  assert.equal(tileForInput(tiles, { slot: 9, sourceId: null }), null);
});

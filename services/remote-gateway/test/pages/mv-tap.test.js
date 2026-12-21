// node --test test/pages/mv-tap.test.js — taps on the live multiview with a 10-guest show (owner, 2026-12-20 evening:
// "nothing changes" when tapping people; cuts worked). Root cause: the TD rebuilt every multiview cell's contents on
// each CVP state frame, so a frame landing between press and release removed the element under the pointer and the
// browser sent no click. Busy shows push more frames (joins, presence, tally), so more taps were lost.
// The fix: tap targets depend only on the tile structure (structureKey) and are painted in place.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { multiviewTiles, structureKey, tileAt } from '../../public/mvlayout.js';
import { toView } from '../../public/map.js';

// state.multiview as CVP reports it for the owner's show: ten Show Inputs on the wall (nine Zoom guests on slots 1-9,
// the screen share on slot 16), pgmPvwTop, 1920x1080 (MediaCore::buildMultiviewTiles, RemoteControlRules.MultiviewGeometry).
const row = (y, slots) => slots.map((slot, k) => ({ role: 'source', slot, sourceId: slot === 16 ? 'capture:screen:0' : `zoom:1678${slot}`, label: `Guest ${slot}`, x: [0.006, 0.206, 0.406, 0.606, 0.806][k], y, w: 0.188, h: 0.188, tally: 'none' }));
const TEN = { width: 1920, height: 1080, tiles: [
  { role: 'pgm', slot: null, sourceId: null, label: 'Program', x: 0.506, y: 0.006, w: 0.488, h: 0.488, tally: 'pgm' },
  { role: 'pvw', slot: null, sourceId: null, label: 'Preview', x: 0.006, y: 0.006, w: 0.488, h: 0.488, tally: 'pvw' },
  ...row(0.556, [1, 2, 3, 4, 5]), ...row(0.756, [6, 7, 8, 9, 16]),
] };
const SLOTS = [1, 2, 3, 4, 5, 6, 7, 8, 9, 16];
function state({ multiview = TEN, pvwSlot = 1, pgmSlot = 2, offline = [], names = {} } = {}) {
  return {
    multiview, activeSceneId: 'multiview-solo-a', previewSceneId: 'multiview-solo-b',
    inputs: SLOTS.map(slot => ({ slot, inShow: true, kind: slot === 16 ? 'Screen' : 'ZoomParticipant', sourceId: slot === 16 ? 'capture:screen:0' : `zoom:1678${slot}`,
      name: names[slot] || `Guest ${slot}`, online: !offline.includes(slot), tally: slot === pgmSlot ? 'pgm' : slot === pvwSlot ? 'pvw' : 'none' })),
  };
}

test('ten guests: a tap at the centre of each input\'s tile is that input, never Preview or a neighbour', () => {
  const plan = multiviewTiles(toView(state()));
  assert.equal(plan.from, 'cvp');
  assert.deepEqual(plan.untiled, [], 'every input has a tile');
  for (const slot of SLOTS) {
    const t = plan.tiles.find(x => x.slot === slot);
    assert.ok(t, `slot ${slot} has a tile`);
    const hit = tileAt(plan, t.x + t.w / 2, t.y + t.h / 2);
    assert.equal(hit?.id, 'in:' + slot, `centre of slot ${slot}`);
    for (const [dx, dy] of [[0.1, 0.1], [0.9, 0.1], [0.1, 0.9], [0.9, 0.9]])
      assert.equal(tileAt(plan, t.x + t.w * dx, t.y + t.h * dy)?.id, 'in:' + slot, `corner area of slot ${slot}`);
  }
  assert.equal(tileAt(plan, 0.25, 0.25)?.id, 'pvw');
  assert.equal(tileAt(plan, 0.75, 0.25)?.id, 'pgm');
  assert.equal(tileAt(plan, 0.2, 0.55), null, 'the gutter between rows is no tile');
});

test('ten guests without video geometry: the page draws the same tiles CVP draws', () => {
  const page = multiviewTiles(toView(state({ multiview: null })));
  const cvp = multiviewTiles(toView(state()));
  assert.equal(page.from, 'page');
  const rects = (p) => Object.fromEntries(p.tiles.map(t => [t.id, [t.x, t.y, t.w, t.h]]));
  assert.deepEqual(rects(page), rects(cvp));
});

test('state frames during a busy show (tally, presence, names, a new picture) never rebuild the tap targets', () => {
  const key = structureKey(multiviewTiles(toView(state())));
  const frames = [
    state({ pvwSlot: 4 }), state({ pgmSlot: 7, pvwSlot: 3 }), state({ names: { 5: 'Tom Becker (iPad)' } }),
    state({ multiview: { ...TEN, tiles: TEN.tiles.map(t => ({ ...t, tally: t.slot === 9 ? 'pgm' : t.tally, label: t.label + ' ' })) } }),
  ];
  for (const f of frames) assert.equal(structureKey(multiviewTiles(toView(f))), key, JSON.stringify(f.inputs.map(i => i.tally)));
  // A guest leaving the wall or a new layout does change it: the targets are rebuilt then, and only then.
  assert.notEqual(structureKey(multiviewTiles(toView(state({ multiview: { ...TEN, tiles: TEN.tiles.filter(t => t.slot !== 9) } })))), key);
  assert.notEqual(structureKey(multiviewTiles(toView(state({ multiview: null })))), structureKey(multiviewTiles(toView(state({ multiview: null, offline: [9] })))));
});

test('the TD page builds its multiview tap targets only when the structure changes, and paints them in place', async () => {
  const js = (await readFile(new URL('../../public/td.js', import.meta.url), 'utf8')).replace(/\r\n/g, '\n');
  assert.match(js, /sections\.when\('mvtiles', structureKey\(plan\)/, 'tap targets are keyed on the structure');
  const paint = js.slice(js.indexOf('function paintTiles'), js.indexOf('\n}\n', js.indexOf('function paintTiles')));
  assert.ok(paint.length > 0, 'paintTiles exists');
  assert.doesNotMatch(paint, /innerHTML|renderScene|renderSource|\.remove\(\)|replaceChildren/, 'painting never replaces nodes');
});

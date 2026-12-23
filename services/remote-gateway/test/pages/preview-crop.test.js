// node --test test/pages/preview-crop.test.js — framing from the Preview tile (owner design 2026-12-20): the boxes the core
// drew (state.scenes[].placed) become the page's boxes, and each person is cropped out of the multiview's Preview tile.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { toView } from '../../public/map.js';
import { busOf, busTile, cropRegion, cropStyle, cropAspect, boxAt, fromCrop, toCrop } from '../../public/previewcrop.js';

const MV = { width: 1920, height: 1080, tiles: [
  { role: 'pvw', slot: null, sourceId: null, label: 'Preview', x: 0.0, y: 0.0, w: 0.5, h: 0.5, tally: 'pvw' },
  { role: 'pgm', slot: null, sourceId: null, label: 'Program', x: 0.5, y: 0.0, w: 0.5, h: 0.5, tally: 'pgm' },
] };

const state = {
  activeSceneId: 'interview', previewSceneId: 'wall', multiview: MV,
  inputs: [{ slot: 1, sourceId: 'zoom:101', name: 'Ana', kind: 'zoom', online: true }],
  scenes: [
    { id: 'wall', name: 'Audience wall', layout: 'dynamic-gallery', routes: [], placed: [
      { kind: 'tile', routeIndex: null, layerId: 'tile:zoom:101', sourceId: 'zoom:101', x: 0.01, y: 0.02, w: 0.48, h: 0.46, cropLeftPercent: 10, cropRightPercent: 2 },
      { kind: 'tile', routeIndex: null, layerId: 'tile:zoom:202', sourceId: 'zoom:202', x: 0.51, y: 0.02, w: 0.48, h: 0.46, cropLeftPercent: 0, cropRightPercent: 0 },
    ] },
    { id: 'interview', name: 'Interview', layout: 'two-up', placed: [
      { kind: 'route', routeIndex: 1, layerId: 'route:b', sourceId: 'zoom:102', x: 0.5, y: 0, w: 0.5, h: 1, cropLeftPercent: 0, cropRightPercent: 0 },
    ], routes: [
      { routeIndex: 0, routeId: 'a', sourceId: 'zoom:101', x: null, y: null, w: null, h: null, scale: 1, offsetX: 0, offsetY: 0, framingGlideMs: null },
      { routeIndex: 1, routeId: 'b', sourceId: 'zoom:102', x: null, y: null, w: null, h: null, scale: 1.5, offsetX: 0.2, offsetY: 0, framingGlideMs: null },
    ] },
    { id: 'off', name: 'Off air', layout: 'single', routes: [{ routeIndex: 0, routeId: 'r', sourceId: 'zoom:101', x: 0, y: 0, w: 1, h: 1, scale: 1, offsetX: 0, offsetY: 0 }] },
    { id: 'auto', name: 'Auto', layout: 'two-up', routes: [{ routeIndex: 0, routeId: 'r', sourceId: 'zoom:101', x: null, y: null, w: null, h: null, scale: 1, offsetX: 0, offsetY: 0 }] },
  ],
};

test('placed boxes win: Tiles members (crop, no route) and layout-placed routes (their route\'s framing)', () => {
  const v = toView(state);
  const wall = v.sceneById.wall;
  assert.equal(wall.placed, true);
  assert.equal(wall.boxes.length, 2);
  assert.deepEqual(wall.boxes[0],
    { kind: 'tile', routeIndex: null, layerId: 'tile:zoom:101', src: 'zoom:101', x: 1, y: 2, w: 48, h: 46, fit: 'fill',
      framing: { scale: 1, offsetX: 0, offsetY: 0, glideMs: 0 }, crop: { left: 10, right: 2 } });
  const iv = v.sceneById.interview.boxes;
  assert.equal(iv.length, 1, 'only what the core drew');
  assert.equal(iv[0].kind, 'route');
  assert.equal(iv[0].routeIndex, 1, 'the index scene.route.framing.set takes');
  assert.deepEqual(iv[0].framing, { scale: 1.5, offsetX: 0.2, offsetY: 0, glideMs: 0 });
});

test('no placement: authored boxes as before; a layout-placed scene off air has none (never invented)', () => {
  const v = toView(state);
  assert.equal(v.sceneById.off.placed, false);
  assert.equal(v.sceneById.off.boxes[0].kind, 'route');
  assert.equal(v.sceneById.off.boxes[0].w, 100);
  assert.equal(v.sceneById.auto.boxes, null);
});

test('the bus that shows a scene, and its multiview tile', () => {
  const v = toView(state);
  assert.equal(busOf(v, 'wall'), 'pvw');
  assert.equal(busOf(v, 'interview'), 'pgm');
  assert.equal(busOf(v, 'off'), null);
  assert.equal(busTile(v, 'pvw').role, 'pvw');
  assert.equal(busTile({ mv: null }, 'pvw'), null, 'no geometry from CVP: no crop');
});

test('a person is cropped out of the Preview tile by their box', () => {
  const tile = MV.tiles[0];
  assert.deepEqual(cropRegion(tile), { x: 0, y: 0, w: 0.5, h: 0.5 });
  const r = cropRegion(tile, { x: 50, y: 0, w: 50, h: 100 });
  assert.deepEqual(r, { x: 0.25, y: 0, w: 0.25, h: 0.5 });
  assert.deepEqual(cropStyle(r), { width: '400%', height: '200%', left: '-100%', top: '0%' });
  assert.equal(Math.round(cropAspect(r, 1920, 1080) * 1000) / 1000, Math.round(16 / 9 / 2 * 1000) / 1000);
  assert.equal(cropRegion(null, { x: 0, y: 0, w: 50, h: 50 }), null);
  assert.equal(cropStyle(null), null);
});

test('a tap picks the topmost box under it', () => {
  const boxes = [{ x: 0, y: 0, w: 100, h: 100 }, { x: 60, y: 60, w: 30, h: 30 }];
  assert.equal(boxAt(boxes, 70, 70), 1);
  assert.equal(boxAt(boxes, 10, 10), 0);
  assert.equal(boxAt(boxes, 100, 10), -1);
});

test('Tiles left/right: slide and tighten map to the 0..45 % crop CVP stores', () => {
  assert.deepEqual(fromCrop({ left: 10, right: 2 }), { slide: 4, tighten: 12 });
  assert.deepEqual(toCrop({ slide: 4, tighten: 12 }), { left: 10, right: 2 });
  assert.deepEqual(toCrop({ slide: 0, tighten: 200 }), { left: 45, right: 45 }, 'tighten tops out at 45 % a side');
  assert.deepEqual(toCrop({ slide: 30, tighten: 20 }), { left: 20, right: 0 }, 'a slide never crops a side below 0');
  assert.deepEqual(toCrop({ slide: 40, tighten: 70 }), { left: 45, right: 25 }, 'or above 45');
});

test('framing stage: the people boxes are see-through over CVP\'s live Preview picture', async () => {
  const { readFile } = await import('node:fs/promises');
  const html = await readFile(new URL('../../public/frame.html', import.meta.url), 'utf8');
  // .box paints an opaque stand-in background (cvp.css); with the live crop under it, that hid the picture
  // except in the gap between boxes (owner screenshot 2026-12-22).
  assert.match(html, /body\.video-playing \.canvas\.placed[^{]*\.box\s*\{[^}]*background:\s*transparent/);
});

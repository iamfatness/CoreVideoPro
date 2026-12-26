// node --test test/pages/scene-keys.test.js — #1610: Remote TD lists scenes in CVP's rail order, and a scene's key stays with it
// when the operator reorders (vMix / OBS behaviour).
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { mapScenes } from '../../public/map.js';

const row = (id, key) => (key === undefined ? { id, name: id, layout: 'solo' } : { id, name: id, layout: 'solo', key });

test('the list keeps CVP\'s order and each scene keeps the key CVP gave it', () => {
  const before = mapScenes({ scenes: [row('intro', 'q'), row('interview', 'w'), row('panel', 'e')] });
  assert.deepEqual(before.map(s => [s.id, s.key]), [['intro', 'q'], ['interview', 'w'], ['panel', 'e']]);
  // The operator drags Panel to the top: CVP sends the new order with the same keys.
  const after = mapScenes({ scenes: [row('panel', 'e'), row('intro', 'q'), row('interview', 'w')] });
  assert.deepEqual(after.map(s => s.id), ['panel', 'intro', 'interview']);
  assert.deepEqual(after.map(s => s.key), ['e', 'q', 'w'], 'keys follow the scene, not the position');
});

test('a scene CVP gives no key ("") gets none, never a positional one that another scene already holds', () => {
  const scenes = mapScenes({ scenes: [row('a', 'q'), row('b', ''), row('c', 'w')] });
  assert.deepEqual(scenes.map(s => s.key), ['q', '', 'w']);
});

test('the scene.list reply (no state.scenes) carries the same keys', () => {
  const scenes = mapScenes({}, [row('closing', 't'), row('intro', 'q')]);
  assert.deepEqual(scenes.map(s => [s.id, s.key]), [['closing', 't'], ['intro', 'q']]);
});

test('an older CVP that sends no keys still gets them by position', () => {
  const scenes = mapScenes({ scenes: [row('intro'), { ...row('solo-a'), hidden: true }, row('panel')] });
  assert.deepEqual(scenes.map(s => s.key), ['q', '', 'w']);
});

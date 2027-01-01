// OGraf lane 2 Task 3: the harness page's protocol, without a DOM.
// node --test native/browser-host/ograf/harness.test.mjs
import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createHarness, tagFor, LOAD_TIMEOUT_MS, ACTION_TIMEOUT_MS } from './harness.mjs';

const settle = async () => { for (let i = 0; i < 20; i += 1) await new Promise((r) => setImmediate(r)); };
const never = () => new Promise(() => {});

// A fake page: module classes by URL, a controllable clock, and a record of
// everything the harness did.
function rig(classes) {
  const log = [];
  const results = [];
  const mounted = new Map();
  const defined = new Map();
  let clock = 0;
  let timers = [];
  const harness = createHarness({
    importModule: async (url) => {
      log.push(`import ${url}`);
      if (!classes[url]) throw new Error(`no module ${url}`);
      return { default: classes[url] };
    },
    defineElement: (tag, cls) => { if (defined.has(tag)) throw new Error(`${tag} already defined`); defined.set(tag, cls); log.push(`define ${tag}`); },
    createElement: (tag) => { const el = new (defined.get(tag))(); el.tag = tag; return el; },
    mount: (id, el, options) => { mounted.set(id, { el, hidden: options.hidden, z: options.z }); log.push(`mount ${id} hidden=${options.hidden}`); },
    unmount: (id) => { mounted.delete(id); log.push(`unmount ${id}`); },
    setHidden: (id, hidden) => { const m = mounted.get(id); if (m) m.hidden = hidden; log.push(`${hidden ? 'hide' : 'show'} ${id}`); },
    post: (result) => results.push(result),
    now: () => clock,
    setTimeout: (fn, ms) => { const t = { at: clock + ms, fn }; timers.push(t); return t; },
    clearTimeout: (t) => { timers = timers.filter((x) => x !== t); },
  });
  const advance = async (ms) => {
    const end = clock + ms;
    for (;;) {
      await settle();
      timers.sort((a, b) => a.at - b.at);
      const next = timers[0];
      if (!next || next.at > end) break;
      timers.shift();
      clock = next.at;
      next.fn();
    }
    clock = end;
    await settle();
  };
  return { harness, log, results, mounted, advance };
}

const rc = { resolution: { width: 1920, height: 1080 }, frameRate: 60 };
const loadMsg = (seq, instanceId, extra = {}) => ({ op: 'load', seq, instanceId, moduleUrl: '/r/abc/graphic.mjs', data: { name: 'Jane' }, renderCharacteristics: rc, hidden: true, ...extra });

test('load imports the module, defines a unique tag and calls load with renderType realtime', async () => {
  let seen;
  class G { async load(params) { seen = params; } }
  const { harness, log, results } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-AB12:x'));
  await settle();
  assert.equal(tagFor('og-AB12:x'), 'cvp-ograf-og-ab12-x');
  assert.ok(log.includes('define cvp-ograf-og-ab12-x'));
  assert.deepEqual(seen, { data: { name: 'Jane' }, renderType: 'realtime', renderCharacteristics: rc });
  assert.deepEqual(results, [{ seq: 1, instanceId: 'og-AB12:x', statusCode: 200 }]);
});

test('two instances of one graphic each get their own tag', async () => {
  class G { async load() {} }
  const { harness, results } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  harness.receive(loadMsg(2, 'og-2'));
  await settle();
  assert.deepEqual(results.map((r) => r.statusCode), [200, 200]);
});

test('no action reaches the element before load resolves', async () => {
  const calls = [];
  let finishLoad;
  class G {
    load() { calls.push('load'); return new Promise((r) => { finishLoad = r; }); }
    async playAction() { calls.push('play'); }
    async stopAction() { calls.push('stop'); }
  }
  const { harness, results } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  harness.receive({ op: 'action', seq: 2, instanceId: 'og-1', method: 'playAction', params: {} });
  harness.receive({ op: 'action', seq: 3, instanceId: 'og-1', method: 'stopAction', params: {} });
  await settle();
  assert.deepEqual(calls, ['load']);
  finishLoad();
  await settle();
  assert.deepEqual(calls, ['load', 'play', 'stop']);
  assert.deepEqual(results.map((r) => r.seq), [1, 2, 3]);
});

test('undefined return is statusCode 200', async () => {
  class G { async load() {} async updateAction() { return undefined; } }
  const { harness, results } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  harness.receive({ op: 'action', seq: 2, instanceId: 'og-1', method: 'updateAction', params: { data: {} } });
  await settle();
  assert.deepEqual(results[1], { seq: 2, instanceId: 'og-1', statusCode: 200 });
});

test('a thrown or rejected action is 550 with the error message', async () => {
  class Bad { async load() { throw new Error('no fonts'); } }
  class G {
    async load() {}
    playAction() { throw new Error('sync boom'); }
    async stopAction() { throw new Error('async boom'); }
    async updateAction() { return Promise.reject(new Error('rejected')); }
    async customAction() { throw 'plain string'; }
  }
  const { harness, results, mounted } = rig({ '/r/abc/graphic.mjs': G, '/r/bad/graphic.mjs': Bad });
  harness.receive(loadMsg(1, 'og-bad', { moduleUrl: '/r/bad/graphic.mjs' }));
  harness.receive(loadMsg(2, 'og-1'));
  harness.receive({ op: 'action', seq: 3, instanceId: 'og-1', method: 'playAction', params: {} });
  harness.receive({ op: 'action', seq: 4, instanceId: 'og-1', method: 'stopAction', params: {} });
  harness.receive({ op: 'action', seq: 5, instanceId: 'og-1', method: 'updateAction', params: { data: {} } });
  harness.receive({ op: 'action', seq: 6, instanceId: 'og-1', method: 'customAction', params: { id: 'x' } });
  await settle();
  const bySeq = Object.fromEntries(results.map((r) => [r.seq, r]));
  assert.deepEqual(bySeq[1], { seq: 1, instanceId: 'og-bad', statusCode: 550, statusMessage: 'no fonts' });
  assert.equal(mounted.has('og-bad'), false);
  assert.deepEqual([3, 4, 5, 6].map((s) => bySeq[s].statusCode), [550, 550, 550, 550]);
  assert.deepEqual([3, 4, 5, 6].map((s) => bySeq[s].statusMessage), ['sync boom', 'async boom', 'rejected', 'plain string']);
});

test('a module that fails to import is 550 and leaves nothing mounted', async () => {
  const { harness, results, mounted } = rig({});
  harness.receive(loadMsg(1, 'og-1'));
  await settle();
  assert.equal(results[0].statusCode, 550);
  assert.match(results[0].statusMessage, /no module/);
  assert.equal(mounted.size, 0);
});

test('an action that never resolves reports 504 and the next action still runs', async () => {
  const calls = [];
  class G { async load() {} playAction() { calls.push('play'); return never(); } async stopAction() { calls.push('stop'); } }
  const { harness, results, advance } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  harness.receive({ op: 'action', seq: 2, instanceId: 'og-1', method: 'playAction', params: {} });
  harness.receive({ op: 'action', seq: 3, instanceId: 'og-1', method: 'stopAction', params: {} });
  await advance(ACTION_TIMEOUT_MS - 1);
  assert.deepEqual(calls, ['play']);
  assert.equal(results.length, 1);
  await advance(1);
  assert.deepEqual(results[1], { seq: 2, instanceId: 'og-1', statusCode: 504, statusMessage: 'playAction did not resolve within 30000 ms' });
  assert.deepEqual(calls, ['play', 'stop']);
  assert.deepEqual(results[2], { seq: 3, instanceId: 'og-1', statusCode: 200 });
});

test('load that never resolves reports 504 at 10000 ms and unmounts', async () => {
  class G { load() { return never(); } }
  const { harness, results, mounted, advance } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  harness.receive({ op: 'action', seq: 2, instanceId: 'og-1', method: 'playAction', params: {} });
  await advance(LOAD_TIMEOUT_MS - 1);
  assert.equal(mounted.has('og-1'), true);
  assert.equal(results.length, 0);
  await advance(1);
  assert.deepEqual(results[0], { seq: 1, instanceId: 'og-1', statusCode: 504, statusMessage: 'load did not resolve within 10000 ms' });
  assert.equal(mounted.has('og-1'), false);
  // The queued action is answered, never dropped.
  assert.equal(results[1].seq, 2);
  assert.equal(results[1].statusCode, 404);
});

test('playAction passes goto, delta and skipAnimation through and returns currentStep', async () => {
  let seen;
  class G { async load() {} async playAction(params) { seen = params; return { statusCode: 200, currentStep: 2 }; } }
  const { harness, results } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  harness.receive({ op: 'action', seq: 2, instanceId: 'og-1', method: 'playAction', params: { goto: 2, delta: 1, skipAnimation: true } });
  await settle();
  assert.deepEqual(seen, { goto: 2, delta: 1, skipAnimation: true });
  assert.deepEqual(results[1], { seq: 2, instanceId: 'og-1', statusCode: 200, currentStep: 2 });
});

test('a graphic status code and result pass through', async () => {
  class G { async load() { return { statusCode: 202, statusMessage: 'warming' }; } async updateAction() { return { statusCode: 409, statusMessage: 'busy', result: { n: 1 } }; } }
  const { harness, results } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  harness.receive({ op: 'action', seq: 2, instanceId: 'og-1', method: 'updateAction', params: { data: {} } });
  await settle();
  assert.deepEqual(results[0], { seq: 1, instanceId: 'og-1', statusCode: 202, statusMessage: 'warming' });
  assert.deepEqual(results[1], { seq: 2, instanceId: 'og-1', statusCode: 409, statusMessage: 'busy', result: { n: 1 } });
});

test('customAction calls customAction({id, payload, skipAnimation})', async () => {
  let seen;
  class G { async load() {} async customAction(params) { seen = params; } }
  const { harness, results } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  harness.receive({ op: 'action', seq: 2, instanceId: 'og-1', method: 'customAction', params: { id: 'highlight', payload: { on: true }, skipAnimation: false } });
  await settle();
  assert.deepEqual(seen, { id: 'highlight', payload: { on: true }, skipAnimation: false });
  assert.equal(results[1].statusCode, 200);
});

test('an unknown method is 404 and the element is never called', async () => {
  class G { async load() {} goToTime() { throw new Error('called'); } }
  const { harness, results } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  harness.receive({ op: 'action', seq: 2, instanceId: 'og-1', method: 'goToTime', params: {} });
  await settle();
  assert.equal(results[1].statusCode, 404);
});

test('an action for an unknown instance is 404', async () => {
  const { harness, results } = rig({});
  harness.receive({ op: 'action', seq: 9, instanceId: 'og-none', method: 'playAction', params: {} });
  await settle();
  assert.deepEqual(results[0], { seq: 9, instanceId: 'og-none', statusCode: 404, statusMessage: 'unknown instance og-none' });
});

test('dispose past its timeout removes the element anyway and reports 504', async () => {
  class G { async load() {} dispose() { return never(); } }
  const { harness, results, mounted, advance } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  await settle();
  harness.receive({ op: 'dispose', seq: 2, instanceId: 'og-1', timeoutMs: 3000 });
  await advance(2999);
  assert.equal(results.length, 1);
  await advance(1);
  assert.deepEqual(results[1], { seq: 2, instanceId: 'og-1', statusCode: 504, statusMessage: 'dispose did not resolve within 3000 ms' });
  assert.equal(mounted.has('og-1'), false);
});

test('dispose does not wait behind a hung action', async () => {
  class G { async load() {} playAction() { return never(); } async dispose() {} }
  const { harness, results, mounted } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  harness.receive({ op: 'action', seq: 2, instanceId: 'og-1', method: 'playAction', params: {} });
  await settle();
  harness.receive({ op: 'dispose', seq: 3, instanceId: 'og-1', timeoutMs: 3000 });
  await settle();
  const bySeq = Object.fromEntries(results.map((r) => [r.seq, r]));
  assert.equal(bySeq[3].statusCode, 200);
  assert.equal(mounted.has('og-1'), false);
});

test('dispose during load answers both and leaves nothing mounted', async () => {
  let finishLoad;
  class G { load() { return new Promise((r) => { finishLoad = r; }); } async dispose() {} }
  const { harness, results, mounted } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  await settle();
  harness.receive({ op: 'dispose', seq: 2, instanceId: 'og-1', timeoutMs: 3000 });
  await settle();
  finishLoad();
  await settle();
  const bySeq = Object.fromEntries(results.map((r) => [r.seq, r]));
  assert.equal(bySeq[1].statusCode, 409);
  assert.equal(bySeq[2].statusCode, 200);
  assert.equal(mounted.size, 0);
});

test('hidden instances are mounted with visibility hidden until show', async () => {
  class G { async load() {} }
  const { harness, mounted } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  await settle();
  assert.equal(mounted.get('og-1').hidden, true);
  harness.receive({ op: 'show', instanceId: 'og-1' });
  assert.equal(mounted.get('og-1').hidden, false);
  harness.receive({ op: 'hide', instanceId: 'og-1' });
  assert.equal(mounted.get('og-1').hidden, true);
});

test('a show sent while the module is still importing applies at mount', async () => {
  class G { async load() {} }
  const { harness, mounted } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  harness.receive({ op: 'show', instanceId: 'og-1' });
  await settle();
  assert.equal(mounted.get('og-1').hidden, false);
});

test('instances stack newest on top', async () => {
  class G { async load() {} }
  const { harness, mounted } = rig({ '/r/abc/graphic.mjs': G });
  harness.receive(loadMsg(1, 'og-1'));
  harness.receive(loadMsg(2, 'og-2'));
  harness.receive(loadMsg(3, 'og-3'));
  await settle();
  const z = ['og-1', 'og-2', 'og-3'].map((id) => mounted.get(id).z);
  assert.ok(z[0] < z[1] && z[1] < z[2], `z ${z}`);
});

// Task 7b: MP4 inside graphics plays from the cached WebM copy.
import { installMediaShim, rewriteSourceType, isMp4Type } from './harness.mjs';

test('mp4 types are recognised and source type video/mp4 is rewritten before selection', () => {
  assert.equal(isMp4Type('video/mp4; codecs="avc1.64002a"'), true);
  assert.equal(isMp4Type('audio/mp4'), true);
  assert.equal(isMp4Type('audio/aac'), true);
  assert.equal(isMp4Type('video/quicktime'), true);
  assert.equal(isMp4Type('video/webm'), false);
  const attrs = { type: 'video/mp4' };
  const el = { tagName: 'SOURCE', getAttribute: (k) => attrs[k] ?? null, setAttribute: (k, v) => { attrs[k] = v; } };
  rewriteSourceType(el);
  assert.equal(attrs.type, 'video/webm');
  attrs.type = 'audio/mp4';
  rewriteSourceType(el);
  assert.equal(attrs.type, 'audio/webm');
});

test('canPlayType answers mp4 and a graphic that opens MediaSource for mp4 is refused', () => {
  class Media { canPlayType(t) { return t === 'video/webm' ? 'probably' : ''; } }
  class MSE { static isTypeSupported(t) { return true; } addSourceBuffer(t) { return { t }; } }
  const win = { HTMLMediaElement: Media, MediaSource: MSE };
  installMediaShim(win);
  assert.equal(new Media().canPlayType('video/mp4; codecs="avc1.64002a"'), 'probably');
  assert.equal(new Media().canPlayType('video/webm'), 'probably');
  assert.equal(MSE.isTypeSupported('video/mp4; codecs="avc1.64002a"'), false);
  assert.equal(MSE.isTypeSupported('video/webm; codecs="vp9"'), true);
  assert.throws(() => new MSE().addSourceBuffer('video/mp4; codecs="avc1.64002a"'), /MSE MP4 is not supported/);
  assert.deepEqual(new MSE().addSourceBuffer('video/webm'), { t: 'video/webm' });
});

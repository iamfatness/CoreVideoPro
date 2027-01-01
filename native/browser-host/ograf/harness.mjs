// OGraf lane 2 Task 3: the CVP harness page's logic (spec §8.3). One harness runs
// in each OGraf target. It imports each graphic's `main` module, defines its
// custom element under a unique tag, calls load() before any action, forwards
// every action, and reports each outcome. It never drops an action: one that
// never settles is reported 504 and the next still runs.
//
// Host -> page: globalThis.cvpOgraf.receive(msg), msg one of
//   {op:"load", seq, instanceId, moduleUrl, data, renderCharacteristics, hidden}
//   {op:"action", seq, instanceId, method, params}
//   {op:"show", instanceId} / {op:"hide", instanceId}
//   {op:"dispose", seq, instanceId, timeoutMs}
// Page -> host: post({seq, instanceId, statusCode, statusMessage?, currentStep?, result?})
// (harness.html sends it as POST /_result).

export const LOAD_TIMEOUT_MS = 10000;
export const ACTION_TIMEOUT_MS = 30000;
export const DISPOSE_TIMEOUT_MS = 3000;

const ACTIONS = new Set(['playAction', 'stopAction', 'updateAction', 'customAction']);

export function tagFor(instanceId) {
  return `cvp-ograf-${String(instanceId).toLowerCase().replace(/[^a-z0-9-]/g, '-')}`;
}

const TIMED_OUT = Symbol('timed out');

function messageOf(error) {
  if (error instanceof Error) return error.message || error.name;
  return String(error);
}

// A graphic's ReturnPayload -> a result row. Undefined is 200.
function outcome(seq, instanceId, value) {
  const row = { seq, instanceId, statusCode: 200 };
  if (value && typeof value === 'object') {
    if (Number.isInteger(value.statusCode)) row.statusCode = value.statusCode;
    if (typeof value.statusMessage === 'string') row.statusMessage = value.statusMessage;
    if (Number.isInteger(value.currentStep)) row.currentStep = value.currentStep;
    if (value.result !== undefined) row.result = value.result;
  }
  return row;
}

export function createHarness(deps) {
  const { importModule, defineElement, createElement, mount, unmount, setHidden, post } = deps;
  const setTimer = deps.setTimeout ?? globalThis.setTimeout;
  const clearTimer = deps.clearTimeout ?? globalThis.clearTimeout;
  const instances = new Map();
  let nextZ = 0;

  // Resolves with the call's value, rejects with its error, or resolves TIMED_OUT.
  function withTimeout(call, ms) {
    return new Promise((resolve, reject) => {
      const timer = setTimer(() => resolve(TIMED_OUT), ms);
      let pending;
      try {
        pending = Promise.resolve(call());
      } catch (error) {
        clearTimer(timer);
        reject(error);
        return;
      }
      pending.then((value) => { clearTimer(timer); resolve(value); },
        (error) => { clearTimer(timer); reject(error); });
    });
  }

  function remove(record) {
    if (record.removed) return;
    record.removed = true;
    instances.delete(record.instanceId);
    if (record.mounted) unmount(record.instanceId);
  }

  function enqueue(record, task) {
    record.queue = record.queue.then(task, task);
  }

  function load(msg) {
    const { seq, instanceId } = msg;
    if (instances.has(instanceId)) {
      post({ seq, instanceId, statusCode: 409, statusMessage: `instance ${instanceId} already loaded` });
      return;
    }
    const record = { instanceId, element: null, mounted: false, removed: false, hidden: msg.hidden !== false, queue: Promise.resolve() };
    instances.set(instanceId, record);
    record.queue = (async () => {
      try {
        const module = await importModule(msg.moduleUrl);
        const Graphic = module?.default;
        if (typeof Graphic !== 'function') throw new Error(`${msg.moduleUrl} has no default export class`);
        // A class can back one tag only: each instance defines its own subclass.
        defineElement(tagFor(instanceId), class extends Graphic {});
        if (record.removed) {
          post({ seq, instanceId, statusCode: 409, statusMessage: 'disposed during load' });
          return;
        }
        record.element = createElement(tagFor(instanceId));
        mount(instanceId, record.element, { hidden: record.hidden, z: ++nextZ });
        record.mounted = true;
        const value = await withTimeout(() => record.element.load({
          data: msg.data ?? {}, renderType: 'realtime', renderCharacteristics: msg.renderCharacteristics,
        }), LOAD_TIMEOUT_MS);
        if (record.removed) {
          post({ seq, instanceId, statusCode: 409, statusMessage: 'disposed during load' });
          return;
        }
        if (value === TIMED_OUT) {
          remove(record);
          post({ seq, instanceId, statusCode: 504, statusMessage: `load did not resolve within ${LOAD_TIMEOUT_MS} ms` });
          return;
        }
        const row = outcome(seq, instanceId, value);
        if (row.statusCode >= 400) remove(record);
        post(row);
      } catch (error) {
        remove(record);
        post({ seq, instanceId, statusCode: 550, statusMessage: messageOf(error) });
      }
    })();
  }

  function action(msg) {
    const { seq, instanceId, method } = msg;
    const record = instances.get(instanceId);
    if (!record) {
      post({ seq, instanceId, statusCode: 404, statusMessage: `unknown instance ${instanceId}` });
      return;
    }
    enqueue(record, async () => {
      if (record.removed) {
        post({ seq, instanceId, statusCode: 404, statusMessage: `unknown instance ${instanceId}` });
        return;
      }
      const element = record.element;
      if (!ACTIONS.has(method) || typeof element?.[method] !== 'function') {
        post({ seq, instanceId, statusCode: 404, statusMessage: `unknown action ${method}` });
        return;
      }
      const params = msg.params ?? {};
      const argument = method === 'customAction'
        ? { id: params.id, payload: params.payload, skipAnimation: params.skipAnimation }
        : params;
      try {
        const value = await withTimeout(() => element[method](argument), ACTION_TIMEOUT_MS);
        if (value === TIMED_OUT) {
          post({ seq, instanceId, statusCode: 504, statusMessage: `${method} did not resolve within ${ACTION_TIMEOUT_MS} ms` });
          return;
        }
        post(outcome(seq, instanceId, value));
      } catch (error) {
        post({ seq, instanceId, statusCode: 550, statusMessage: messageOf(error) });
      }
    });
  }

  // Dispose does not wait behind a hung action: the graphic goes now.
  async function dispose(msg) {
    const { seq, instanceId } = msg;
    const record = instances.get(instanceId);
    if (!record) {
      post({ seq, instanceId, statusCode: 404, statusMessage: `unknown instance ${instanceId}` });
      return;
    }
    const timeoutMs = Number.isFinite(msg.timeoutMs) ? msg.timeoutMs : DISPOSE_TIMEOUT_MS;
    const element = record.element;
    instances.delete(instanceId);
    let row = { seq, instanceId, statusCode: 200 };
    if (element && typeof element.dispose === 'function') {
      try {
        const value = await withTimeout(() => element.dispose(), timeoutMs);
        row = value === TIMED_OUT
          ? { seq, instanceId, statusCode: 504, statusMessage: `dispose did not resolve within ${timeoutMs} ms` }
          : outcome(seq, instanceId, value);
      } catch (error) {
        row = { seq, instanceId, statusCode: 550, statusMessage: messageOf(error) };
      }
    }
    remove(record);
    post(row);
  }

  function visibility(msg, hidden) {
    const record = instances.get(msg.instanceId);
    if (!record) return;
    record.hidden = hidden;  // a show before the mount applies at the mount
    if (record.mounted) setHidden(msg.instanceId, hidden);
  }

  return {
    receive(msg) {
      switch (msg?.op) {
        case 'load': load(msg); break;
        case 'action': action(msg); break;
        case 'show': visibility(msg, false); break;
        case 'hide': visibility(msg, true); break;
        case 'dispose': dispose(msg); break;
        default:
          if (msg && msg.seq !== undefined) post({ seq: msg.seq, instanceId: msg.instanceId, statusCode: 400, statusMessage: `unknown op ${msg?.op}` });
      }
    },
  };
}

// OGraf lane 2 Task 7b: MP4 media inside graphics. The package cache holds a
// WebM (AV1/VP9 + Opus) copy of each MP4 and the scheme handler serves it for
// the original path, so the page only has to stop refusing the MP4 types.
// MSE cannot be served that way (the page appends fragmented MP4 itself): it is
// refused loudly, and the graphic's load or action fails with that reason.
const MP4_TYPE = /^\s*(video\/(mp4|x-m4v|quicktime)|audio\/(mp4|x-m4a|aac))\b/i;

export function isMp4Type(type) {
  return MP4_TYPE.test(String(type ?? ''));
}

export function rewriteSourceType(element) {
  const type = element?.getAttribute?.('type');
  if (!isMp4Type(type)) return;
  element.setAttribute('type', /^\s*audio\//i.test(type) ? 'audio/webm' : 'video/webm');
}

export function installMediaShim(win) {
  const media = win.HTMLMediaElement?.prototype;
  if (media && !media.__cvpOgrafShim) {
    const canPlayType = media.canPlayType;
    media.canPlayType = function cvpCanPlayType(type) {
      return isMp4Type(type) ? 'probably' : canPlayType.call(this, type);
    };
    media.__cvpOgrafShim = true;
  }
  const MSE = win.MediaSource;
  if (MSE && !MSE.__cvpOgrafShim) {
    const isTypeSupported = MSE.isTypeSupported.bind(MSE);
    MSE.isTypeSupported = (type) => (isMp4Type(type) ? false : isTypeSupported(type));
    const addSourceBuffer = MSE.prototype.addSourceBuffer;
    MSE.prototype.addSourceBuffer = function cvpAddSourceBuffer(type) {
      if (isMp4Type(type)) throw new Error('MSE MP4 is not supported');
      return addSourceBuffer.call(this, type);
    };
    MSE.__cvpOgrafShim = true;
  }
  // <source type="video/mp4"> in markup a graphic adds: rewritten as it is
  // inserted, before the media element runs its source selection.
  if (win.MutationObserver && win.document) {
    const observer = new win.MutationObserver((records) => {
      for (const record of records) {
        if (record.type === 'attributes' && record.target?.tagName === 'SOURCE') rewriteSourceType(record.target);
        for (const node of record.addedNodes ?? []) {
          if (node.tagName === 'SOURCE') rewriteSourceType(node);
          node.querySelectorAll?.('source').forEach(rewriteSourceType);
        }
      }
    });
    observer.observe(win.document.documentElement, { childList: true, subtree: true, attributes: true, attributeFilter: ['type'] });
  }
}

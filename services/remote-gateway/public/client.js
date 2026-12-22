// Transport-agnostic remote client: the store every page reads, and send(action, args).
//
// Engine truth: a command is "applied" only when CVP replied ok AND a state frame with
// seq >= reply.seq has arrived (docs/remote-protocol.md §1). Until then the page shows it pending.
// Nothing is queued or replayed: with the link down, send() fails at once.
//
// A transport moves gateway messages ({type:'state'|'result'|'meters'|'link'|'hello'}) in and
// {type:'invoke'} out. GatewayTransport talks to the real gateway; DemoTransport is a fake CVP.

import { isLeaseCovered, READ_ONLY_ACTIONS, roleAllows as tableAllows } from './access-rules.js';
import { toView, joinedSince } from './map.js';

// Actions that take one JSON object (contract §1). Existing actions keep positional args.
export const OBJECT_ACTIONS = new Set([
  'transport.cut', 'transport.auto', 'transport.transition.set', 'input.preview', 'input.program',
  'control.lease.acquire', 'control.lease.release', 'control.lease.takeover',
  'audio.strip.set', 'audio.monitor.source.set', 'qa.list', 'qa.approve', 'qa.in', 'qa.next', 'qa.out',
  'scene.route.framing.set',
]);
// Positional parameter order, copied from CoreVideoPro.Control/ControlActionRegistry.cs.
export const POSITIONAL = {
  'scene.select': ['sceneId'],
  'scene.list': [],
  'scene.tiles.names.set': ['enabled'],
  'transport.ftb.set': ['enabled'],
  'transport.record.set': ['on'],
  'transport.stream.set': ['on'],
  'transport.virtualcam.set': ['on'],
  'transport.ndi.set': ['on'],
  'graphics.playOutAll': [],
  'graphics.playIn': ['rowId', 'sourceId'],
  'graphics.playOut': ['rowId', 'sourceId', 'instanceId'],
  'audio.route.set': ['sourceId', 'busId', 'enabled', 'gainDb', 'authorityEpoch', 'expectedRevision', 'operationId'],
  'audio.mastering.target': ['index'],
  'audio.masterLimiter.set': ['on'],
  'audio.monitor.volume': ['volume'],
};
export function encodeArgs(action, obj = {}) {
  if (Array.isArray(obj)) return obj;  // already the wire arguments
  const order = POSITIONAL[action];
  if (!order) return [obj];
  const a = order.map(k => (obj[k] === undefined ? null : obj[k]));
  while (a.length && a[a.length - 1] === null) a.pop();
  return a;
}
export function decodeArgs(action, args = []) {
  const order = POSITIONAL[action];
  if (!order) return (args[0] && typeof args[0] === 'object') ? args[0] : {};
  return Object.fromEntries(order.map((k, i) => [k, args[i] ?? undefined]));
}

const MESSAGES = {
  'cvp-offline': 'CVP is offline. Nothing was sent; the show is holding.',
  'link-down': 'Not connected to the gateway. Nothing was sent.',
  'link-lost': 'The link dropped before CVP answered. Check the tally to see whether it happened.',
  'ack-timeout': 'CVP accepted the command but its state never confirmed it. Check the tally.',
  'role-denied': 'Your role does not allow that.',
  forbidden: 'Your role does not allow that.',
  'rate-limited': 'Too many commands at once; the gateway dropped this one. Try again.',
  'bad-request': 'The gateway refused a malformed command (a bug in this page).',
  'lease-held': 'Someone else has the switcher.',
  'needs-switcher': 'That graphic changes the shot (Tile names or tied to scenes), so only the TD can run it.',
  'target-unknown': 'CVP could not check what that graphic affects. Nothing was sent; try again.',
};
export class CommandError extends Error {
  constructor(code, action, detail) {
    const text = MESSAGES[code] || code || 'Command failed';
    super(text + (detail ? ` (${detail})` : ''));
    this.code = code; this.action = action;
  }
}

let ridCounter = 0;
const newRequestId = () => `r${Date.now().toString(36)}-${(++ridCounter).toString(36)}`;

export class RemoteClient {
  constructor({ transport, ackTimeoutMs = 10000, now = () => Date.now(), timers = globalThis } = {}) {
    this.transport = transport;
    this.ackTimeoutMs = ackTimeoutMs;
    this.now = now;
    this.timers = timers;
    this.raw = null;            // last ControlState
    this.seq = -1;              // last state seq
    this.view = toView(null);
    this.sceneList = null;      // scene.list reply, when state carries no scenes
    this.meters = null;         // last {type:'meters'} frame, with receivedAt
    this.me = null;             // {id, name, role} from the gateway hello
    this.link = { status: 'connecting', socket: false, cvp: null, rttMs: null, retryInMs: null, attempt: 0, reason: null };
    this.events = [];           // input joined events, acknowledged locally
    this.pending = new Map();   // requestId -> {action, args, resolve, reject, sentAt, result, timer}
    this.subs = new Set();
    this.meterSubs = new Set();
    this.wantScenes = false;
    this._sceneListAsked = false;
    this.wantVideo = false;     // gateway pages that show video: tell the gateway on every (re)connect
    this.video = null;          // last {type:'video', state, epoch} from the gateway
  }

  // Video demand (contract section 8): the gateway enables CVP's WHIP output while any page wants it.
  setWantVideo(want) {
    this.wantVideo = !!want;
    if (this.link.socket) this.transport.send({ type: 'video', want: this.wantVideo });
  }

  start() {
    this.transport.connect({
      onOpen: () => {
        this.link.socket = true; this.link.attempt = 0; this.link.retryInMs = null; this._sceneListAsked = false;
        if (this.wantVideo) this.transport.send({ type: 'video', want: true });
        this._linkChanged(); this._startPing();
      },
      onMessage: (m) => this._onMessage(m),
      onClose: (info = {}) => {
        this.link.socket = false; this.link.cvp = null; this.meters = null;
        this.link.retryInMs = info.retryInMs ?? null; this.link.attempt = info.attempt ?? this.link.attempt;
        this.link.reason = info.fatal ? (info.reason || 'rejected') : null;
        this._failAll('link-lost');
        this._linkChanged();
      },
    });
    return this;
  }

  // Only transports that can measure the link without touching CVP (the contract has no ping yet).
  _startPing() {
    if (!this.transport.supportsPing || this._pingTimer) return;
    const go = () => { if (this.link.socket) { this._pingAt = this.now(); this.transport.ping(); } };
    go(); this._pingTimer = this.timers.setInterval(go, 2500);
  }

  subscribe(fn) { this.subs.add(fn); fn(this.view, { kind: 'init' }); return () => this.subs.delete(fn); }
  onMeters(fn) { this.meterSubs.add(fn); return () => this.meterSubs.delete(fn); }
  _emit(evt) { for (const fn of this.subs) { try { fn(this.view, evt); } catch (e) { console.error(e); } } }

  isUp() { return this.link.status === 'up'; }
  holdsLease() { const l = this.view.lease; return !!(l && this.me?.id && l.holderId === this.me.id); }
  // The role decides what this page may do at all; the lease only decides whose turn it is.
  // Until hello says who we are, nothing is allowed (the controls stay off rather than guess).
  mayInvoke(action, args) {
    const role = this.me?.role;
    if (!role) return false;
    return READ_ONLY_ACTIONS.has(action) || roleAllows(role, action, args);
  }
  /** The lease rules CVP advertises for this client's show. The latest word wins: the gateway's hello or link frame (a CVP
   *  (re)connected: 1 until it says otherwise), then every state; once a state has spoken, a missing value there means 1. */
  get leaseRules() { return Number.isInteger(this.advertisedLeaseRules) && this.advertisedLeaseRules >= 1 ? this.advertisedLeaseRules : 1; }
  isSwitcherAction(action, args) { return isSwitcherAction(action, args, this.leaseRules); }
  canSwitch() { return this.mayInvoke('transport.cut') && (!this.view.lease || this.holdsLease()); }
  // Watch-only (producer): decided by the role on every page, not only pages with a switcher pill.
  viewOnly() { return !!this.me?.role && !['transport.cut', 'graphics.playIn', 'audio.strip.set'].some((a) => this.mayInvoke(a)); }

  send(action, args = {}) {
    if (this.me?.role && !this.mayInvoke(action, Array.isArray(args) ? args : encodeArgs(action, args))) return Promise.reject(new CommandError('forbidden', action));
    if (!this.link.socket) return Promise.reject(new CommandError('link-down', action));
    if (this.link.cvp === 'down') return Promise.reject(new CommandError('cvp-offline', action));
    const requestId = newRequestId();
    return new Promise((resolve, reject) => {
      const p = { action, args, resolve, reject, sentAt: this.now(), result: null, timer: null };
      p.timer = this.timers.setTimeout(() => this._settle(requestId, new CommandError('ack-timeout', action)), this.ackTimeoutMs);
      this.pending.set(requestId, p);
      const ok = this.transport.send({ type: 'invoke', requestId, action, args: encodeArgs(action, args) });
      if (ok === false) this._settle(requestId, new CommandError('link-down', action));
      else this._emit({ kind: 'pending', requestId, action, args });
    });
  }

  ackEvent(id) { this.events = id === 'all' ? [] : this.events.filter(e => e.id !== id); this._emit({ kind: 'events' }); }

  _onMessage(m) {
    if (!m || typeof m !== 'object') return;
    switch (m.type) {
      case 'hello': case 'welcome':
        if (typeof m.leaseRules === 'number') this.advertisedLeaseRules = m.leaseRules;
        this.me = m.client || m.me || null;
        this.connId = typeof m.connId === 'string' ? m.connId : null;   // this socket; video sessions are bound to it
        this.videoTracks = Array.isArray(m.videoTracks) ? m.videoTracks.filter(t => typeof t === 'string') : null;   // tracks this role may play
        if (m.cvp === 'up' || m.cvp === 'down') { this.link.cvp = m.cvp; this._linkChanged(false); }
        this._emit({ kind: 'me' });
        break;
      case 'ping': this.transport.send({ type: 'pong' }); break;
      case 'link':
        this.link.cvp = m.cvp === 'down' ? 'down' : 'up';
        if (typeof m.leaseRules === 'number') this.advertisedLeaseRules = m.leaseRules;  // a CVP (re)connected: its rules start over
        if (this.link.cvp === 'down') { this.meters = null; this._failAll('link-lost'); }
        this._linkChanged();
        break;
      case 'state': this._onState(m); break;
      case 'pong': if (this._pingAt != null) { this.link.rttMs = this.now() - this._pingAt; this._pingAt = null; } break;
      case 'result': this._onResult(m); break;
      case 'error': if (m.requestId) this._onResult(m); else console.warn('gateway error', m.error); break;
      case 'video':
        this.video = { state: m.state, epoch: typeof m.epoch === 'number' ? m.epoch : 0 };
        this._emit({ kind: 'video', video: this.video });
        break;
      case 'video-evicted':
        this._emit({ kind: 'video-evicted', resource: m.resource });
        break;
      case 'meters':
        this.meters = { ...m, receivedAt: this.now() };
        for (const fn of this.meterSubs) { try { fn(this.meters); } catch (e) { console.error(e); } }
        break;
    }
  }

  _onState(m) {
    const seq = typeof m.seq === 'number' ? m.seq : this.seq + 1;
    this.seq = seq;   // a CVP restart may start seq again from 0: the newest frame always wins
    this.raw = m.state || {};
    if (this.link.cvp !== 'down') this.link.cvp = 'up';
    const prev = this.view;
    this.view = toView(this.raw, { sceneList: this.sceneList, prev, now: this.now() });
    this.advertisedLeaseRules = this.view.leaseRules;  // every state speaks: absent there means 1 (v1.5.0 and older)
    const joined = prev.inputs.length ? joinedSince(prev, this.view) : [];
    for (const i of joined) this.events.push({ id: `join-${i.slot}-${this.now()}`, kind: 'join', slot: i.slot, sourceId: i.sourceId, name: i.name, at: this.now() });
    this._linkChanged(false);
    this._maybeListScenes();
    // Resolve before emitting, so a page redrawing on 'applied' clears its pending mark in the same frame.
    const applied = [];
    for (const [id, p] of this.pending) if (p.result && p.result.seq <= seq) applied.push([id, p]);
    for (const [id] of applied) this._settle(id, null);
    this._emit({ kind: 'state', seq, applied: applied.map(([id, p]) => ({ requestId: id, action: p.action, args: p.args })) });
  }

  _onResult(m) {
    const p = this.pending.get(m.requestId);
    if (!p) return;
    this.link.rttMs = this.now() - p.sentAt;
    if (m.ok === false || m.type === 'error') {
      this._settle(m.requestId, new CommandError(m.error || 'failed', p.action, m.detail || m.message));
      return;
    }
    if (p.action === 'control.lease.acquire' || p.action === 'control.lease.takeover') {
      if (m.data?.holderId && !this.me?.id) this.me = { ...(this.me || {}), id: m.data.holderId };
    }
    p.result = { ok: true, data: m.data ?? null, seq: typeof m.seq === 'number' ? m.seq : this.seq };
    if (p.result.seq <= this.seq) this._settle(m.requestId, null);
  }

  _settle(requestId, err) {
    const p = this.pending.get(requestId);
    if (!p) return;
    this.pending.delete(requestId);
    this.timers.clearTimeout(p.timer);
    if (err) { p.reject(err); this._emit({ kind: 'error', error: err, action: p.action, args: p.args }); }
    else { p.resolve(p.result); this._emit({ kind: 'applied', action: p.action, args: p.args, result: p.result }); }
  }

  _failAll(code) { for (const [id, p] of [...this.pending]) this._settle(id, new CommandError(code, p.action)); }

  _linkChanged(emit = true) {
    const l = this.link;
    const status = l.reason ? 'rejected' : !l.socket ? (l.attempt > 0 || this.raw ? 'reconnecting' : 'connecting') : l.cvp === 'down' ? 'cvp-down' : l.cvp === 'up' ? 'up' : 'waiting';
    const changed = status !== l.status;
    l.status = status;
    if (emit || changed) this._emit({ kind: 'link', status });
  }

  // scene.list fills in scene names when the state frames carry none (contract leaves the
  // scene list out of ControlState). Asked once per connection, and again if Program/Preview
  // point at a scene we have never heard of.
  async _maybeListScenes() {
    if (!this.wantScenes || Array.isArray(this.raw?.scenes) || this.link.status !== 'up') return;
    const known = new Set((this.sceneList || []).map(s => s.id));
    this._sceneMisses ||= new Set();
    const unknown = [this.raw?.activeSceneId, this.raw?.previewSceneId].filter(id => id && !known.has(id) && !this._sceneMisses.has(id));
    if (this._sceneListAsked && !unknown.length) return;
    if (this._sceneListBusy) return;
    this._sceneListAsked = true; this._sceneListBusy = true;
    try {
      const r = await this.send('scene.list', {});
      if (Array.isArray(r?.data?.scenes)) {
        this.sceneList = r.data.scenes;
        const listed = new Set(this.sceneList.map(s => s.id));
        for (const id of unknown) if (!listed.has(id)) this._sceneMisses.add(id);   // hidden (e.g. input full-frame) scenes
        this.view = toView(this.raw, { sceneList: this.sceneList, prev: this.view, now: this.now() });
        this._emit({ kind: 'state', seq: this.seq, applied: [] });
      }
    } catch { /* role without scene.* or CVP busy: scenes stay as ids */ }
    finally { this._sceneListBusy = false; }
  }
}

// Role allow-lists (contract §5) and the switcher lease: the gateway's own generated code
// (access-rules.js, from role-table.json and CVP's registry). The gateway enforces them; pages use
// them only to grey out controls, and the demo transport uses them to behave like the gateway.
//
// CVP advertises the lease rules it applies (the gateway's hello, then every state: leaseRules). Each
// RemoteClient keeps its own (client.leaseRules); the functions below take them as an argument and
// assume rules 1 without it (v1.5.0 and older never advertise: graphics are switcher actions there).

// Which lease buttons the switcher pill shows: the holder can hand the switcher back (release);
// anyone else with lease rights takes a free switcher (acquire) or takes it over (with a confirm).
export function leaseButtons({ mine, lease, mayTake, mayRelease }) {
  if (mine) return mayRelease ? ['release'] : [];
  if (!mayTake) return [];
  return [lease ? 'takeover' : 'acquire'];
}

// Runs one lease action (acquire / release / takeover) with a busy flag that always clears: after a
// refusal (lease-held, forbidden) or a lost link as much as after success, so the pill never sticks.
export async function runLeaseAction(act, onBusy) {
  onBusy(true);
  try { return await act(); } finally { onBusy(false); }
}

// The switcher lock note (engine.js paintLease). Pure, so a page can never throw while painting it:
// before the hello names the role the page is locked with no lease, and the note is then empty.
export function leaseNote({ roleOk, locked, lease, role, rules = 1 }) {
  if (!role) return '';   // no hello yet: say nothing rather than guess
  // Under rules 2 lower thirds and Q&A are outside the lease (owner ruling 2026-12-20): say so to a role that may fire them.
  const still = rules >= 2 && roleAllows(role, 'graphics.playIn') ? ' Lower thirds and Q&A still work.' : '';
  if (!roleOk) return `Your role (${String(role || '').toUpperCase()}) can't use the switcher.${still || ' These controls are view-only.'}`;
  if (!locked || !lease) return '';
  return `${lease.holderName}${lease.local ? ' at the CVP desk' : ''} has the switcher — your switcher controls are off until you take it.${still}`;
}

export function roleAllows(role, action, args = undefined) {
  if (!role) return true;   // unknown role (no hello yet): let the gateway decide
  return tableAllows(role, action, args);
}

// Switcher calls are refused with lease-held when another client holds the lease (contract §1).
export function isSwitcherAction(action, args = undefined, rules = 1) {
  return isLeaseCovered(action, args, rules);
}

/** A control the switcher lock leaves live: this role may make the call, and the lease does not cover it. */
export function leaseFreeFor(role, action, args = undefined, rules = 1) {
  return !!role && tableAllows(role, action, args) && !isLeaseCovered(action, args, rules);
}

// The TD Q&A note when the view has no queue. Pure (tested): offline or no state yet is never reported as
// "no queue"; only a CVP that is up and has sent its state without one (an older CVP) gets that sentence.
export function qaMissingNote({ cvpUp, hasState }) {
  if (!cvpUp) return 'Not connected to CVP. Questions appear when it reconnects.';
  if (!hasState) return 'Waiting for CVP…';
  return 'This CVP does not report a Q&amp;A queue (update CVP).';
}

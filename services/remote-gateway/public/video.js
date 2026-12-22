// WhepPlayer: plays CVP's WebRTC multiview (and, on A1, the monitor-audio track) through the gateway.
// No library: one recvonly RTCPeerConnection per page.
//
//   POST   /show/<id>/whep?conn=<connId>&tracks=multiview[,monitor-audio]   -> 201 {type:"offer", sdp, tracks:[{trackName, mid}], resource, iceServers}
//   PATCH  <resource>  (application/sdp: this page's answer)  -> 204
//   DELETE <resource>  (leaving)                              -> 204
//
// The gateway sends the SFU's offer (server-offer playback: Cloudflare Realtime's documented
// subscribe flow) and the page answers; docs/reference/remote-protocol.md section 8.
// Auth: an invite page sends Authorization: Bearer <invite>; a signed-in page rides on its cookie.
//
// States: idle -> connecting -> playing; waiting (CVP is not publishing yet), retrying (backoff),
// unavailable (this gateway has no video set up), failed (access refused: never retried), evicted
// (the gateway retired this page's session for a newer one: not retried), stalled (connected but
// no new video frame decoded for ~3 s: rebuilt with backoff), stopped.
// The session belongs to the page's gateway socket (`conn`, from its hello): it ends with it.

export const FATAL_STATUSES = new Set([401, 403]);
// Players parked here wait for the operator (reload): a new epoch never restarts them.
export const PARKED = new Set(['failed', 'evicted', 'unavailable']);

/**
 * Follows the gateway's {type:'video', state, epoch}. Only 'live' plays. Any other state stops the
 * player at once, so a frozen last frame is never shown as LIVE; the placeholder and the honest
 * note come back. A new epoch (CVP published again) restarts playback, except for a player parked
 * by a refusal (401/403), an eviction or a gateway without video.
 */
export function syncVideoState(p, g, last) {
  if (!g) return { action: 'none', lastEpoch: last };
  if (g.state !== 'live') return { action: p.running ? 'stop' : 'none', lastEpoch: last };
  if (PARKED.has(p.state)) return { action: 'none', lastEpoch: g.epoch };
  if (g.epoch !== last) return { action: 'restart', lastEpoch: g.epoch };
  return { action: p.running && p.state !== 'stopped' ? 'none' : 'start', lastEpoch: last };
}
/** The page's wanted tracks the gateway allows this role (hello.videoTracks); multiview only if unknown. */
export function allowedTracks(wanted, allowed) {
  const ok = Array.isArray(allowed) ? allowed : ['multiview'];
  return wanted.filter(t => ok.includes(t));
}


export function whepEndpoint(showId, tracks, connId) {
  return `/show/${encodeURIComponent(showId)}/whep?conn=${encodeURIComponent(connId)}&tracks=${tracks.map(encodeURIComponent).join(',')}`;
}

/**
 * Puts the m-sections with the given mids into ONE media stream (the first mid's msid stream id), so the browser
 * lip-syncs them: WebRTC synchronizes the audio and video of a stream. Cloudflare's SFU offers every track in its
 * own stream, so without this the A1's picture and monitor audio play unsynchronized (the monitor ran 55-110 ms
 * behind the picture: rehearsal 2026-12-20). Rewrites `a=msid:` and `a=ssrc:<n> msid:/mslabel:`; adds `a=msid:`
 * to a section that has none. Anything else, and an SDP without every listed mid, is returned unchanged.
 */
export function syncSdp(sdp, mids) {
  if (typeof sdp !== 'string' || !Array.isArray(mids) || mids.length < 2) return sdp;
  const eol = sdp.includes('\r\n') ? '\r\n' : '\n';
  const lines = sdp.split(eol);
  const sections = [];   // [{start, end, mid}]
  lines.forEach((l, i) => { if (l.startsWith('m=')) { if (sections.length) sections.at(-1).end = i; sections.push({ start: i, end: lines.length, mid: null }); } else if (sections.length && l.startsWith('a=mid:')) sections.at(-1).mid = l.slice(6).trim(); });
  const byMid = new Map(sections.map(s => [s.mid, s]));
  if (!mids.every(m => byMid.has(String(m)))) return sdp;
  const lead = byMid.get(String(mids[0]));
  let stream = null;
  for (let i = lead.start; i < lead.end && !stream; i++) { const m = /^a=msid:(\S+)/.exec(lines[i]); if (m) stream = m[1]; }
  if (!stream) return sdp;
  const extra = new Map();   // line index -> line to insert after it
  for (const mid of mids.slice(1)) {
    const sec = byMid.get(String(mid));
    let hasMsid = false;
    for (let i = sec.start; i < sec.end; i++) {
      let m;
      if ((m = /^a=msid:\S+(.*)$/.exec(lines[i]))) { lines[i] = `a=msid:${stream}${m[1]}`; hasMsid = true; }
      else if ((m = /^(a=ssrc:\d+ msid:)\S+(.*)$/.exec(lines[i]))) lines[i] = `${m[1]}${stream}${m[2]}`;
      else if ((m = /^(a=ssrc:\d+ mslabel:)\S+$/.exec(lines[i]))) lines[i] = `${m[1]}${stream}`;
    }
    if (!hasMsid) {
      let at = sec.start;
      for (let i = sec.start; i < sec.end; i++) if (lines[i].startsWith('a=mid:')) at = i;
      extra.set(at, `a=msid:${stream} cvp-sync-${mid}`);
    }
  }
  const out = [];
  lines.forEach((l, i) => { out.push(l); if (extra.has(i)) out.push(extra.get(i)); });
  return out.join(eol);
}

export class WhepPlayer {
  constructor({
    endpoint, invite = null, syncTracks = null,
    fetchImpl = (...a) => globalThis.fetch(...a), PeerConnection = globalThis.RTCPeerConnection,
    timers = globalThis, random = Math.random,
    minDelayMs = 1000, maxDelayMs = 15000, connectTimeoutMs = 12000, gatherTimeoutMs = 2000, disconnectGraceMs = 4000,
    watchIntervalMs = 1000, stallChecks = 3,
  } = {}) {
    Object.assign(this, { endpoint, invite, syncTracks, fetchImpl, PeerConnection, timers, random, minDelayMs, maxDelayMs, connectTimeoutMs, gatherTimeoutMs, disconnectGraceMs, watchIntervalMs, stallChecks });
    this.state = 'idle';
    this.detail = { reason: null, retryInMs: null, attempt: 0 };
    this.attempt = 0;
    this.gen = 0;              // connection attempt id: late results of an older attempt are ignored
    this.pc = null;
    this.resource = null;
    this.running = false;
    this.timer = null;         // retry / connect-timeout / disconnect-grace timer
    this.watch = null;         // stall watchdog (interval) while connected
    this.changeSubs = new Set();
    this.trackSubs = new Set();
  }

  onChange(fn) { this.changeSubs.add(fn); return () => this.changeSubs.delete(fn); }
  onTrack(fn) { this.trackSubs.add(fn); return () => this.trackSubs.delete(fn); }

  _set(state, detail = {}) {
    this.state = state;
    this.detail = { reason: null, retryInMs: null, attempt: this.attempt, ...detail };
    for (const fn of this.changeSubs) { try { fn(this.state, this.detail); } catch (e) { console.error(e); } }
  }

  _headers(extra = {}) {
    return this.invite ? { Authorization: `Bearer ${this.invite}`, ...extra } : extra;
  }

  /** Starts (idempotent while running). */
  start() {
    if (this.running && !['failed', 'unavailable', 'stopped', 'evicted'].includes(this.state)) return;
    this.running = true;
    this.attempt = 0;
    this._connect();
  }

  /** Tears down and connects again now (the publisher changed: new epoch). */
  restart() {
    this.running = true;
    this.attempt = 0;
    this._teardown();
    this._connect();
  }

  stop() {
    this.running = false;
    this.gen++;
    this._teardown();
    this._set('stopped');
  }

  /**
   * The gateway retired `resource` ({type:"video-evicted"}). If it is this page's current session,
   * stop without retrying, so two sessions can never keep evicting each other.
   */
  evicted(resource) {
    if (!resource || resource !== this.resource) return false;
    this.resource = null;          // already gone on the gateway: no DELETE
    this.running = false;
    this.gen++;
    this._teardown();
    this._set('evicted', { reason: 'evicted' });
    return true;
  }

  _clearTimer() { if (this.timer != null) { this.timers.clearTimeout(this.timer); this.timer = null; } }

  _stopWatch() { if (this.watch != null) { this.timers.clearInterval(this.watch); this.watch = null; } }

  /**
   * Stall watchdog: a connection can stay "connected" while no picture arrives (publisher gone,
   * SFU forwarding stopped). Every watchIntervalMs it reads the inbound video's framesDecoded; after
   * stallChecks reads without progress the session is rebuilt with backoff. The backoff resets only
   * when frames really advance, so a session that connects but never decodes cannot spin at 1 s.
   */
  _startWatch(pc, stale) {
    this._stopWatch();
    let last = -1, still = 0, busy = false;
    this.watch = this.timers.setInterval(async () => {
      if (busy) return;
      if (stale() || this.pc !== pc) { this._stopWatch(); return; }
      busy = true;
      let frames = null;
      try {
        const report = await pc.getStats();
        report.forEach((st) => {
          if (st.type === 'inbound-rtp' && (st.kind ?? st.mediaType) === 'video' && typeof st.framesDecoded === 'number') frames = Math.max(frames ?? 0, st.framesDecoded);
        });
      } catch { /* treated as no progress */ }
      busy = false;
      if (stale() || this.pc !== pc) return;
      if (frames !== null && frames > last) {
        if (frames > 0) this.attempt = 0;
        last = frames; still = 0;
        return;
      }
      if (++still >= this.stallChecks) this._retry('stalled', 'stalled');
    }, this.watchIntervalMs);
  }

  _deleteResource(resource) {
    Promise.resolve()
      .then(() => this.fetchImpl(resource, { method: 'DELETE', headers: this._headers(), credentials: 'same-origin', keepalive: true }))
      .catch(() => {});
  }

  _teardown() {
    this._clearTimer();
    this._stopWatch();
    const pc = this.pc, resource = this.resource;
    this.pc = null; this.resource = null;
    if (pc) { try { pc.ontrack = null; pc.onconnectionstatechange = null; pc.close(); } catch { /* already closed */ } }
    // Best effort: the gateway also ends a socket's sessions when the socket closes.
    if (resource) this._deleteResource(resource);
  }

  delayFor(attempt) {
    const base = Math.min(this.maxDelayMs, this.minDelayMs * 2 ** Math.max(0, attempt - 1));
    return Math.round(base * (0.75 + this.random() * 0.5));
  }

  _retry(reason, state = 'retrying') {
    if (!this.running) return;
    this._teardown();
    this.attempt += 1;
    const retryInMs = this.delayFor(this.attempt);
    this._set(state, { reason, retryInMs });
    const gen = ++this.gen;
    this.timer = this.timers.setTimeout(() => { this.timer = null; if (gen === this.gen) this._connect(); }, retryInMs);
  }

  async _connect() {
    if (!this.running) return;
    this._clearTimer();
    const gen = ++this.gen;
    const stale = () => gen !== this.gen || !this.running;
    this._set('connecting');

    const url = typeof this.endpoint === 'function' ? this.endpoint() : this.endpoint;
    if (!url) { this._retry('no-socket', 'waiting'); return; }   // no gateway socket yet
    let res, body;
    try {
      res = await this.fetchImpl(url, { method: 'POST', headers: this._headers(), credentials: 'same-origin' });
      body = await res.json().catch(() => null);
    } catch {
      if (!stale()) this._retry('unreachable');
      return;
    }
    if (stale()) {
      // Stopped or restarted while the POST was in flight: the session it made is nobody's.
      if (res.status === 201 && typeof body?.resource === 'string') this._deleteResource(body.resource);
      return;
    }
    if (res.status === 409) { this._retry(body?.error || 'not-live', 'waiting'); return; }
    if (res.status === 503 && body?.error === 'video-not-configured') { this.running = false; this._set('unavailable', { reason: body.error }); return; }
    if (FATAL_STATUSES.has(res.status)) { this.running = false; this._set('failed', { reason: body?.error || `http-${res.status}` }); return; }
    if (res.status !== 201 || !body || body.type !== 'offer' || typeof body.sdp !== 'string' || typeof body.resource !== 'string') {
      this._retry(body?.error || `http-${res.status}`);
      return;
    }
    this.resource = body.resource;
    const byMid = new Map((body.tracks || []).map(t => [String(t.mid), t.trackName]));

    let pc;
    try {
      pc = new this.PeerConnection({ iceServers: Array.isArray(body.iceServers) ? body.iceServers : [] });
    } catch {
      this._retry('no-webrtc');
      return;
    }
    this.pc = pc;
    pc.ontrack = (e) => {
      if (stale()) return;
      const name = byMid.get(String(e.transceiver?.mid)) || (e.track?.kind === 'video' ? 'multiview' : null);
      if (!name) return;
      for (const fn of this.trackSubs) { try { fn(name, e.track); } catch (err) { console.error(err); } }
    };
    pc.onconnectionstatechange = () => {
      if (stale()) return;
      const s = pc.connectionState;
      if (s === 'connected') {
        this._clearTimer();
        this._set('playing');
        this._startWatch(pc, stale);
      } else if (s === 'failed' || s === 'closed') {
        this._retry(`ice-${s}`);
      } else if (s === 'disconnected') {
        // Often recovers by itself; give it a moment before rebuilding.
        this._clearTimer();
        this.timer = this.timers.setTimeout(() => { this.timer = null; if (!stale() && pc.connectionState !== 'connected') this._retry('ice-disconnected'); }, this.disconnectGraceMs);
      }
    };
    // Bounded: a connection that never comes up is rebuilt.
    this.timer = this.timers.setTimeout(() => { this.timer = null; if (!stale() && this.state !== 'playing') this._retry('connect-timeout'); }, this.connectTimeoutMs);

    try {
      // syncTracks (the A1 page): play these tracks as one lip-synced stream (syncSdp); otherwise the offer as is.
      const syncMids = Array.isArray(this.syncTracks) ? this.syncTracks.map(n => [...byMid].find(([, t]) => t === n)?.[0]).filter(m => m != null) : [];
      const offerSdp = syncMids.length >= 2 ? syncSdp(body.sdp, syncMids) : body.sdp;
      await pc.setRemoteDescription({ type: 'offer', sdp: offerSdp });
      const answer = await pc.createAnswer();
      await pc.setLocalDescription(answer);
      await this._gathered(pc);
      if (stale()) return;
      const sdp = pc.localDescription?.sdp || answer.sdp;
      const r = await this.fetchImpl(body.resource, { method: 'PATCH', headers: this._headers({ 'content-type': 'application/sdp' }), body: sdp, credentials: 'same-origin' });
      if (stale()) return;
      if (FATAL_STATUSES.has(r.status)) { this.running = false; this._teardown(); this._set('failed', { reason: `http-${r.status}` }); return; }
      if (!r.ok) { this._retry(`answer-http-${r.status}`); return; }
    } catch {
      if (!stale()) this._retry('negotiation-failed');
    }
  }

  /** Waits for ICE gathering to complete, at most gatherTimeoutMs (the SFU is ICE-lite; host candidates do). */
  _gathered(pc) {
    if (pc.iceGatheringState === 'complete') return Promise.resolve();
    return new Promise((resolve) => {
      let t = null;
      const done = () => { this.timers.clearTimeout(t); pc.onicegatheringstatechange = null; resolve(); };
      t = this.timers.setTimeout(done, this.gatherTimeoutMs);
      pc.onicegatheringstatechange = () => { if (pc.iceGatheringState === 'complete') done(); };
    });
  }
}

// GatewayTransport: the browser's socket to the hosted gateway (docs/remote-protocol.md §5).
//   wss://<same host>/show/<showId>/client?invite=<token>   (invite link)
//   wss://<same host>/show/<showId>/client                  (signed in with Google: the cookie authenticates)
// Reconnects with capped exponential backoff and jitter. Nothing is queued while closed:
// send() returns false and the client fails the command at once.

// Close codes the gateway may use to refuse an invite. Retrying cannot fix these.
// 4401 = signed out / session over, 4403 = access revoked or kicked, 4009 = invite in use on another
// device (or released from this one). 4005 (role changed) is NOT fatal: the page reconnects and the
// gateway's hello carries the new role.
export const FATAL_CLOSE_CODES = new Set([1008, 4001, 4003, 4009, 4401, 4403, 4404]);
// 4010: an unclaimed invite's socket came without the device cookie (this page loaded before the
// invite lock existed). Reloading the page claims the invite; at most once a minute, else it is fatal.
export const DEVICE_REQUIRED = 4010;
const RELOAD_KEY = 'cvp-device-reload';
function reloadOnce(storage, loc, now) {
  try {
    const last = Number(storage?.getItem(RELOAD_KEY) || 0);
    if (now - last < 60_000) return false;
    storage.setItem(RELOAD_KEY, String(now));
  } catch { return false; }
  loc.reload();
  return true;
}

export function gatewayUrl(loc, showId, invite) {
  const proto = loc.protocol === 'https:' ? 'wss:' : 'ws:';
  const base = `${proto}//${loc.host}/show/${encodeURIComponent(showId)}/client`;
  return invite ? `${base}?invite=${encodeURIComponent(invite)}` : base;
}

export class GatewayTransport {
  constructor({ url, WebSocketImpl = globalThis.WebSocket, timers = globalThis, random = Math.random, minDelayMs = 500, maxDelayMs = 10000,
    reload = () => reloadOnce(globalThis.sessionStorage, globalThis.location, Date.now()) } = {}) {
    this.mode = 'gateway';
    this.supportsPing = true;   // contract §6: the gateway answers {type:'ping'} with {type:'pong'}
    this.url = url;
    this.WS = WebSocketImpl;
    this.timers = timers;
    this.random = random;
    this.minDelayMs = minDelayMs;
    this.maxDelayMs = maxDelayMs;
    this.reload = reload;
    this.ws = null;
    this.attempt = 0;
    this.closed = false;
    this.retryTimer = null;
  }

  connect(handlers) { this.h = handlers; this._open(); }

  _open() {
    if (this.closed) return;
    let ws;
    try { ws = new this.WS(this.url); } catch (e) { this._scheduleRetry({ code: 0, reason: String(e) }); return; }
    this.ws = ws;
    ws.onopen = () => { this.attempt = 0; this.h.onOpen?.(); };
    ws.onmessage = (e) => {
      let m; try { m = JSON.parse(typeof e.data === 'string' ? e.data : String(e.data)); } catch { return; }
      this.h.onMessage?.(m);
    };
    ws.onerror = () => { /* onclose follows; it decides */ };
    ws.onclose = (e) => {
      if (this.ws !== ws) return;
      this.ws = null;
      if (e?.code === DEVICE_REQUIRED) {
        this.closed = true;
        if (this.reload()) return;
        this.h.onClose?.({ fatal: true, code: e.code, reason: 'invite-in-use', attempt: this.attempt }); return;
      }
      if (FATAL_CLOSE_CODES.has(e?.code)) { this.closed = true; this.h.onClose?.({ fatal: true, code: e.code, reason: e.reason || 'invite-rejected', attempt: this.attempt }); return; }
      this._scheduleRetry(e || {});
    };
  }

  delayFor(attempt) {
    const base = Math.min(this.maxDelayMs, this.minDelayMs * 2 ** Math.max(0, attempt - 1));
    return Math.round(base * (0.75 + this.random() * 0.5));
  }

  _scheduleRetry(e) {
    if (this.closed) return;
    this.attempt += 1;
    const retryInMs = this.delayFor(this.attempt);
    this.h.onClose?.({ fatal: false, code: e.code, reason: e.reason, attempt: this.attempt, retryInMs });
    this.timers.clearTimeout(this.retryTimer);
    this.retryTimer = this.timers.setTimeout(() => this._open(), retryInMs);
  }

  send(msg) {
    const ws = this.ws;
    if (!ws || ws.readyState !== 1) return false;
    ws.send(JSON.stringify(msg));
    return true;
  }

  ping() { this.send({ type: 'ping' }); }

  close() { this.closed = true; this.timers.clearTimeout(this.retryTimer); try { this.ws?.close(1000); } catch { /* already closed */ } }
}

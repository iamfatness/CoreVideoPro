import { exports } from "cloudflare:workers";

export const ADMIN = "test-admin-token-not-a-secret-0123456789";
const ORIGIN = "https://gateway.test";

let counter = 0;
/** Unique show id per test so Durable Object state never leaks between tests. */
export function freshShowId(): string {
  counter += 1;
  return `show-${Date.now().toString(36)}-${counter}`;
}

export function gw(path: string, init?: RequestInit): Promise<Response> {
  // Redirects are asserted, never followed (the OAuth redirect points at Google).
  return exports.default.fetch(new Request(ORIGIN + path, { redirect: "manual", ...init }));
}

let provisionIp = 0;
export async function provision(showId: string): Promise<string> {
  // A fresh client IP per provision: the endpoint is rate limited per IP.
  provisionIp += 1;
  const res = await gw(`/show/${showId}/provision`, {
    method: "POST",
    headers: { Authorization: `Bearer ${ADMIN}`, "cf-connecting-ip": `203.0.113.${provisionIp % 250}-${provisionIp}` },
  });
  if (res.status !== 201) throw new Error(`provision failed: ${res.status}`);
  return ((await res.json()) as { showSecret: string }).showSecret;
}

export async function mintInvite(showId: string, secret: string, role: string, name = `${role} person`): Promise<{ id: string; token: string }> {
  const res = await gw(`/show/${showId}/invites`, {
    method: "POST",
    headers: { Authorization: `Bearer ${secret}`, "content-type": "application/json" },
    body: JSON.stringify({ role, name }),
  });
  if (res.status !== 201) throw new Error(`mint failed: ${res.status}`);
  return (await res.json()) as { id: string; token: string };
}

type Msg = Record<string, unknown>;

/** A test-side WebSocket that buffers frames and lets tests await the next matching one. */
export class Sock {
  readonly frames: Msg[] = [];
  private waiters: { pred: (m: Msg) => boolean; resolve: (m: Msg) => void }[] = [];
  private cursor = 0;
  closeCode: number | null = null;
  closeReason = "";
  readonly closed: Promise<{ code: number; reason: string }>;

  constructor(readonly ws: WebSocket) {
    let resolveClosed!: (v: { code: number; reason: string }) => void;
    this.closed = new Promise((r) => (resolveClosed = r));
    ws.addEventListener("message", (ev) => {
      const m = JSON.parse(ev.data as string) as Msg;
      this.frames.push(m);
      this.waiters = this.waiters.filter((w) => {
        if (w.pred(m)) {
          w.resolve(m);
          return false;
        }
        return true;
      });
    });
    ws.addEventListener("close", (ev) => {
      this.closeCode = ev.code;
      this.closeReason = ev.reason;
      resolveClosed({ code: ev.code, reason: ev.reason });
    });
    ws.accept();
  }

  send(m: unknown): void {
    this.ws.send(typeof m === "string" ? m : JSON.stringify(m));
  }

  /** Next frame (after previously consumed ones) matching pred. */
  next(pred: (m: Msg) => boolean = () => true, timeoutMs = 2000): Promise<Msg> {
    for (let i = this.cursor; i < this.frames.length; i++) {
      if (pred(this.frames[i])) {
        this.cursor = i + 1;
        return Promise.resolve(this.frames[i]);
      }
    }
    return new Promise((resolve, reject) => {
      const t = setTimeout(() => reject(new Error(`timeout waiting for frame; have ${JSON.stringify(this.frames)}`)), timeoutMs);
      this.waiters.push({
        pred,
        resolve: (m) => {
          clearTimeout(t);
          this.cursor = this.frames.length;
          resolve(m);
        },
      });
    });
  }

  ofType(type: string): Msg[] {
    return this.frames.filter((f) => f.type === type);
  }

  close(): void {
    try {
      this.ws.close(1000, "done");
    } catch {
      /* ignore */
    }
  }
}

export async function openSocket(path: string, headers: Record<string, string> = {}): Promise<{ res: Response; sock?: Sock }> {
  const res = await gw(path, { headers: { Upgrade: "websocket", ...headers } });
  if (res.status !== 101 || !res.webSocket) return { res };
  return { res, sock: new Sock(res.webSocket) };
}

export async function connectCvp(showId: string, secret: string): Promise<Sock> {
  const { res, sock } = await openSocket(`/show/${showId}/cvp?key=${encodeURIComponent(secret)}`);
  if (!sock) throw new Error(`cvp connect failed: ${res.status}`);
  return sock;
}

/** A browser's device cookie (invites lock to the first device that opens them), as a Cookie header. */
export function deviceCookie(secret: string): string {
  return `__Host-cvp_device=${secret}`;
}

/** The one device every helper-driven invite page uses, so its sockets and playback share the claim. */
export const TEST_DEVICE = deviceCookie("test-device-secret-not-a-secret-0123456789");

export async function connectClient(showId: string, token: string, cookie = TEST_DEVICE): Promise<Sock> {
  const { res, sock } = await openSocket(`/show/${showId}/client?invite=${encodeURIComponent(token)}`, { Cookie: cookie });
  if (!sock) throw new Error(`client connect failed: ${res.status}`);
  await sock.next((m) => m.type === "hello");
  return sock;
}

/** Wait until no new frames arrive for `ms` (used to assert something did NOT arrive). */
export function settle(ms = 150): Promise<void> {
  return new Promise((r) => setTimeout(r, ms));
}

/** Sets up a provisioned show with CVP connected and one client per requested role. */
export async function showWith(roles: string[]): Promise<{ showId: string; secret: string; cvp: Sock; clients: Record<string, Sock> }> {
  const showId = freshShowId();
  const secret = await provision(showId);
  const cvp = await connectCvp(showId, secret);
  const clients: Record<string, Sock> = {};
  for (const role of roles) {
    const inv = await mintInvite(showId, secret, role);
    clients[role] = await connectClient(showId, inv.token);
  }
  return { showId, secret, cvp, clients };
}

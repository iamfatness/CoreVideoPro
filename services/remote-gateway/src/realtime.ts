// Cloudflare Realtime SFU HTTPS API client (https://developers.cloudflare.com/realtime/sfu/api/).
// The gateway brokers WHIP (CVP publishes) and WHEP-style playback (browsers subscribe) on top of it:
// the app token stays in the Worker, CVP and browsers only ever see their own SDP.
// Nothing here logs: SDP, tokens and session ids stay out of the logs.

export const REALTIME_API = "https://rtc.live.cloudflare.com/v1";
/** Every SFU call has one total deadline. */
export const REALTIME_TIMEOUT_MS = 8000;

export type SessionDescription = { type: "offer" | "answer"; sdp: string };
export type TrackResult = { mid?: string; trackName?: string; sessionId?: string; errorCode?: string; errorDescription?: string };
type TracksResponse = {
  sessionDescription?: SessionDescription;
  requiresImmediateRenegotiation?: boolean;
  tracks?: TrackResult[];
  errorCode?: string;
  errorDescription?: string;
};

export class RealtimeError extends Error {
  constructor(
    readonly step: string,
    readonly status: number,
    readonly code: string,
  ) {
    super(`realtime ${step} failed: ${status} ${code}`);
  }
}

export type RealtimeConfig = { appId: string; token: string };

/**
 * The app id and token, or null when they are missing or malformed. In production REALTIME_APP_TOKEN
 * is in wrangler.jsonc secrets.required, so a deploy without it fails and this never returns null.
 * The null path is kept for `wrangler dev` (a .dev.vars without the token only warns) and for tests:
 * the gateway then runs with video reported as "unavailable" instead of failing every page, and the
 * pages say video is not set up.
 */
export function realtimeConfig(env: { REALTIME_APP_ID?: string; REALTIME_APP_TOKEN?: string }): RealtimeConfig | null {
  const appId = (env.REALTIME_APP_ID ?? "").trim();
  const token = (env.REALTIME_APP_TOKEN ?? "").trim();
  if (!/^[A-Za-z0-9_-]{8,128}$/.test(appId) || token.length < 16) return null;
  return { appId, token };
}

export class RealtimeClient {
  constructor(
    private readonly cfg: RealtimeConfig,
    private readonly fetchImpl: typeof fetch = (input, init) => fetch(input, init),
  ) {}

  private async call(step: string, method: string, path: string, body?: unknown): Promise<TracksResponse & { sessionId?: string }> {
    let res: Response;
    try {
      res = await this.fetchImpl(`${REALTIME_API}/apps/${this.cfg.appId}${path}`, {
        method,
        headers: { Authorization: `Bearer ${this.cfg.token}`, ...(body !== undefined ? { "content-type": "application/json" } : {}) },
        body: body !== undefined ? JSON.stringify(body) : undefined,
        signal: AbortSignal.timeout(REALTIME_TIMEOUT_MS),
      });
    } catch {
      throw new RealtimeError(step, 0, "unreachable");
    }
    const parsed = (await res.json().catch(() => null)) as (TracksResponse & { sessionId?: string }) | null;
    if (!res.ok || !parsed) throw new RealtimeError(step, res.status, parsed?.errorCode ?? "bad-response");
    if (parsed.errorCode) throw new RealtimeError(step, res.status, parsed.errorCode);
    return parsed;
  }

  /** POST /sessions/new (no body). */
  async newSession(): Promise<string> {
    const r = await this.call("session", "POST", "/sessions/new");
    if (typeof r.sessionId !== "string" || r.sessionId.length === 0) throw new RealtimeError("session", 200, "no-session-id");
    return r.sessionId;
  }

  /** Publishes the offerer's media sections (location "local") and returns the SFU answer. */
  async publish(sessionId: string, offerSdp: string, tracks: { mid: string; trackName: string }[]): Promise<{ answer: string; tracks: TrackResult[] }> {
    const r = await this.call("publish", "POST", `/sessions/${encodeURIComponent(sessionId)}/tracks/new`, {
      sessionDescription: { type: "offer", sdp: offerSdp },
      tracks: tracks.map((t) => ({ location: "local", mid: t.mid, trackName: t.trackName })),
    });
    if (r.sessionDescription?.type !== "answer" || typeof r.sessionDescription.sdp !== "string") throw new RealtimeError("publish", 200, "no-answer");
    return { answer: r.sessionDescription.sdp, tracks: r.tracks ?? [] };
  }

  /** Subscribes a receiving session to published tracks; returns the SFU offer the endpoint must answer. */
  async subscribe(sessionId: string, remote: { sessionId: string; trackName: string }[]): Promise<{ offer: string; tracks: TrackResult[] }> {
    const r = await this.call("subscribe", "POST", `/sessions/${encodeURIComponent(sessionId)}/tracks/new`, {
      tracks: remote.map((t) => ({ location: "remote", sessionId: t.sessionId, trackName: t.trackName })),
    });
    if (r.sessionDescription?.type !== "offer" || typeof r.sessionDescription.sdp !== "string") throw new RealtimeError("subscribe", 200, "no-offer");
    return { offer: r.sessionDescription.sdp, tracks: r.tracks ?? [] };
  }

  /** PUT /renegotiate with the endpoint's answer. */
  async renegotiate(sessionId: string, answerSdp: string): Promise<void> {
    await this.call("renegotiate", "PUT", `/sessions/${encodeURIComponent(sessionId)}/renegotiate`, {
      sessionDescription: { type: "answer", sdp: answerSdp },
    });
  }

  /** Stops forwarding without SDP (force close). Already-closed tracks count as closed. */
  async closeTracks(sessionId: string, mids: string[]): Promise<void> {
    if (mids.length === 0) return;
    await this.call("close", "PUT", `/sessions/${encodeURIComponent(sessionId)}/tracks/close`, {
      tracks: mids.map((mid) => ({ mid })),
      force: true,
    });
  }
}

/** The a=mid values of an SDP, in media-section order. */
export function sdpMids(sdp: string): string[] {
  const mids: string[] = [];
  for (const line of sdp.split(/\r?\n/)) {
    const m = /^a=mid:(\S+)\s*$/.exec(line);
    if (m) mids.push(m[1]);
  }
  return mids;
}

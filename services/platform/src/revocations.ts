// The revocation list (contract C5; spec 7.4), served only over the Service Binding (src/rpc.ts).
//
// Rows of `revocations` whose window is still open (`expires_at > now`): machine ids revoked in the
// last access-token lifetime (sign-out, release, refresh reuse, org suspension), and token `jti`s
// (none in phase 1; phase 3 person tokens use them). Read across organisations by design, so the
// list carries ids and times only: never an org id, a name or a key. Expired rows are dropped from
// the answer at once and deleted by the sweep (src/sweep.ts).

import { isoTime } from "./lib/http";
import { REVOCATION_WINDOW_MS } from "./machines/machines";

export type RevocationList = {
  v: 1;
  generated_at: string;
  window_s: number;
  machines: { id: string; revoked_at: string }[];
  jtis: { jti: string; exp: string }[];
};

/** The C5 list at `now` (epoch ms). */
export async function revocationList(db: D1Database, now: number): Promise<RevocationList> {
  const { results } = await db
    .prepare("SELECT kind, value, revoked_at, expires_at FROM revocations WHERE expires_at > ? ORDER BY revoked_at, value")
    .bind(now)
    .all<{ kind: "machine" | "jti"; value: string; revoked_at: number; expires_at: number }>();
  const list: RevocationList = { v: 1, generated_at: isoTime(now) as string, window_s: REVOCATION_WINDOW_MS / 1000, machines: [], jtis: [] };
  for (const r of results) {
    if (r.kind === "machine") list.machines.push({ id: r.value, revoked_at: isoTime(r.revoked_at) as string });
    else list.jtis.push({ jti: r.value, exp: isoTime(r.expires_at) as string });
  }
  return list;
}

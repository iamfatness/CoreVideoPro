// Seat pools (spec 8.3-8.5; R12 and R44 `seats`). An organisation's seats per product are
// `purchased` (Stripe, phase 4; 0 until then) + `granted` (the sum of its active grants), less
// `in_use` (its live licensed leases: rows in `leases` with released_at IS NULL AND expires_at > now;
// a trial lease has no row and takes no seat, spec 8.6). `available` never goes below 0: when seats
// fall below use nobody is kicked (spec 8.4), so in_use can exceed purchased + granted for a while.
//
// grantedSql is the one definition of "granted". The conditional seat upsert (src/leases/leases.ts)
// uses it, phase 4 adds `purchased` to it, and seatSummaries' grouped read shares its active-window
// condition.

export const SEAT_PRODUCTS = ["pro", "edge"] as const;
export type SeatProduct = (typeof SEAT_PRODUCTS)[number];
/** Grantable products: the seat products plus the Volt switch. */
export type GrantProduct = SeatProduct | "volt";

/** The product whose seats (or, for `volt-server`, whose switch) a machine of each kind uses. */
export const productForMachine = { pro: "pro", edge: "edge", "volt-server": "volt" } as const satisfies Record<string, GrantProduct>;

export type SeatCounts = { purchased: number; granted: number; in_use: number; available: number };
export type SeatSummary = { pro: SeatCounts; edge: SeatCounts; volt: { on: boolean } };

const GRANT_PRODUCTS: readonly GrantProduct[] = ["pro", "edge", "volt"];

/** SQL: a grant row is active at `now` (a placeholder such as "?2"). */
function activeGrant(now: string): string {
  return `starts_at <= ${now} AND (ends_at IS NULL OR ends_at > ${now})`;
}

/**
 * The SQL expression for an org's granted seats of `product` at a time: the sum of its active
 * grants, 0 when none. `org` and `now` are the caller's placeholders (D1 binds positional
 * parameters, so the caller numbers them, for example `{ org: "?1", now: "?2" }`). `product` is
 * inlined, and only from the fixed set, so it can never carry input.
 */
export function grantedSql(product: GrantProduct, p: { org: string; now: string }): string {
  if (!GRANT_PRODUCTS.includes(product)) throw new Error(`not a grant product: ${String(product)}`);
  return `COALESCE((SELECT SUM(quantity) FROM grants WHERE org_id = ${p.org} AND product = '${product}' AND ${activeGrant(p.now)}), 0)`;
}

function pool(granted: number, in_use: number): SeatCounts {
  const purchased = 0;
  return { purchased, granted, in_use, available: Math.max(0, purchased + granted - in_use) };
}

/** Live licensed leases per org and seat product, from one grouped read (`volt-server` takes no seat). */
async function inUse(db: D1Database, org_ids: readonly string[], now: number): Promise<Map<string, Record<SeatProduct, number>>> {
  const out = new Map<string, Record<SeatProduct, number>>();
  if (org_ids.length === 0) return out;
  const { results } = await db
    .prepare(
      `SELECT org_id, product, COUNT(*) AS n FROM leases
       WHERE org_id IN (SELECT value FROM json_each(?1)) AND product IN ('pro', 'edge') AND released_at IS NULL AND expires_at > ?2
       GROUP BY org_id, product`,
    )
    .bind(JSON.stringify(org_ids), now)
    .all<{ org_id: string; product: SeatProduct; n: number }>();
  for (const r of results) {
    const u = out.get(r.org_id) ?? { pro: 0, edge: 0 };
    u[r.product] = r.n;
    out.set(r.org_id, u);
  }
  return out;
}

/** One org's seats at `now` (R12). */
export async function seatSummary(db: D1Database, org_id: string, now: number): Promise<SeatSummary> {
  const row = await db
    .prepare(
      `SELECT ${grantedSql("pro", { org: "?1", now: "?2" })} AS pro, ${grantedSql("edge", { org: "?1", now: "?2" })} AS edge, ${grantedSql("volt", { org: "?1", now: "?2" })} AS volt`,
    )
    .bind(org_id, now)
    .first<{ pro: number; edge: number; volt: number }>();
  const used = (await inUse(db, [org_id], now)).get(org_id);
  return { pro: pool(row?.pro ?? 0, used?.pro ?? 0), edge: pool(row?.edge ?? 0, used?.edge ?? 0), volt: { on: (row?.volt ?? 0) > 0 } };
}

/**
 * Many orgs' seats at `now` (R44) from one grouped read, never one query per org. Every id asked
 * for is in the map (zeros when it has no grants).
 */
export async function seatSummaries(db: D1Database, org_ids: readonly string[], now: number): Promise<Map<string, SeatSummary>> {
  const out = new Map<string, SeatSummary>();
  if (org_ids.length === 0) return out;
  // The ids go in as one JSON array (D1 caps bound parameters at 100; R44 lists up to 1000 orgs).
  const { results } = await db
    .prepare(
      `SELECT org_id, product, SUM(quantity) AS n FROM grants
       WHERE org_id IN (SELECT value FROM json_each(?1)) AND ${activeGrant("?2")}
       GROUP BY org_id, product`,
    )
    .bind(JSON.stringify(org_ids), now)
    .all<{ org_id: string; product: GrantProduct; n: number }>();
  const granted = new Map<string, Record<GrantProduct, number>>();
  for (const r of results) {
    const g = granted.get(r.org_id) ?? { pro: 0, edge: 0, volt: 0 };
    g[r.product] = r.n;
    granted.set(r.org_id, g);
  }
  const used = await inUse(db, org_ids, now);
  for (const id of org_ids) {
    const g = granted.get(id);
    const u = used.get(id);
    out.set(id, { pro: pool(g?.pro ?? 0, u?.pro ?? 0), edge: pool(g?.edge ?? 0, u?.edge ?? 0), volt: { on: (g?.volt ?? 0) > 0 } });
  }
  return out;
}

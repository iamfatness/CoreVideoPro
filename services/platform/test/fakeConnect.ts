// Test-only auxiliary Worker standing in for corevideo-connect (vitest.config.ts transpiles it and
// runs it as the Worker named "corevideo-connect", so the CONNECT binding in wrangler.jsonc
// resolves to its ConnectAdmin entrypoint). It records every call (the crew exactly as sent) and
// answers like Connect would for an enabled show. Its only rules are Connect's crew rules, so the
// R68 tests can read back what a call did:
// - the crew list's shape as Connect's parseCrew checks it across entries (two invite entries with
//   one email, a duplicate id, or a `from_invite` naming an invite entry of the same list: 400 crew);
// - reconcile: a person entry keeps its row; else its `from_invite` turns that invite's Invited row
//   into the person's row in place (the invite id stays as provenance); else a new row. An invite
//   entry keeps the row that carries its invite (Invited, or the person it became); else a new
//   Invited row, restored (`restored_at`) when settings were kept for its email. An Invited row
//   whose invite left the list is removed and its email's settings kept. A person row whose person
//   left the list is removed.
// Platform checks are what the tests prove: the fake authorises nothing.
//
// Its default fetch is the test control (bound to the tests as CONNECT_FAKE, never to the Worker
// under test):
//   GET  /calls?key=<show id | caller person id>   -> {calls:[{method, args}]}
//   POST /mode {key, mode}                           mode: "ok" | "throw" | "slow" | {status, error}
//   POST /nodes {key, nodes}                         the nodes listNodes answers for that caller
//   POST /pad {key, visible, gone}                   that show also holds `visible` guest rows and
//                                                    `gone` rows (counted in members_total only)
//   POST /no-total {key}                             that show's view has no members_total (an old Connect)
//   POST /mode-after {key, method, mode}             `mode` for every call after the next call of `method`
// Calls are keyed by the platform show id (org methods) or the caller's person id (server methods),
// so test files running at the same time never see each other's calls. It logs nothing.

import { WorkerEntrypoint } from "cloudflare:workers";
import type { AdminShow, Caller, CrewEntry, PlatformShow } from "../src/connect/adminApi";

type Mode = "ok" | "throw" | "slow" | { status: number; error: string };
type Call = { method: string; args: unknown[] };
type Row = { member: string; kind: "person" | "invited"; person: string | null; invite: string | null; email: string | null; name: string; restored_at: number | null };
type Show = { rows: Row[]; kept: Set<string>; pad: { visible: number; gone: number } };

const calls = new Map<string, Call[]>();
const modes = new Map<string, Mode>();
/** A mode that starts with the next call of a method on that key (POST /mode-after). */
const modesAfter = new Map<string, { method: string; mode: Mode }>();
/** Nodes listNodes answers for a caller (POST /nodes {key, nodes}); none by default. */
const nodes = new Map<string, unknown[]>();
const shows = new Map<string, Show>();
/** Shows whose view leaves members_total out (POST /no-total). */
const noTotal = new Set<string>();
let memberSeq = 0;

/**
 * The guest code in every link URL this fake makes (Connect puts it in the fragment).
 * test/connect.test.ts FAKE_LINK_CODE holds the same value and looks for it in logs and audit. Not
 * exported: a Worker module may export only handlers and entrypoints.
 */
const FAKE_LINK_CODE = "FAKECODEnotsecret0123456789abcdef";
const B32 = "abcdefghijklmnopqrstuvwxyz234567";

function newMember(): string {
  let n = ++memberSeq;
  let out = "";
  for (let i = 0; i < 16; i++) {
    out = B32[n % 32] + out;
    n = Math.floor(n / 32);
  }
  return `mb_${out}`;
}

function record(key: string, method: string, args: unknown[]): void {
  const list = calls.get(key) ?? [];
  list.push({ method, args: structuredClone(args) });
  calls.set(key, list);
}

function showOf(id: string): Show {
  let s = shows.get(id);
  if (!s) {
    s = { rows: [], kept: new Set(), pad: { visible: 0, gone: 0 } };
    shows.set(id, s);
  }
  return s;
}

/** Connect's cross-entry crew checks (validate.ts parseCrew); true when the list would be 400 crew. */
function badCrew(crew: CrewEntry[]): boolean {
  const people = new Set<string>();
  const invites = new Set<string>();
  const emails = new Set<string>();
  const from: string[] = [];
  for (const c of crew) {
    if ("invite_id" in c) {
      if (invites.has(c.invite_id)) return true;
      invites.add(c.invite_id);
      if (c.email !== null) {
        if (emails.has(c.email) || c.email !== c.email.trim().toLowerCase()) return true;
        emails.add(c.email);
      }
    } else {
      if (people.has(c.person_id)) return true;
      people.add(c.person_id);
      if (c.from_invite) from.push(c.from_invite);
    }
  }
  return from.some((i) => invites.has(i));
}

/** Connect's reconcile of the person and invited rows against the crew (see the header). */
function reconcile(show: Show, crew: CrewEntry[]): void {
  const keep: Row[] = [];
  const used = new Set<Row>();
  const take = (r: Row | undefined) => {
    if (r && !used.has(r)) {
      used.add(r);
      keep.push(r);
      return true;
    }
    return false;
  };
  const nowS = Math.floor(Date.now() / 1000);
  for (const c of crew) {
    if ("invite_id" in c) continue;
    const own = show.rows.find((r) => r.kind === "person" && r.person === c.person_id);
    if (own) {
      own.name = c.name;
      take(own);
      continue;
    }
    const invited = c.from_invite ? show.rows.find((r) => r.kind === "invited" && r.invite === c.from_invite) : undefined;
    if (invited) {
      invited.kind = "person";
      invited.person = c.person_id;
      invited.name = c.name;
      invited.email = null;
      take(invited);
      continue;
    }
    take({ member: newMember(), kind: "person", person: c.person_id, invite: null, email: null, name: c.name, restored_at: null });
  }
  for (const c of crew) {
    if (!("invite_id" in c)) continue;
    const row = show.rows.find((r) => r.invite === c.invite_id);
    if (row) {
      if (row.kind === "invited") {
        row.name = c.name;
        row.email = c.email;
      }
      take(row);
      continue;
    }
    const restored = c.email !== null && show.kept.delete(c.email);
    take({ member: newMember(), kind: "invited", person: null, invite: c.invite_id, email: c.email, name: c.name, restored_at: restored ? nowS : null });
  }
  for (const r of show.rows) if (!used.has(r) && r.kind === "invited" && r.email !== null) show.kept.add(r.email);
  show.rows = keep;
}

function view(id: string): AdminShow {
  const show = showOf(id);
  const members: AdminShow["members"] = show.rows.map((r) => ({
    member: r.member,
    role: null,
    overrides: { assigns: [], feeds: [], ifbs: [], controller: null, all_talk: null },
    tally_pin: null,
    kind: r.kind,
    person: r.person,
    invite: r.invite,
    restored_at: r.restored_at,
    name: r.name,
    effective: { id: r.member, kind: "person", person: r.person, name: r.name, assigns: [], role: null, feeds: [], ifb_talk: [], controller: false, all_talk: false, tally_pin: null },
  }));
  for (let i = 0; i < show.pad.visible; i++) {
    const member = `mb_pad${B32[Math.floor(i / 32) % 32]}${B32[i % 32]}aaaaaaaaaaa`;
    members.push({
      member,
      role: null,
      overrides: { assigns: [], feeds: [], ifbs: [], controller: null, all_talk: null },
      tally_pin: null,
      kind: "guest_link",
      person: null,
      invite: null,
      restored_at: null,
      name: `Guest ${i}`,
      effective: { id: member, kind: "guest_link", person: null, name: `Guest ${i}`, assigns: [], role: null, feeds: [], ifb_talk: [], controller: false, all_talk: false, tally_pin: null },
    });
  }
  const out: AdminShow = {
    enabled: true,
    version: 1,
    settings: { region: "us-east-1", guest_slots: 5, starts_at: null, ends_at: null, ifb_duck_db: -12 },
    channels: [{ id: 1, name: "Production", color: "#3366ff" }],
    roles: [],
    members,
    members_total: members.length + show.pad.gone,
    feeds: [],
    ifbs: [],
    links: [],
    live: { state: "idle", sessions: 0 },
  };
  if (noTotal.has(id)) delete (out as Partial<AdminShow>).members_total;
  return out;
}

async function answer<T>(key: string, method: string, args: unknown[], value: () => T, crew?: CrewEntry[]): Promise<unknown> {
  record(key, method, args);
  const mode = modes.get(key) ?? "ok";
  const after = modesAfter.get(key);
  if (after && after.method === method) {
    modesAfter.delete(key);
    modes.set(key, after.mode);
  }
  if (mode === "throw") throw new Error("fake connect down");
  if (mode === "slow") await new Promise((r) => setTimeout(r, 4500));
  if (typeof mode === "object") return { ok: false, status: mode.status, error: mode.error };
  if (crew) {
    if (badCrew(crew)) return { ok: false, status: 400, error: "crew" };
    reconcile(showOf(key), crew);
  }
  return { ok: true, value: value() };
}

function org<T>(method: string, c: Caller, show: PlatformShow, crew: CrewEntry[], rest: unknown[], value?: () => T): Promise<unknown> {
  return answer(show.id, method, [c, show, crew, ...rest], value ?? (() => view(show.id) as unknown as T), crew);
}

export class ConnectAdmin extends WorkerEntrypoint {
  getShow(c: Caller, show: PlatformShow, crew: CrewEntry[]) {
    return org("getShow", c, show, crew, []);
  }
  enableShow(c: Caller, show: PlatformShow, crew: CrewEntry[], s: unknown) {
    return org("enableShow", c, show, crew, [s]);
  }
  putSettings(c: Caller, show: PlatformShow, crew: CrewEntry[], s: unknown) {
    return org("putSettings", c, show, crew, [s]);
  }
  putChannels(c: Caller, show: PlatformShow, crew: CrewEntry[], x: unknown) {
    return org("putChannels", c, show, crew, [x]);
  }
  putRole(c: Caller, show: PlatformShow, crew: CrewEntry[], x: unknown) {
    return org("putRole", c, show, crew, [x]);
  }
  putMember(c: Caller, show: PlatformShow, crew: CrewEntry[], x: unknown) {
    return org("putMember", c, show, crew, [x]);
  }
  addGuest(c: Caller, show: PlatformShow, crew: CrewEntry[], x: unknown) {
    return org("addGuest", c, show, crew, [x]);
  }
  removeGuest(c: Caller, show: PlatformShow, crew: CrewEntry[], x: unknown) {
    return org("removeGuest", c, show, crew, [x]);
  }
  putFeeds(c: Caller, show: PlatformShow, crew: CrewEntry[], x: unknown) {
    return org("putFeeds", c, show, crew, [x]);
  }
  putIfbs(c: Caller, show: PlatformShow, crew: CrewEntry[], x: unknown) {
    return org("putIfbs", c, show, crew, [x]);
  }
  createLink(c: Caller, show: PlatformShow, crew: CrewEntry[], x: unknown) {
    return org("createLink", c, show, crew, [x], () => ({ id: "gl_abcdefghijklmnop", url: `https://connect.test/j#${FAKE_LINK_CODE}` }));
  }
  revokeLink(c: Caller, show: PlatformShow, crew: CrewEntry[], x: unknown) {
    return org("revokeLink", c, show, crew, [x]);
  }
  startShow(c: Caller, show: PlatformShow, crew: CrewEntry[]) {
    return org("startShow", c, show, crew, [], () => ({ ...view(show.id), live: { state: "starting", sessions: 0 } }));
  }
  syncCrew(c: Caller, show: PlatformShow, crew: CrewEntry[]) {
    return org("syncCrew", c, show, crew, [], () => null);
  }
  listNodes(c: Caller) {
    return answer(c.person_id, "listNodes", [c], () => ({ settings: { max_nodes: 4, capacity: null, spare_per_region: 0 }, nodes_counted: (nodes.get(c.person_id) ?? []).length, nodes: nodes.get(c.person_id) ?? [], alerts: [] }));
  }
  nodeAction(c: Caller, node: string, action: string) {
    return answer(c.person_id, "nodeAction", [c, node, action], () => ({ state: "starting" }));
  }
  putFleetSettings(c: Caller, s: unknown) {
    return answer(c.person_id, "putFleetSettings", [c, s], () => ({ max_nodes: 4, capacity: null, spare_per_region: 0 }));
  }
}

export default {
  async fetch(req: Request): Promise<Response> {
    const url = new URL(req.url);
    if (req.method === "GET" && url.pathname === "/calls") {
      return Response.json({ calls: calls.get(url.searchParams.get("key") ?? "") ?? [] });
    }
    if (req.method === "POST" && url.pathname === "/mode") {
      const { key, mode } = (await req.json()) as { key: string; mode: Mode };
      modes.set(key, mode);
      return Response.json({ ok: true });
    }
    if (req.method === "POST" && url.pathname === "/mode-after") {
      const { key, method, mode } = (await req.json()) as { key: string; method: string; mode: Mode };
      modesAfter.set(key, { method, mode });
      return Response.json({ ok: true });
    }
    if (req.method === "POST" && url.pathname === "/nodes") {
      const b = (await req.json()) as { key: string; nodes: unknown[] };
      nodes.set(b.key, b.nodes);
      return Response.json({ ok: true });
    }
    if (req.method === "POST" && url.pathname === "/no-total") {
      noTotal.add(((await req.json()) as { key: string }).key);
      return Response.json({ ok: true });
    }
    if (req.method === "POST" && url.pathname === "/pad") {
      const b = (await req.json()) as { key: string; visible: number; gone: number };
      showOf(b.key).pad = { visible: b.visible, gone: b.gone };
      return Response.json({ ok: true });
    }
    return new Response("not found", { status: 404 });
  },
};

// Test-only auxiliary Worker standing in for corevideo-connect (vitest.config.ts transpiles it and
// runs it as the Worker named "corevideo-connect", so the CONNECT binding in wrangler.jsonc
// resolves to its ConnectAdmin entrypoint). It records every call and answers like Connect would
// for an enabled show, without any rules of its own: the platform's checks are what the tests prove.
//
// Its default fetch is the test control (bound to the tests as CONNECT_FAKE, never to the Worker
// under test):
//   GET  /calls?key=<show id | caller person id>   -> {calls:[{method, args}]}
//   POST /mode {key, mode}                           mode: "ok" | "throw" | "slow" | {status, error}
//   POST /nodes {key, nodes}                         the nodes listNodes answers for that caller
// Calls are keyed by the platform show id (org methods) or the caller's person id (server methods),
// so test files running at the same time never see each other's calls. It logs nothing.

import { WorkerEntrypoint } from "cloudflare:workers";
import type { AdminShow, Caller, CrewMember, PlatformShow } from "../src/connect/adminApi";

type Mode = "ok" | "throw" | "slow" | { status: number; error: string };
type Call = { method: string; args: unknown[] };

const calls = new Map<string, Call[]>();
const modes = new Map<string, Mode>();
/** Nodes listNodes answers for a caller (POST /nodes {key, nodes}); none by default. */
const nodes = new Map<string, unknown[]>();

/**
 * The guest code in every link URL this fake makes (Connect puts it in the fragment).
 * test/connect.test.ts FAKE_LINK_CODE holds the same value and looks for it in logs and audit. Not
 * exported: a Worker module may export only handlers and entrypoints.
 */
const FAKE_LINK_CODE = "FAKECODEnotsecret0123456789abcdef";

function record(key: string, method: string, args: unknown[]): void {
  const list = calls.get(key) ?? [];
  list.push({ method, args: structuredClone(args) });
  calls.set(key, list);
}

function view(show: PlatformShow, crew: CrewMember[]): AdminShow {
  return {
    enabled: true,
    version: 1,
    settings: { region: "us-east-1", guest_slots: 5, starts_at: null, ends_at: null, ifb_duck_db: -12 },
    channels: [{ id: 1, name: "Production", color: "#3366ff" }],
    roles: [],
    members: crew.map((c, i) => {
      const member = `mb_${"abcdefghijklmnop".slice(0, 15)}${"abcdefghijklmnopqrstuvwxyz"[i % 26]}`;
      return {
        member,
        role: null,
        overrides: { assigns: [], feeds: [], ifbs: [], controller: null, all_talk: null },
        tally_pin: null,
        kind: "person" as const,
        person: c.person_id,
        name: c.name,
        effective: { id: member, kind: "person" as const, person: c.person_id, name: c.name, assigns: [], role: null, feeds: [], ifb_talk: [], controller: false, all_talk: false, tally_pin: null },
      };
    }),
    feeds: [],
    ifbs: [],
    links: [],
    live: { state: "idle", sessions: 0 },
  };
}

async function answer<T>(key: string, method: string, args: unknown[], value: () => T): Promise<unknown> {
  record(key, method, args);
  const mode = modes.get(key) ?? "ok";
  if (mode === "throw") throw new Error("fake connect down");
  if (mode === "slow") await new Promise((r) => setTimeout(r, 4500));
  if (typeof mode === "object") return { ok: false, status: mode.status, error: mode.error };
  return { ok: true, value: value() };
}

export class ConnectAdmin extends WorkerEntrypoint {
  getShow(c: Caller, show: PlatformShow, crew: CrewMember[]) {
    return answer(show.id, "getShow", [c, show, crew], () => view(show, crew));
  }
  enableShow(c: Caller, show: PlatformShow, crew: CrewMember[], s: unknown) {
    return answer(show.id, "enableShow", [c, show, crew, s], () => view(show, crew));
  }
  putSettings(c: Caller, show: PlatformShow, crew: CrewMember[], s: unknown) {
    return answer(show.id, "putSettings", [c, show, crew, s], () => view(show, crew));
  }
  putChannels(c: Caller, show: PlatformShow, crew: CrewMember[], x: unknown) {
    return answer(show.id, "putChannels", [c, show, crew, x], () => view(show, crew));
  }
  putRole(c: Caller, show: PlatformShow, crew: CrewMember[], x: unknown) {
    return answer(show.id, "putRole", [c, show, crew, x], () => view(show, crew));
  }
  putMember(c: Caller, show: PlatformShow, crew: CrewMember[], x: unknown) {
    return answer(show.id, "putMember", [c, show, crew, x], () => view(show, crew));
  }
  addGuest(c: Caller, show: PlatformShow, crew: CrewMember[], x: unknown) {
    return answer(show.id, "addGuest", [c, show, crew, x], () => view(show, crew));
  }
  removeGuest(c: Caller, show: PlatformShow, crew: CrewMember[], x: unknown) {
    return answer(show.id, "removeGuest", [c, show, crew, x], () => view(show, crew));
  }
  putFeeds(c: Caller, show: PlatformShow, crew: CrewMember[], x: unknown) {
    return answer(show.id, "putFeeds", [c, show, crew, x], () => view(show, crew));
  }
  putIfbs(c: Caller, show: PlatformShow, crew: CrewMember[], x: unknown) {
    return answer(show.id, "putIfbs", [c, show, crew, x], () => view(show, crew));
  }
  createLink(c: Caller, show: PlatformShow, crew: CrewMember[], x: unknown) {
    return answer(show.id, "createLink", [c, show, crew, x], () => ({ id: "gl_abcdefghijklmnop", url: `https://connect.test/j#${FAKE_LINK_CODE}` }));
  }
  revokeLink(c: Caller, show: PlatformShow, crew: CrewMember[], x: unknown) {
    return answer(show.id, "revokeLink", [c, show, crew, x], () => view(show, crew));
  }
  startShow(c: Caller, show: PlatformShow, crew: CrewMember[]) {
    return answer(show.id, "startShow", [c, show, crew], () => ({ ...view(show, crew), live: { state: "starting", sessions: 0 } }));
  }
  syncCrew(c: Caller, show: PlatformShow, crew: CrewMember[]) {
    return answer(show.id, "syncCrew", [c, show, crew], () => null);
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
    if (req.method === "POST" && url.pathname === "/nodes") {
      const b = (await req.json()) as { key: string; nodes: unknown[] };
      nodes.set(b.key, b.nodes);
      return Response.json({ ok: true });
    }
    return new Response("not found", { status: 404 });
  },
};

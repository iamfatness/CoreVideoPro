// The pure parts of the Connect Servers page (servers.js): values as the page shows them, which
// actions a node offers, and what a refusal says. No DOM here; test/pages.test.ts imports it.

export const DASH = "—";

/** Slots: used / place limit (70% of capacity) / cap. */
export function slotsText(s) {
  return `${s.used} / ${s.place_limit} / ${s.cap}`;
}

export function costText(usd) {
  return usd === null || usd === undefined || !Number.isFinite(usd) ? DASH : `$${usd.toFixed(2)}`;
}

export function hoursText(h) {
  return `${(Math.round(h * 10) / 10).toFixed(1)} h`;
}

/** Nodes report every 10 s; three missed reports (30 s) is stale. */
export const STALE_REPORT_S = 30;

export function healthView(h) {
  const age = h.last_report_age_s;
  return {
    age: age === null || age === undefined ? DASH : `${Math.round(age)} s`,
    overruns: h.overruns_per_min === null || h.overruns_per_min === undefined ? DASH : `${Math.round(h.overruns_per_min * 10) / 10}/min`,
    cpu: h.cpu === null || h.cpu === undefined ? DASH : `${Math.round(h.cpu * 100)}%`,
    stale: age !== null && age !== undefined && age > STALE_REPORT_S,
  };
}

/** Sessions on a node: its placed shows' plus any it reported for shows not placed there. */
export function nodeSessions(n) {
  return n.shows.reduce((a, s) => a + s.sessions, 0) + n.unplaced_sessions.reduce((a, s) => a + s.sessions, 0);
}

export const NODE_STATE = {
  launching: ["Launching", "wait"],
  starting: ["Starting", "wait"],
  running: ["Running", "live"],
  draining: ["Draining", "wait"],
  stopping: ["Stopping", "wait"],
  stopped: ["Stopped", "off"],
  unhealthy: ["Unhealthy", "warn"],
  terminated: ["Terminated", "off"],
};

const RUNS = new Set(["launching", "starting", "running", "draining", "unhealthy"]);

const plural = (n, one, many) => `${n} ${n === 1 ? one : many}`;

/**
 * The actions a node offers, in order. Connect refuses Stop while the node has sessions or live
 * shows, so then Stop is disabled and carries the count as its value.
 */
export function nodeActions(n) {
  if (n.state === "terminated") return [];
  const out = [];
  if (n.state === "stopped") out.push({ id: "start", label: "Start" });
  if (RUNS.has(n.state)) {
    const sessions = nodeSessions(n);
    const value = sessions ? plural(sessions, "session", "sessions") : n.shows.length ? plural(n.shows.length, "live show", "live shows") : null;
    out.push({ id: "stop", label: "Stop", disabled: value !== null, value });
  }
  out.push(n.keep_on ? { id: "keep_off", label: "Keep on", pressed: true } : { id: "keep_on", label: "Keep on", pressed: false });
  if (n.state === "stopped" || n.state === "unhealthy" || n.state === "stopping") out.push({ id: "forget", label: "Forget" });
  return out;
}

/** What a refused node action says (R65's 409 / 503 codes), as a status value. */
export function actionRefusal(action, code, n) {
  switch (code) {
    case "has_sessions":
      return `Refused: ${plural(nodeSessions(n), "session", "sessions")}`;
    case "live_shows":
      return `Refused: ${plural(n.shows.length, "live show", "live shows")}`;
    case "max_nodes":
      return "Refused: at max nodes";
    case "not_stopped":
      return "Refused: not stopped";
    case "in_service":
      return "Refused: in service";
    case "no_instance":
      return "Refused: no instance";
    case "busy":
      return "Busy. Try again.";
    case "not_found":
      return "Node gone. Reload.";
    case "connect-unavailable":
      return "Intercom service unreachable. Try again.";
  }
  return "Refused";
}

/** The one-line confirmation before a node action that needs one, or null. */
export function actionConfirm(action, n) {
  if (action === "stop") return `${n.name} stops.`;
  if (action === "forget") return `${n.name} is forgotten and its instance terminated.`;
  return null;
}

export const FLEET_FIELDS = [
  { key: "max_nodes", label: "Max nodes", min: 0, max: 100 },
  { key: "capacity", label: "Capacity per node", min: 1, max: 10000 },
  { key: "spare_per_region", label: "Spare per region", min: 0, max: 10 },
];

export function fmtUnix(sec) {
  if (sec === null || sec === undefined) return "";
  try {
    return new Intl.DateTimeFormat(undefined, { dateStyle: "medium", timeStyle: "short" }).format(new Date(sec * 1000));
  } catch {
    return new Date(sec * 1000).toISOString().slice(0, 16).replace("T", " ");
  }
}

/** Node flags and alert kinds as labels (Connect's codes never shown raw). */
const FLAGS = { missed_reports: "Missed reports", forgotten: "Forgotten", unhealthy: "Unhealthy", at_capacity: "At capacity", cloud_error: "Cloud error", node_unreachable: "Unreachable" };
export function flagLabel(code) {
  return FLAGS[code] || "Flagged";
}
const ALERTS = { at_capacity: "At capacity", max_nodes: "At max nodes", unhealthy: "Unhealthy", missed_reports: "Missed reports", cloud_error: "Cloud error", launch_failed: "Launch failed", quota: "Instance quota" };
export function alertLabel(kind) {
  return ALERTS[kind] || "Alert";
}

/** A show on a node, named from R64's `shows` map (platform name and organisation). */
export function showLabel(id, names) {
  const n = names && names[id];
  return n ? { name: n.name, org: n.org } : { name: id, org: null };
}

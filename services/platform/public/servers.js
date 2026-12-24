// /platform/servers: the CoreVideo Connect Servers page (platform admins). R64 lists the fleet,
// R65 runs a node action (Start, Stop, Keep on / off, Forget), R66 saves the fleet settings. A
// refused action (Stop while the node has sessions) stays on the node's row as a status value.
// Every value is set with textContent.
import { announce, api, busy, commonError, confirmIn as sharedConfirm, el, flash, notice } from "/console.js";
import { connectError } from "/connect-show-model.js";
import { actionConfirm, actionRefusal, alertLabel, flagLabel, showLabel, costText, FLEET_FIELDS, fmtUnix, healthView, hoursText, NODE_STATE, nodeActions, nodeSessions, slotsText } from "/servers-model.js";

const $ = (id) => document.getElementById(id);
const errorText = (code, status) => connectError(code, status, commonError);
const confirmIn = (panel, o) => sharedConfirm(panel, { errorText, ...o });

let view = null;
/** Platform show names and organisations by show id (R64 `shows`). */
let showNames = {};
/** Refusals by node id, kept across a reload of the list so the answer stays readable. */
const refused = new Map();

function pill(text, tone) {
  return el("span", { class: `pill pill-${tone}`, text });
}

// ---- sections ----

const sections = [...document.querySelectorAll("section.sec")];
const links = [...document.querySelectorAll(".secnav a")];
function go(id, focus) {
  const target = sections.find((s) => s.id === id) ? id : sections[0].id;
  for (const s of sections) s.hidden = s.id !== target;
  for (const a of links) {
    if (a.getAttribute("href") === `#${target}`) a.setAttribute("aria-current", "page");
    else a.removeAttribute("aria-current");
  }
  if (focus) setTimeout(() => $(`${target}-title`)?.focus(), 0);
}
window.addEventListener("hashchange", () => go(location.hash.slice(1), true));

// ---- load ----

async function load() {
  const r = await api("/api/platform/connect/servers");
  if (!r.ok) {
    const again = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Try again");
    again.addEventListener("click", () => busy(again, load));
    $("nodes-body").replaceChildren(notice("error", errorText(r.data.error, r.status), el("p", {}, again)));
    return;
  }
  view = r.data.servers;
  showNames = r.data.shows || {};
  render();
}

function render() {
  const s = view.settings;
  const atCap = view.nodes_counted >= s.max_nodes;
  $("fleet-line").replaceChildren(
    el("span", { class: "mono", text: `Nodes ${view.nodes_counted} / ${s.max_nodes}` }),
    atCap ? " " : "",
    atCap ? pill("At max nodes", "warn") : "",
  );
  const alertCount = $("alerts-count");
  alertCount.hidden = !view.alerts.length;
  alertCount.textContent = String(view.alerts.length);
  renderNodes();
  renderFleet();
  renderAlerts();
}

// ---- Nodes ----

function renderNodes() {
  const body = $("nodes-body");
  const refresh = el("button", { class: "btn btn-quiet btn-small", type: "button" }, "Refresh");
  refresh.addEventListener("click", () => busy(refresh, load));
  const bar = el("div", { class: "toolbar" }, refresh);
  if (!view.nodes.length) {
    body.replaceChildren(bar, el("p", { class: "muted", text: "No nodes." }));
    return;
  }
  body.replaceChildren(bar, el("ul", { class: "recs nodes", "aria-label": "Connect nodes" }, ...view.nodes.map(nodeRow)));
}

function showLine(id, value, stale) {
  const s = showLabel(id, showNames);
  return el("li", { class: stale ? "is-stale" : "" }, el("span", { class: "node-show-name", text: s.name }), s.org ? el("span", { class: "muted", text: s.org }) : null, el("span", { class: "mono", text: value }));
}

function stat(label, value, cls) {
  return el("div", { class: cls === "wide" ? "stat-wide" : null }, el("dt", { text: label }), el("dd", { class: `mono${cls ? ` ${cls}` : ""}`, text: value }));
}

function nodeRow(n) {
  const [stateText, tone] = NODE_STATE[n.state] || ["Unknown", "off"];
  const h = healthView(n.health);
  const sessions = nodeSessions(n);
  const panel = el("div", { class: "rec-panel" });
  const status = el("p", { class: "node-status", role: "status" });
  if (refused.has(n.id)) status.append(pill(refused.get(n.id), "warn"));
  const actions = el("div", { class: "rec-actions" });
  for (const a of nodeActions(n)) {
    const b = el("button", { class: "btn btn-quiet btn-small", type: "button", disabled: !!a.disabled }, a.label, el("span", { class: "sr-only", text: ` ${n.name}` }));
    if (a.pressed !== undefined) b.setAttribute("aria-pressed", a.pressed ? "true" : "false");
    b.addEventListener("click", () => act(n, a.id, b, panel));
    if (a.value) {
      const v = el("span", { class: "action-value mono", id: `${a.id}-${n.id}-why`, text: a.value });
      b.setAttribute("aria-describedby", v.id);
      actions.append(el("span", { class: "action-with-value" }, b, v));
    } else actions.append(b);
  }
  const stats = el(
    "dl",
    { class: "node-stats" },
    stat("Sessions", String(sessions)),
    stat("Slots used / limit / cap", slotsText(n.slots), "wide"),
    stat("Report", h.age, h.stale ? "is-stale" : ""),
    stat("Overruns", h.overruns),
    stat("CPU", h.cpu),
    stat("Hours", hoursText(n.hours_month)),
    stat("Cost", costText(n.cost_month_usd)),
  );
  const shows = n.shows.length || n.unplaced_sessions.length
    ? el(
        "ul",
        { class: "node-shows", "aria-label": `Shows on ${n.name}` },
        ...n.shows.map((x) => showLine(x.show, `${x.sessions} / ${x.reserved}`, false)),
        ...n.unplaced_sessions.map((x) => showLine(x.show, `${x.sessions} unplaced`, true)),
      )
    : null;
  const main = el(
    "div",
    { class: "rec-main" },
    el("p", { class: "rec-title" }, el("span", { text: n.name }), pill(stateText, tone), n.flag ? pill(flagLabel(n.flag), "warn") : null),
    el("p", { class: "rec-meta" }, el("span", { class: "mono", text: n.region }), n.instance_id ? el("span", { class: "mono", text: n.instance_id }) : null, el("span", { text: `Since ${fmtUnix(n.state_since)}` })),
    stats,
    shows,
    status,
  );
  return el("li", { class: "rec rec-node" }, main, actions, panel);
}

function act(n, action, button, panel) {
  const run = () => api(`/api/platform/connect/servers/${encodeURIComponent(n.id)}/${action}`, {});
  const after = async (r) => {
    if (r.ok) refused.delete(n.id);
    else refused.set(n.id, actionRefusal(action, r.data.error, n));
    await load();
    if (!r.ok) announce("warn", `${n.name}: ${actionRefusal(action, r.data.error, n)}`);
  };
  const text = actionConfirm(action, n);
  if (!text) {
    busy(button, async () => after(await run()));
    return;
  }
  // The shared confirm shows a failure in place; a refusal (409) is a state of the node, so it
  // closes the confirm and lands on the row instead.
  confirmIn(panel, {
    text,
    label: button.firstChild.textContent,
    back: button,
    run: async () => {
      const r = await run();
      if (!r.ok && r.status === 409) {
        await after(r);
        return { ok: true, data: {} };
      }
      return r;
    },
    done: async (r) => {
      if (r.data && r.data.node) await after(r);
    },
  });
}

// ---- Fleet settings (R66) ----

function renderFleet() {
  const body = $("fleet-body");
  const s = view.settings;
  const inputs = new Map();
  const fields = FLEET_FIELDS.map((f) => {
    const i = el("input", { class: "input", id: `fleet-${f.key}`, type: "number", inputmode: "numeric", min: String(f.min), max: String(f.max) });
    i.value = s[f.key] === null ? "" : String(s[f.key]);
    inputs.set(f.key, i);
    return el("div", { class: "field" }, el("label", { for: i.id, text: f.label }), i);
  });
  const facts = el(
    "dl",
    { class: "facts" },
    el("dt", { text: "Nodes" }),
    el("dd", { class: "mono", text: `${view.nodes_counted} / ${s.max_nodes}` }),
  );
  const msg = el("div", { class: "flash" });
  const save = el("button", { class: "btn btn-primary", type: "submit" }, "Save fleet settings");
  const form = el("form", { class: "stack", novalidate: true }, el("div", { class: "three" }, ...fields), msg, el("div", { class: "actions" }, save));
  form.addEventListener("submit", (ev) => {
    ev.preventDefault();
    const out = {};
    for (const f of FLEET_FIELDS) {
      const v = inputs.get(f.key).value.trim();
      if (v === "") continue;
      const nv = Number(v);
      if (nv !== s[f.key]) out[f.key] = nv;
    }
    if (!Object.keys(out).length) return flash(msg, "info", "Nothing changed.");
    busy(save, async () => {
      const r = await api("/api/platform/connect/settings", out);
      if (!r.ok) return flash(msg, "error", r.status === 400 ? "Check the values." : errorText(r.data.error, r.status));
      view.settings = r.data.settings;
      render();
      flash($("fleet-msg"), "ok", "Saved.");
    });
  });
  body.replaceChildren(facts, form);
}

// ---- Alerts ----

function renderAlerts() {
  const body = $("alerts-body");
  if (!view.alerts.length) {
    body.replaceChildren(el("p", { class: "muted", text: "No alerts." }));
    return;
  }
  body.replaceChildren(
    el(
      "ul",
      { class: "recs", "aria-label": "Alerts" },
      ...view.alerts.map((a) =>
        el(
          "li",
          { class: "rec" },
          el(
            "div",
            { class: "rec-main" },
            el("p", { class: "rec-title" }, pill(alertLabel(a.kind), "warn"), el("span", { class: "mono", text: a.region })),
            el("p", { class: "rec-note", text: a.detail }),
            el("p", { class: "rec-meta", text: fmtUnix(a.at) }),
          ),
        ),
      ),
    ),
  );
}

go(location.hash.slice(1), false);
load();

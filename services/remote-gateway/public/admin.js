// CVP Remote admin page (/admin). Talks to /admin/api/* with the session cookie; every POST
// carries the per-session CSRF token from <meta name="csrf-token">. All text is set with
// textContent (never innerHTML), so names and emails can never inject markup.

const csrf = document.querySelector('meta[name="csrf-token"]')?.content || '';
const root = document.getElementById('admin');
const me = root?.dataset.me || '';
const ROLES = { eic: 'EIC', td: 'TD', a1: 'A1', a2: 'A2', gfx: 'GFX', producer: 'Producer' };

const ERRORS = {
  'bad-email': 'That is not a valid email address.',
  'bad-role': 'Pick a role.',
  'bad-shows': 'Show list: use show ids separated by commas.',
  'bad-name': 'Enter a name (up to 64 characters).',
  'bad-show-id': 'Show id: 3 to 64 letters, digits, - or _.',
  'bad-show': 'Pick a show.',
  'bad-ttl': 'Pick an expiry of 90 days or less.',
  exists: 'That already exists.',
  'cannot-demote-self': 'You cannot remove your own admin rights.',
  'cannot-suspend-self': 'You cannot suspend yourself.',
  'cannot-remove-self': 'You cannot remove yourself.',
  'last-admin': 'This is the last active admin. Make someone else an admin first.',
  'eic-is-admin': 'An EIC is always an admin. Change the role first.',
  'already-provisioned-rotate-to-get-a-secret': 'That show was created with the admin token. It is listed now; use Rotate secret to get a secret for CoreVideo Pro.',
  'not-connected': 'That connection already left.',
  'not-found': 'Not found (someone may have changed it). Refreshing.',
  'rate-limited': 'Too many changes in a minute. Wait a moment and try again.',
  csrf: 'Your session changed. Reload the page.',
  'bad-origin': 'Request blocked (wrong origin). Reload the page.',
  'sign-in-required': 'You were signed out. Reload to sign in again.',
  forbidden: 'You are no longer an admin.',
};

// ---------- tiny DOM helper ----------
function h(tag, props = {}, ...kids) {
  const el = document.createElement(tag);
  for (const [k, v] of Object.entries(props)) {
    if (v === undefined || v === null || v === false) continue;
    if (k === 'class') el.className = v;
    else if (k === 'text') el.textContent = v;
    else if (k.startsWith('on')) el.addEventListener(k.slice(2), v);
    else if (k === 'value') el.value = v;
    else el.setAttribute(k, v === true ? '' : String(v));
  }
  for (const kid of kids.flat()) if (kid !== null && kid !== undefined && kid !== false) el.append(kid instanceof Node ? kid : String(kid));
  return el;
}

function notify(text, kind = 'info') {
  const box = document.getElementById('notes');
  const t = h('div', { class: `toast ${kind === 'err' ? 'err' : ''}`, role: kind === 'err' ? 'alert' : 'status' }, text);
  box.append(t);
  setTimeout(() => t.remove(), kind === 'err' ? 7000 : 3500);
}

async function api(method, path, body) {
  const headers = {};
  if (method === 'POST') {
    headers['x-csrf-token'] = csrf;
    if (body !== undefined) headers['content-type'] = 'application/json';
  }
  const res = await fetch(`/admin/api/${path}`, {
    method,
    headers,
    credentials: 'same-origin',
    body: body === undefined ? undefined : JSON.stringify(body),
  });
  let data = null;
  try { data = await res.json(); } catch { /* empty */ }
  if (!res.ok) {
    const code = data?.error || `http-${res.status}`;
    const err = new Error(ERRORS[code] || `Request failed (${code}).`);
    err.code = code;
    throw err;
  }
  return data;
}

/** Runs an admin action with the button disabled; reports errors. Returns the result or null. */
async function act(button, fn, okText) {
  if (button) button.disabled = true;
  try {
    const r = await fn();
    if (okText) notify(okText);
    return r;
  } catch (e) {
    notify(e.message, 'err');
    if (e.code === 'not-found') refresh();
    return null;
  } finally {
    if (button) button.disabled = false;
  }
}

const when = (ms) => (ms ? new Date(ms).toLocaleString(undefined, { dateStyle: 'medium', timeStyle: 'short' }) : '—');
function ago(ms) {
  if (!ms) return 'never';
  const s = Math.round((Date.now() - ms) / 1000);
  if (s < 60) return 'just now';
  if (s < 3600) return `${Math.round(s / 60)} min ago`;
  if (s < 86400) return `${Math.round(s / 3600)} h ago`;
  return when(ms);
}
const parseShows = (text) => {
  const list = text.split(/[,\s]+/).map((s) => s.trim()).filter(Boolean);
  return list.length ? list : null;
};
function roleSelect(value, onchange, label) {
  return h('select', { 'aria-label': label, onchange }, ...Object.entries(ROLES).map(([v, t]) => h('option', { value: v, selected: v === value }, t)));
}

async function copy(text, button) {
  try {
    await navigator.clipboard.writeText(text);
    if (button) { const old = button.textContent; button.textContent = 'Copied'; setTimeout(() => { button.textContent = old; }, 1500); }
  } catch {
    notify('Copy failed: select the text and copy it by hand.', 'err');
  }
}

/** A one-time secret / link box with a copy button. */
function showSecretBox(box, { title, value, lines }) {
  const input = h('input', { readonly: true, value, 'aria-label': title, onfocus: (e) => e.target.select() });
  const copyBtn = h('button', { class: 'b go', type: 'button', onclick: () => copy(value, copyBtn) }, 'Copy');
  box.replaceChildren(
    h('h2', {}, title),
    ...lines.map((l) => h('p', {}, l)),
    h('div', { class: 'copyline' }, input, copyBtn),
    h('button', { class: 'b', type: 'button', onclick: () => { box.hidden = true; box.replaceChildren(); } }, 'Done, hide it'),
  );
  box.hidden = false;
  box.scrollIntoView({ block: 'nearest', behavior: 'smooth' });
  input.focus();
}

// ---------- People ----------
async function loadPeople() {
  const { people } = await api('GET', 'people');
  const list = document.getElementById('people');
  list.replaceChildren(...(people.length ? people.map(personRow) : [h('p', { class: 'dim' }, 'Nobody yet.')]));
}

function personRow(p) {
  const self = p.id === me;
  const showsInput = h('input', { value: p.shows ? p.shows.join(', ') : '', placeholder: 'every show', 'aria-label': `Shows for ${p.email}` });
  const saveShows = h('button', { class: 'b', type: 'button', onclick: async () => {
    if (await act(saveShows, () => api('POST', `people/${p.id}`, { shows: parseShows(showsInput.value) }), 'Shows updated.')) loadPeople();
  } }, 'Save');
  const role = roleSelect(p.role, async (e) => {
    if (await act(null, () => api('POST', `people/${p.id}`, { role: e.target.value }), `${p.email} is now ${ROLES[e.target.value]}.`)) loadPeople();
    else e.target.value = p.role;
  }, `Role for ${p.email}`);

  const eic = p.role === 'eic';
  const adminBtn = h('button', { class: 'b', type: 'button', disabled: self || eic, title: self ? 'You cannot change your own admin rights' : eic ? 'An EIC is always an admin' : undefined, onclick: async () => {
    if (await act(adminBtn, () => api('POST', `people/${p.id}`, { admin: !p.admin }), p.admin ? 'Admin removed.' : 'Now an admin.')) loadPeople();
  } }, p.admin ? 'Remove admin' : 'Make admin');
  const suspendBtn = h('button', { class: `b ${p.status === 'active' ? 'danger' : ''}`, type: 'button', disabled: self, onclick: async () => {
    const suspend = p.status === 'active';
    if (suspend && !confirm(`Suspend ${p.email}? They are signed out and disconnected from every show now.`)) return;
    if (await act(suspendBtn, () => api('POST', `people/${p.id}`, { status: suspend ? 'suspended' : 'active' }), suspend ? 'Suspended and disconnected.' : 'Restored.')) loadPeople();
  } }, p.status === 'active' ? 'Suspend' : 'Restore');
  const removeBtn = h('button', { class: 'b danger', type: 'button', disabled: self, onclick: async () => {
    if (!confirm(`Remove ${p.email}? Their account is deleted and they are disconnected now.`)) return;
    if (await act(removeBtn, () => api('POST', `people/${p.id}/remove`), 'Removed.')) loadPeople();
  } }, 'Remove');

  return h('div', { class: `row person ${p.status === 'suspended' ? 'off' : ''}` },
    h('div', { class: 'main' },
      h('b', {}, p.name || p.email),
      h('span', { class: 'meta' }, p.name ? p.email : ''),
      h('span', { class: 'meta' },
        p.admin ? h('span', { class: 'tag admin' }, 'Admin') : null,
        p.status === 'suspended' ? h('span', { class: 'tag bad' }, 'Suspended') : null,
        self ? h('span', { class: 'tag ok' }, 'You') : null,
        p.bound ? `Last sign-in ${ago(p.lastSignInAt)}` : 'Has not signed in yet'),
    ),
    role,
    h('div', { class: 'shows-edit' }, showsInput, saveShows),
    h('div', { class: 'acts' }, adminBtn, suspendBtn, removeBtn),
  );
}

// An EIC is always an admin: the Admin box follows the role.
document.getElementById('addPerson')?.elements.namedItem('role')?.addEventListener('change', (e) => {
  const admin = e.target.form.elements.namedItem('admin');
  if (e.target.value === 'eic') admin.checked = true;
  admin.disabled = e.target.value === 'eic';
});

document.getElementById('addPerson')?.addEventListener('submit', async (e) => {
  e.preventDefault();
  const f = e.target;
  const btn = f.querySelector('button[type=submit]');
  const body = { email: f.elements.namedItem('email').value, role: f.elements.namedItem('role').value, shows: parseShows(f.elements.namedItem('shows').value), admin: f.elements.namedItem('admin').checked || f.elements.namedItem('role').value === 'eic' };
  if (await act(btn, () => api('POST', 'people', body), `${body.email} can now sign in as ${ROLES[body.role]}.`)) {
    f.reset();
    f.elements.namedItem('admin').disabled = false;
    loadPeople();
  }
});

// ---------- Shows ----------
let showsCache = [];
async function loadShows() {
  const { shows } = await api('GET', 'shows');
  showsCache = shows;
  const list = document.getElementById('shows');
  list.replaceChildren(...(shows.length ? shows.map(showCard) : [h('p', { class: 'dim' }, 'No shows yet. Create one above.')]));
  fillInviteShows();
}

function cvpUrl(id) {
  return `${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/show/${encodeURIComponent(id)}/cvp`;
}

function showCard(s) {
  const up = s.cvp === 'up';
  const rotate = h('button', { class: 'b', type: 'button', onclick: async () => {
    if (!confirm(`Rotate the CoreVideo Pro secret for ${s.name}? CVP disconnects now and stays offline until you paste the new secret into CoreVideo Pro.`)) return;
    const r = await act(rotate, () => api('POST', `shows/${encodeURIComponent(s.id)}/rotate`));
    if (r) {
      secretBox(s.id, r.showSecret, true);
      loadShows();
    }
  } }, 'Rotate secret');

  const conns = s.clients?.length
    ? s.clients.map((c) => {
        const kick = h('button', { class: 'b danger', type: 'button', onclick: async () => {
          if (!confirm(`Disconnect ${c.name} (${ROLES[c.role] || c.role})? A signed-in person can reconnect; suspend them to keep them out.`)) return;
          if (await act(kick, () => api('POST', `shows/${encodeURIComponent(s.id)}/kick`, { connId: c.connId }), 'Disconnected.')) loadShows();
        } }, 'Kick');
        return h('div', { class: 'conn' },
          h('span', { class: 'tag' }, ROLES[c.role] || c.role),
          h('b', {}, c.name),
          h('span', { class: 'meta dim' }, c.via === 'invite' ? 'invite' : 'signed in'),
          h('span', { class: 'sp' }),
          h('span', { class: 'meta dim' }, ago(c.connectedAt)),
          kick);
      })
    : [h('p', { class: 'dim' }, 'Nobody connected.')];

  return h('div', { class: 'card show-card' },
    h('div', { class: 'show-head' },
      h('div', {}, h('b', { class: 'show-name' }, s.name), h('span', { class: 'mono dim' }, s.id)),
      h('div', { class: 'acts' },
        h('span', { class: `pill link-state ${up ? 'up' : 'down'}` }, h('span', { class: 'dot' }), up ? 'CVP connected' : s.provisioned ? 'CVP offline' : 'No secret yet'),
        rotate)),
    h('div', { class: 'cvp-url' }, 'CVP connects to ', h('span', {}, cvpUrl(s.id))),
    h('div', { class: 'conns' }, h('span', { class: 'h' }, `Connected now · ${s.clients?.length || 0}`), ...conns),
  );
}

function secretBox(id, secret, rotated) {
  showSecretBox(document.getElementById('secretBox'), {
    title: rotated ? `New secret for ${id}` : `Show ${id} created`,
    value: secret,
    lines: [
      'Store this secret in CoreVideo Pro now (Remote settings for this show). It is shown only this once; if you lose it, rotate it.',
      `CoreVideo Pro connects to ${cvpUrl(id)}.`,
    ],
  });
}

document.getElementById('addShow')?.addEventListener('submit', async (e) => {
  e.preventDefault();
  const f = e.target;
  const btn = f.querySelector('button[type=submit]');
  const r = await act(btn, () => api('POST', 'shows', { id: f.elements.namedItem('id').value.trim(), name: f.elements.namedItem('name').value.trim() }));
  if (r) {
    f.reset();
    secretBox(r.showId, r.showSecret, false);
    loadShows();
  }
});

// ---------- Invites ----------
function fillInviteShows() {
  const sel = document.getElementById('inviteShow');
  if (!sel) return;
  const keep = sel.value;
  sel.replaceChildren(...(showsCache.length
    ? showsCache.map((s) => h('option', { value: s.id, selected: s.id === keep }, `${s.name} (${s.id})`))
    : [h('option', { value: '' }, 'Create a show first')]));
}

async function loadInvites() {
  if (!showsCache.length) await loadShows().catch(() => {});
  const { invites } = await api('GET', 'invites');
  const list = document.getElementById('invites');
  list.replaceChildren(...(invites.length ? invites.map(inviteRow) : [h('p', { class: 'dim' }, 'No invites yet.')]));
}

function inviteRow(i) {
  const now = Date.now();
  const state = i.revokedAt ? 'Revoked' : i.expiresAt <= now ? 'Expired' : 'Active';
  const revoke = h('button', { class: 'b danger', type: 'button', onclick: async () => {
    if (!confirm(`Revoke ${i.name}'s invite? Anyone using it is disconnected now.`)) return;
    if (await act(revoke, () => api('POST', `invites/${i.id}/revoke`), 'Invite revoked.')) loadInvites();
  } }, 'Revoke');
  // An invite locks to the first device that opens it; Release frees it for the next device (not a revoke).
  const release = h('button', { class: 'b', type: 'button', onclick: async () => {
    if (!confirm(`Release ${i.name}'s invite from its device? That device is disconnected now.`)) return;
    if (await act(release, () => api('POST', `invites/${i.id}/release`), 'Invite released.')) loadInvites();
  } }, 'Release');
  const active = state === 'Active';
  return h('div', { class: `row invite ${active ? '' : 'off'}` },
    h('div', { class: 'main' }, h('b', {}, i.name), h('span', { class: 'meta' }, h('span', { class: 'tag' }, ROLES[i.role] || i.role), i.showId)),
    h('div', { class: 'meta' },
      h('span', { class: `tag ${active ? 'ok' : 'bad'}` }, state),
      active ? `expires ${when(i.expiresAt)} · ${i.claimed ? `claimed ${when(i.claimedAt)}` : 'unclaimed'} · ${i.connected} connected` : ''),
    h('div', { class: 'acts' }, active && i.claimed ? release : null, active ? revoke : null),
  );
}

document.getElementById('addInvite')?.addEventListener('submit', async (e) => {
  e.preventDefault();
  const f = e.target;
  const btn = f.querySelector('button[type=submit]');
  const body = { showId: f.elements.namedItem('showId').value, role: f.elements.namedItem('role').value, name: f.elements.namedItem('name').value, ttlHours: Number(f.elements.namedItem('ttlHours').value) };
  const r = await act(btn, () => api('POST', 'invites', body));
  if (r) {
    f.elements.namedItem('name').value = '';
    showSecretBox(document.getElementById('inviteBox'), {
      title: `Invite link for ${r.invite.name}`,
      value: r.url,
      lines: [`Send this link to ${r.invite.name} privately. It opens the show as ${ROLES[r.invite.role]} until ${when(r.invite.expiresAt)}, and is shown only now.`],
    });
    loadInvites();
  }
});

// ---------- Audit ----------
let auditBefore = null;
async function loadAudit(more = false) {
  const q = new URLSearchParams({ limit: '50' });
  if (more && auditBefore) q.set('before', String(auditBefore));
  const { entries, nextBefore } = await api('GET', `audit?${q}`);
  auditBefore = nextBefore;
  const list = document.getElementById('audit');
  const rows = entries.map((a) => h('div', { class: 'row audit' },
    h('span', { class: 'mono dim' }, when(a.at)),
    h('span', {}, h('span', { class: `tag ${a.outcome === 'ok' ? '' : 'bad'}` }, a.outcome === 'ok' ? 'ok' : a.outcome), a.kind),
    h('span', { class: 'meta' }, a.actor || '—', a.role ? ` · ${ROLES[a.role] || a.role}` : ''),
    h('span', { class: 'meta' }, [a.showId, a.target, a.detail].filter(Boolean).join(' · ') || '—'),
  ));
  if (more) list.append(...rows);
  else list.replaceChildren(...(rows.length ? rows : [h('p', { class: 'dim' }, 'Nothing logged yet.')]));
  document.getElementById('auditMore').hidden = !nextBefore;
}
document.getElementById('auditMore')?.addEventListener('click', (e) => act(e.target, () => loadAudit(true)));

// ---------- tabs ----------
// A Map, not an object: a crafted tab name (e.g. "constructor" from the URL hash) can never
// reach a prototype method. CodeQL js/unvalidated-dynamic-method-call.
const LOADERS = new Map([
  ['people', loadPeople],
  ['shows', loadShows],
  ['invites', loadInvites],
  ['audit', () => loadAudit(false)],
]);
let current = null;
let timer = null;

function refresh() {
  const load = current === null ? undefined : LOADERS.get(current);
  if (typeof load !== 'function') return;
  load().catch((e) => notify(e.message, 'err'));
}

function show(tab) {
  if (!LOADERS.has(tab)) tab = 'people';
  current = tab;
  for (const name of LOADERS.keys()) {
    document.getElementById(`tab-${name}`).hidden = name !== tab;
    const link = document.querySelector(`.tabs a[data-tab="${name}"]`);
    if (name === tab) link.setAttribute('aria-current', 'page'); else link.removeAttribute('aria-current');
  }
  refresh();
  clearInterval(timer);
  // Shows: CVP link and connections change on their own; keep them current while visible.
  if (tab === 'shows') timer = setInterval(() => { if (!document.hidden && !document.activeElement?.closest('form')) refresh(); }, 5000);
}

window.addEventListener('hashchange', () => show(location.hash.slice(1)));
show(location.hash.slice(1) || 'people');

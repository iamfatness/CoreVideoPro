-- Leases: seats in use (docs/reference/platform-api.md C2, R27-R29, R41-R43; spec 8.1-8.6). Times are
-- epoch milliseconds (the signed lease carries the same instants in seconds).
--
-- One row per machine: its `licensed` lease, the only kind that holds a seat. A `trial` lease (no
-- free seat, spec 8.6) is signed without a row and never changes one. Seats in use for (org,
-- product) = rows with released_at IS NULL AND expires_at > now; an expired row frees its seat
-- without any call. Every take or renewal is one conditional upsert (src/leases/leases.ts) that
-- writes only while the OTHER live rows of the org and product are fewer than its seats, so two
-- machines racing for the last seat cannot both get it.
--
-- machine_id has no foreign key to machines: approval takes the seat before the machine row exists
-- (src/machines/device.ts approve), and a lost approval race releases that row again. `refused_at`
-- marks a licensed machine that has since been refused a licensed renewal (it renews as a trial);
-- it only stops the `lease.refused` audit repeating on every renewal, and never shortens the row.
-- `take_lid` is the lid of the write that started the current holding: a new take (no row, or a
-- released or expired one) sets it to the new lid, a renewal of a live row keeps it. `lease.take`
-- is audited only when it equals the lid just written, so racing renewals audit one take.
-- A tenant table (src/lib/db.ts).
CREATE TABLE leases (
  machine_id   TEXT PRIMARY KEY NOT NULL,
  lid          TEXT NOT NULL,
  org_id       TEXT NOT NULL REFERENCES orgs (id),
  product      TEXT NOT NULL CHECK (product IN ('pro', 'edge', 'volt-server')),
  kind         TEXT NOT NULL CHECK (kind IN ('venue', 'cloud')),
  issued_at    INTEGER NOT NULL,
  renew_after  INTEGER NOT NULL,
  expires_at   INTEGER NOT NULL,
  released_at  INTEGER,
  refused_at   INTEGER,
  take_lid     TEXT NOT NULL
);
CREATE INDEX leases_seats ON leases (org_id, product, expires_at);

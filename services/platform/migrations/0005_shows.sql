-- Shows (docs/reference/platform-api.md R24-R26). Times are epoch milliseconds.
--
-- A show belongs to one organisation and is read and written only with the org_id of the caller's
-- session (a tenant table, src/lib/db.ts TENANT_TABLES). The slug names tally and remote URLs, so it
-- is unique across every organisation (spec 13, call 9), lower-case [a-z0-9-], 3-48 characters.
-- Who may open a show lives on the membership (its `shows` allow-list), never here (spec 13, call 2).
-- Shows are archived, never deleted, so an id on an allow-list never dangles.
CREATE TABLE shows (
  id            TEXT PRIMARY KEY NOT NULL,
  org_id        TEXT NOT NULL REFERENCES orgs (id),
  name          TEXT NOT NULL,
  slug          TEXT NOT NULL UNIQUE,
  mukana_event  TEXT,
  archived      INTEGER NOT NULL DEFAULT 0 CHECK (archived IN (0, 1)),
  created_at    INTEGER NOT NULL,
  created_by    TEXT
);
CREATE INDEX shows_org ON shows (org_id, created_at);

-- A re-slugged show's old slug, held for its organisation for 90 days so old tally and remote URLs
-- cannot land on another organisation's show. Another org taking a held slug gets 409 slug-taken;
-- the holding org may reuse it; a hold past held_until is ignored. Platform-level by design: it is
-- read by slug across organisations (that is its purpose) and holds no tenant data beyond the slug.
-- Archived shows keep their slug in `shows` and need no hold.
CREATE TABLE slug_holds (
  slug        TEXT PRIMARY KEY NOT NULL,
  org_id      TEXT NOT NULL REFERENCES orgs (id),
  held_until  INTEGER NOT NULL
);

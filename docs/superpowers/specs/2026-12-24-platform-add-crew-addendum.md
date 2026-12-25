# Platform addendum: Add crew to a show's Intercom (memberships, invites, Connect crew)

Addendum to `2026-12-19-corevideo-platform-design.md` sections 5 (onboarding: invites), 7 (people and
memberships) and open question 4 ("only Google-verified emails are matched"). Written 2026-12-24
with the Connect plan `CoreVideo-Connect docs/superpowers/plans/2026-12-24-connect-add-crew.md`,
which holds the tasks, tests and contract details. Reference: `docs/reference/platform-api.md` C7
(new R68) and C8 (crew list, crew sync).

## Owner decisions (2026-12-24)

- There is one place to assign someone to comms: **Add crew** on the show's Intercom → Crew tab. It
  takes an email and a crew role, and the org role defaults to member.
- An existing org member gets the show on their allow-list (unless they have every show) and the
  `connect` product. No invite is made.
- A new person gets an org invite preset with products including `connect`, shows = [this show]
  and the chosen crew role.
- Manage sends no email. The invite link is shown once to copy. The verified-email auto-accept at
  sign-in stays.
- Invited people appear in the Crew grid at once as "Invited" rows. Settings made on them carry over
  to the person when they accept. Revoking the invite removes the row. Invited rows cannot join.
- No explanatory UI copy. The two explanatory hints on Org → Invites are removed.
- **Answers, 2026-12-24:** (A) Add crew is one control: type an email (a new person gets an invite)
  or pick an existing org member from a searchable list (name and email), so Microsoft members are
  found. Picking a member takes the existing-member path. A typed email finds a member only through
  a verified email. (B) When an invite expires or is revoked, its prepared settings are kept.
  Re-inviting the same email for the same show restores them. (C) Invites for every show appear as
  Invited on every show's grid.

## Platform rules (calls)

1. **R68** `POST /api/org/shows/:id/connect/crew` (org-admin; acting allowed, audited `platform`). One control: a member picked from the searchable org list sends `person_id`.
   The target is a `person_id` from the org's people, or an email. An email selects an existing
   member only through a **verified** email (open question 4 applies here too). Otherwise it makes an
   invite. The lookup is strictly org-scoped. A verified email of another org's member gives an
   ordinary invite in this org, with no difference in answer, timing or audit (no existence oracle).
   Another org's show is 404, acting included.
2. **Existing member:** one guarded membership update: `products` gains `connect`, `shows` gains the
   show (null stays null), and `crew_role` is set only when it was null. The R16 rules hold (owner-only
   for an owner target; no acting self-change). It is audited `membership.update` plus
   `connect.crew.add`.
3. **New person:** an open org invite for that email is extended in place (no new token), audited
   `invite.update`. Otherwise a new invite through R19's rules (only an owner invites an owner),
   audited `invite.create`. Both also get `connect.crew.add`. The token appears only in R68's answer.
   An email has at most one open org invite: R19 answers 409 `invite-open` when one exists.
4. **Capacity first:** R68 refuses (409 `crew_too_large`) before committing when the show already has
   Connect's 100 member rows. The count comes from `members_total` and includes gone rows, the same
   count Connect's reconcile uses.
5. **Crew list to Connect** (C8) now also carries one entry per open org invite whose products include
   `connect` and whose shows allow the show (`{invite_id, name: email or "Invite link", crew_role}`).
   Each person entry carries `from_invite`: the newest invite that person accepted in the org
   (`invites.used_by`). That link is the only key Connect uses to carry an invited row's settings
   over to the person. Names and emails are never matched for this. Connect keeps that invite id on
   the person's row afterwards as provenance. A stale or overlapping call that still lists the invite
   therefore keeps the person row and never drops or duplicates it.
6. **Sync after acceptance:** R11 and the verified-email accept at sign-in now sync the invite's
   shows. The caller is the invite's creator while they are still an active owner or admin, otherwise
   the org's oldest active owner. The sync is skipped (logged) only when there is no active owner.
   That Caller only authorises the call in Connect (C8); it is not an audit actor.
7. **Kept settings (answer B):** when an invite leaves the crew list (expired, revoked or lapsed), its
   Invited row leaves the grid and Connect keeps its settings, keyed by (show, lower-cased invite
   email). The crew list therefore carries each invite's email. A later open invite for the same show
   and email restores them onto a new Invited row. They reach a person only when that person accepts
   an invite (`from_invite`), never directly. They are kept until restored, the show is archived, or
   90 days pass. A restore is logged by Connect (never the email) and audited `connect.crew.restore`
   by R68.
   **Whoever accepts the link inherits the prepared settings** (accepted, 2026-12-24). The invite is
   already a bearer credential for the whole membership, and gating on email would break Microsoft
   accounts and copy-link. The row takes the accepter's name. When the accepter already has a member
   row on the show, their row wins and the invited row's settings are kept as above, live or not.
   Connect holds invite emails as personal data: they are never logged and are kept only as stated
   here.
8. **Never on air:** nothing here disconnects anyone. Invited rows are not in any node's config.

## Done when

The owner, on the test show, adds a new Google address. The Invited row appears, and role, channel,
IFB and talk settings are made on it. The person accepts the link and keeps exactly those settings,
then joins at connect.corevideo.io. Adding an existing member makes no invite. Revoking an invite
removes its row. The isolation suite covers R68.

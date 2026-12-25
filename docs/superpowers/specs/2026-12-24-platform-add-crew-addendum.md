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

## Platform rules (calls)

1. **R68** `POST /api/org/shows/:id/connect/crew` (org-admin; acting allowed, audited `platform`).
   The target is a `person_id` from the org's people, or an email. An email selects an existing
   member only through a **verified** email (open question 4 applies here too). Otherwise it makes an
   invite.
2. **Existing member:** one guarded membership update: `products` gains `connect`, `shows` gains the
   show (null stays null), and `crew_role` is set only when it was null. The R16 rules hold (owner-only
   for an owner target; no acting self-change). It is audited `membership.update` plus
   `connect.crew.add`.
3. **New person:** an open org invite for that email is extended in place (no new token), audited
   `invite.update`. Otherwise a new invite through R19's rules (only an owner invites an owner),
   audited `invite.create`. Both also get `connect.crew.add`. The token appears only in R68's answer.
4. **Capacity first:** R68 refuses (409 `crew_too_large`) before committing when the show already has
   Connect's 100 members.
5. **Crew list to Connect** (C8) now also carries one entry per open org invite whose products include
   `connect` and whose shows allow the show (`{invite_id, name: email or "Invite link", crew_role}`).
   Each person entry carries `from_invite`: the newest invite that person accepted in the org
   (`invites.used_by`). That link is the only key Connect uses to carry an invited row's settings
   over to the person. Names and emails are never matched for this.
6. **Sync after acceptance:** R11 and the verified-email accept at sign-in now sync the invite's
   shows, with the invite's creator as the caller while they are still an active owner or admin.
   Otherwise the sync is skipped (logged), and the next admin call reconciles.
7. **Never on air:** nothing here disconnects anyone. Invited rows are not in any node's config.

## Done when

The owner, on the test show, adds a new Google address. The Invited row appears, and role, channel,
IFB and talk settings are made on it. The person accepts the link and keeps exactly those settings,
then joins at connect.corevideo.io. Adding an existing member makes no invite. Revoking an invite
removes its row. The isolation suite covers R68.

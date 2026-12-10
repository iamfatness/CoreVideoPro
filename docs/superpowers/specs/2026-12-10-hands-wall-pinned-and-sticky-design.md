# Hands wall: pinned people, manual adds, sticky hands — design

Status: owner answers recorded 2026-12-10; awaiting approval of the whole design. Builds on the shipped raised-hands Tiles wall
(`2026-12-08-mukana-hands-tiles-design.md`, PR #1388).

## Intent

On Office Hours the hands wall shows the panelists answering the current audience question. Today it
loses them as the host works through them: CVP seats only hands in state Raised or Queued, so the moment
the host makes someone Active or Called, or Mukana deletes the hand, their tile leaves the wall. The owner
also wants the host and the question reader on the wall, and wants to be able to add specific people by
hand.

## What Mukana actually does (recorded live 2026-12-08/09 on `officehours`)

The recording covers 126 changes and 27 live-question changes, with up to 8 hands at once. These are the
hand transitions seen:

| From → to | Count | Meaning |
|---|---|---|
| none → q | 50 | panelist raises, host queues |
| q → a | 43 | their turn |
| a → c | 32 | answered (called) |
| c → q | 12 | re-queued for a follow-up |
| c → gone | 12 | host clears the hand |
| a → gone | 6 | cleared straight from active |
| q → c, c → a, a → q, none → a, none → c, q → gone | 4-6 each | host skips around |

Hands are kept per live question (`panel_hands/<event>/<questionKey>`). When the host puts up a new
question, the list starts empty. CVP already receives the live question id with every hands update
(`MukanaHands.QuestionId`).

On a normal show the audience asks (not on the panel) and panelists raise hands to **answer**. On the
2026-12-08 show the askers themselves were on the panel. The rules below work for both.

## Owner decisions (2026-12-08, live)

1. The wall holds **the host and the question reader (pinned)**, **people the operator adds by hand**,
   and **the people whose Mukana hand came up for the current live question**.
2. A Mukana person **stays** after Mukana moves them on (a, c) or deletes their hand, **until the live
   question changes** (option A).
3. **Program stays frozen at Take** (option 2), as today. The operator cuts away once answering starts.
   Only people leaving Zoom change a wall on Program.

## Goals

- **Preview wall:** pinned people, then manual adds, then the Mukana people for the current question.
- **A Mukana person joins** when their hand appears in any state (r, q, a or c) for the current question.
  Today only r and q count; this changes the ruling of 2026-12-08 for this wall, at the owner's request.
- **A Mukana person leaves** only when the live question id changes (including to none), or when the
  operator removes them.
- **Pinned people stay** across question changes and are saved with the show.
- **The host becomes seatable.** Today a Zoom host is always excluded from the hands wall
  (`StudioViewModel.MukanaHands.cs`, `Role == Host`). Pinning someone overrides that exclusion. Unpinned
  hosts stay excluded, as now.
- **Program behaviour unchanged:** frozen at Take, leavers drop after the 4 s hold, nobody is added.

## Non-goals

- Any change to Mukana or MukanaAPI. Any change to the question card.
- Auto-detecting "the reader" from Zoom roles.
- Automatic camera or audio changes.

## Anti-goals

- **Tiles jumping around on Preview.** New Mukana people append at the end; nobody already seated moves.
- **A stale wall carried into the next question.** A question change must clear the previous question's
  Mukana people, even when Mukana is briefly disconnected and reconnects with a new question.
- **Silently seating the wrong person.** Pinned people who aren't in the meeting are skipped and shown in
  the hands panel as "not in meeting", never replaced by someone else.

## Approaches considered

1. **Extend the existing wall state (`MukanaHandsWall`) with a per-scene "seen this question" list
   (chosen).** Membership becomes pinned + added + seen-for-current-question. The Program freeze,
   send-tracking and payload builder stay as they are.
2. **Make Mukana's own list sticky in the source** (`MukanaQuestionSource` keeps deleted hands). This
   leaks wall policy into the data layer and would change the hands table and the OHG view too. Rejected.
3. **A separate "panel" Tiles mode with its own picker.** Duplicates the hands wall; two places to set up
   the same scene. Rejected.

## Design (approach 1)

- **Saved with the show** (show file, per hands-mode scene):
  - `PinnedPeople`: an ordered list of `{ label: "Host" | "Reader" | free text, displayName }`.
  - People are matched each meeting by normalised display name (the matcher's existing `NormalizeName`),
    because Zoom participant ids change between meetings.
- **Session state** (per scene, not saved):
  - `Added`: source ids the operator added for this session. They stay until removed or the meeting ends.
  - `Seen`: the question id plus an ordered list of source ids whose hand appeared for that question.
  - `Removed`: source ids the operator removed for this question.
- **On each build:**
  - If `QuestionId` differs from `Seen.questionId`, reset `Seen` and `Removed` to the new id.
  - Append any newly matched hand (any status) that isn't in `Seen` and isn't in `Removed`.
  - **Data unknown** (disconnected): keep `Seen` as is, as today's "keep the last list" rule.
- **Members** = pinned (present) + added + seen. Exclusions (self, reserved) and `MaxTiles` apply after
  that, as today. Pinned and added people are exempt from the host exclusion.
- **Program:** the freeze takes the Preview list at Take exactly as now (`TilesHandsFreeze`, seeded from
  what was sent).
- **Operator controls,** in the existing Mukana hands panel (`StudioViewModel.MukanaHandsPanel`):
  - A **Pinned** section: pick a person from the Zoom participant list and label them Host, Reader or
    free text; reorder; unpin.
  - **Add to wall** on any Zoom participant row; **Remove from wall** on any seated person.
  - **Remove** on a Mukana person lasts for the current question. On an added person it removes them.
  - A per-row reason: "pinned", "added", "hand: queued/active/answered", "answered earlier this
    question", or "not in meeting".
- **Control API** for Companion/automation:
  - `tiles.hands.pin`, `tiles.hands.unpin`, `tiles.hands.add`, `tiles.hands.remove`.
  - `tiles.hands.state` lists the wall with reasons.
- **Logging:** one `launch.log` line per membership change (who, why), no question text.

## Testing

- **Pure tests** on `MukanaHandsWall` (extended `MukanaHandsWallTests`): replay the recorded transition
  sequences as fixtures.
  - q → a → c → gone stays seated.
  - A question change clears Mukana people and keeps pinned and added.
  - Re-queue (c → q) doesn't duplicate.
  - Remove holds for the question and clears on change.
  - Pinned but not in the meeting is skipped.
  - Pinned host is seated; unpinned host is excluded.
  - Disconnect keeps `Seen`; reconnect with a new id clears it.
  - Order is stable when people arrive.
- **Program tests:** the existing freeze tests still pass, plus "Mukana deletes a hand while on Program →
  tile stays".
- **Show file round-trip** of `PinnedPeople`, and an upgrade from a show without it.
- **App check** with the fake Zoom engine and a scripted MukanaAPI (or questions.iamfatness.us during a
  show).

## Owner answers (2026-12-10)

1. **Manual adds** stay for the whole show until the operator removes them.
2. **Order:** pinned (host, reader) first, then added, then Mukana answerers in the order their hands came
   up.
3. **Answerers:** everyone whose hand came up for the question stays, up to the wall's tile limit (16).

## Claude's calls (the owner can overrule)

- Pinned people are saved with the show and matched by display name each meeting.
- The hands panel hosts all the controls; there is no new page.
- New arrivals append (stable order).
- "Remove" on a Mukana person lasts for the current question only.

Settled after the builder check:

- **Question change** means the hands data is live and either the id changes to a different non-null id,
  or it stays null for at least 5 s. A brief null between questions, or a disconnect, never clears the
  wall.
- **Exclusions:** pinning or adding bypasses the Zoom-host exclusion and the Show Inputs "Exclude from speaker
  director" mark, which is how the owner marks the host (#1387; controller ruling 6, final review 2026-12-10).
  Only self (CVP's own Zoom user) and the scene's own exclusions still apply to pinned and added people. A seen
  (unpinned) Mukana person excluded from the speaker director stays off the wall, and the panel shows "Excluded
  from the speaker director". The scene's own exclusions show "Excluded in this scene".
- **Removing or editing while the wall is on Program** waits for the next Take, consistent with the freeze.
  The panel says "applies after the cut".
- **Identity across a Zoom rejoin:**
  - `Seen` is keyed by the Mukana panelist PIN and resolved to a tile on each build.
  - `Added` and pinned people are keyed by normalised display name.
  - A rejoiner keeps their seat once matched again.
- **Video off:** same as today. A seated person with no video drops from the tiles and returns when video
  returns, as long as they're still pinned, added or seen. The panel shows "no video".
- **Scope:**
  - `Seen`, `Added` and `Removed` are per show (the meeting and question), tracked whenever hands data
    arrives, whether or not a hands scene is on screen.
  - Pinned people are per scene.
- **Storage:** `PinnedPeople` lives in `DynamicGallerySettings` next to `MembershipMode` and `MaxTiles`,
  through the same store that saves them today. Absent means none, so no repair migration is needed.
- **Ambiguous pinned name** (two people match): seat neither, and the panel shows "ambiguous name".
- **Matcher:** `MukanaHandsMatcher.Match` gains an "any status" parameter used only by the wall. The panel
  table and the OHG view keep Raised/Queued as today.

## Ownership

`MukanaHandsWall`, the matcher and the hands panel were built in PR #1388. The Mukana source files belong
to peer session `walla-9d`. This change touches the wall policy and the panel (shell), not the Mukana
source. Coordinate with `walla-9d` before implementation.

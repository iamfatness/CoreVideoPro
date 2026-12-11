# Tiles from Mukana raised hands — design

See also `2026-12-10-hands-wall-pinned-and-sticky-design.md`: pinned (host, reader), added and per-question sticky people supersede the live-only membership below.

Status: draft for owner approval (2026-12-08). Branch `feat/mukana-hands-tiles`, built on
`feat/mukana-api-source` (MukanaAPI client, commit 1fde0fbb).

## Intent

On Office Hours–style shows, panelists raise their hand in Mukana to ask the host something.
The owner wants a Tiles scene that **builds itself from who has their hand raised**, so the
wall shows the people waiting to talk, without the operator picking each one.

Owner's words (2026-12-08): "an option in tiles under scenes where a scene can be built
dynamically from who has their hands raised… the raised hands list would freeze while it is
on program and release once you cut away from it. It shouldn't impact other tiles scenes but
just the one that has this feature enabled."

## Goals

1. **A per-scene membership option.** "Mukana raised hands" is a new value beside today's
   `eligible` / `routed` / `manual` (`DynamicGallerySettings.MembershipMode`, resolved by
   `TilesMembershipPolicy.Resolve`). Only scenes that choose it change. Every other Tiles scene
   behaves exactly as today.
2. **Live off air.** While the scene is not on Program, including when it is on Preview, its
   members follow the Mukana hands list as it changes.
3. **Frozen on Program.** When the scene goes to Program, its member list is captured and held
   unchanged until the operator cuts away. After that it catches up to the current list.
4. **Matching a Mukana panelist to a Zoom participant (owner picked approach A).** For each
   hand, the first rule that applies wins:
   1. **Operator link.** The operator has linked Mukana panelist #N to this Zoom person. The link
      is remembered for the show and survives a rejoin.
   2. **Number in the Zoom name.** The Zoom display name contains the panelist number (e.g.
      "Andy Carluccio #1180", "1180 Andy").
   3. **Name match.** This applies only when exactly **one** Zoom participant matches the Mukana
      name, after normalising case, spacing and punctuation and folding accents ("André" =
      "Andre"). It is shown in the UI as a guess.
5. **Unmatched hands are visible.** Hands that no rule matches appear in an "Unmatched hands"
   list in the scene's Tiles settings. Each row shows name, #number and location, as in Mukana's
   own panel, with a one-click "Link to…" that picks a Zoom participant.

## Non-goals

- No new graphic. This is Tiles membership only. The hands *table* graphic stays a separate,
  undecided item.
- No change to how other Tiles scenes, the active-speaker spot or Show Inputs choose people.
- No writing back to Mukana: CVP never lowers, queues or calls a hand.
- No Firebase client. Hands come only from the MukanaAPI server.

## Anti-goals (a failure even if it "works")

- **A wrong face on air without the operator being able to see it is a guess.** A name match must
  look visibly different from a confirmed link everywhere the operator sees members.
- **The wall changes while it is on Program.** A hand lowering or the live question changing
  must not alter a Program wall.
- **Another Tiles scene changes because Mukana did.**
- **The host appears on the hands wall.**
- **The wall goes empty because MukanaAPI dropped its connection.**

## Facts this rests on

- MukanaAPI hands are **per live question**: `panel_hands/{event}/{activeQuestionKey}`.
  Statuses: `a` active, `q` queued, `c` called, `r` raised (hand up, not yet queued by the
  host). The server's own order is a > q > c > r, then name.
- The server also keeps the full panelist list (`panel_list/{event}`): number (PIN), display
  name, location. Some rows carry tags such as `host` or `reader`.
- The CVP client (1fde0fbb) parses hands into `MukanaHand(Name, Pin, Location, Status)` and
  `MukanaHands(QuestionId, Panelists)`. It fills them **only while the WebSocket is live**; in
  polling mode the list is empty.
- One person can have several panelist numbers under the same name (the owner's screenshot:
  J.J. Mc Kenna #1383/#1022/#1142, each from a different location). Two different people can
  share a name.
- A Tiles member is a source id such as `zoom:<id>`. Saved Zoom identities are resolved
  through `TilesIdentityPolicy.ResolveLiveSourceId` (meeting-scoped, rejoin-safe).
- Owner ruling 2026-11-01: a Tiles member that leaves is held for 4 s.

## Approaches considered

| | Approach | Trade-off |
|---|---|---|
| **A (picked)** | Operator link, then number in name, then a unique-name match; unmatched hands listed with "Link to…" | Works on shows with and without numbers in Zoom names. A link made once removes guessing for the rest of the show. A name match can be wrong, so it is flagged as a guess. |
| B | Operator link and number in name only | Never guesses, but on shows without numbers the operator links almost everyone by hand. |
| C | Name match only | Simplest, but fails on "iPhone"-style names, has no fix path, and ignores numbers some shows already use. |

The owner picked **A** on 2026-12-08, after seeing the duplicate-name screenshot.

## Design

### Data and persistence
- `MembershipMode = "mukana-hands"`. Normalisation must accept it. Older builds that read the
  scene fall back to `eligible`; that is acceptable.
- **Panelist links** are stored per show, beside the show's Tiles and scene data, as
  `{ panelistNumber -> saved Zoom identity }`. The identity uses the same saved form Tiles
  overrides use, resolved with `TilesIdentityPolicy`. One Zoom person may have several numbers
  (the J.J. case). A number links to at most one Zoom person.
- The Mukana source exposes the panelist list (`GET /api/panelist`: number, name, location, online)
  alongside hands, so the link picker can show every logged-in panelist, not only the current
  hands.

### Resolution (pure, testable)
`MukanaHandsMembership.Resolve(hands, panelists, links, zoomRoster, excluded) -> ordered
members + per-hand match result (Linked | NumberInName | NameGuess | Unmatched | Excluded)`.

- Statuses that count: `r` raised and `q` queued (owner answer 1).
- Order: the server's order (a, q, c, r, then name).
- One tile per Zoom person. The first hand in order wins when several numbers or hands map to
  the same person.
- **Excluded:** anyone excluded from the speaker director, the Zoom host, the CoreVideo account,
  and the scene's own `ExcludedSourceIds`. Mukana's `host` flag is not used (see Calls).
- A name match counts only when exactly one *Zoom participant* matches. Several Mukana numbers
  with one name are fine: they all resolve to that one participant.
- Capped by the scene's `MaxTiles`. The rest are counted as "+N more".

### Freeze on Program
- The scene's resolved member list is captured when the scene becomes the Program scene, from the
  same point that drives `observeProgramScene` / Take. The capture is held in memory, not saved.
- While frozen, the payload builder uses the captured list. Mukana updates, question changes and
  reconnects do not alter it.
- A frozen member who leaves is dropped after the 4 s hold (owner answer 2).
- When the scene leaves Program, the capture is dropped and the next payload uses the live
  resolution. The existing 4 s leave hold applies to members dropping out.
- **Preview is live, not frozen**, as the owner described. What the operator sees on Preview is
  what Take will freeze.

### When MukanaAPI isn't live
- Polling mode or a disconnect: the scene keeps its last resolved list. It does not empty. The
  scene settings show "Mukana hands paused: <status>".
- Polling mode gets hands by also polling the server's REST hands endpoint at the long-poll
  cadence (builder's call). It must not leave the wall stale indefinitely.
- No Mukana source connected at all: the option stays selectable, the wall is empty, and the
  settings say "Connect Mukana (MukanaAPI) to use raised hands."

### Operator UI (Tiles settings for the scene)
- The membership picker gains "Mukana raised hands".
- When that mode is selected, the settings show a **Hands** list in Mukana's order. Each row shows
  name, #number, location, status, and its match:
  - ✓ linked;
  - # number in name;
  - "≈ guess" (amber), with Link to confirm or change;
  - "Unmatched", with Link to….
- "Link to…" opens a picker of current Zoom participants. A chosen link is saved for the show.
  A link can be cleared.
- Right-click a Zoom participant (where participant menus already exist) → "Link Mukana
  panelist…" opens the same picker, the other way round.
- When the scene is on Program, the list header reads "Frozen while on Program". It still shows the
  live hands underneath, so the operator can see what will change after the cut.

### Docs
- `docs/reference/tiles-composed-source.md`: the new mode, the freeze, and matching.
- `docs/reference/graphics-playout.md`: Mukana section, panelist list and hands now used by
  Tiles.

## Owner answers (2026-12-08, after the builder check)
1. **Hand states on the wall: Raised (`r`) and Queued (`q`).** Called and active do not count.
2. **A frozen member who leaves Zoom is dropped**: the usual 4 s hold, then the wall re-flows.
3. **Video feeds:** "8 would be the limit without CoreVideo Edge nodes running. We should be
   able to associate any input to a mukana number."
   - Our reading: the wall claims video for the people it shows. Within Pro's 8-feed Zoom budget
     it subscribes matched Zoom participants. It never bumps a feed that is on Program or
     Preview, and leaves feeds beyond the budget to other inputs.
   - **A Mukana number can be linked to any input, not only a Zoom participant:** a CoreVideo Edge
     node feed, NDI, SRT, a capture or any other Show Input. That is how a show goes past 8.
   - Number-in-name and name matching also look at input names. A Zoom participant matches only
     if no linked or named input already covers that person.
   - Hand-raisers who can't get a picture (budget full, no input, video off) appear in the Hands
     list as "no video". They are never shown as a blank tile.
4. **Mukana disconnects while the wall is on Program (owner ruling, after the build):** the wall
   keeps the members who had their hand up when it went to Program, until it leaves Program.
   This is the built behaviour. Members who leave Zoom still drop off after the 4 s hold.

## Calls made after the builder check (owner can overrule)
- **Panelist list source:** MukanaAPI `GET /api/panelist` (verified live 2026-12-08). It returns
  `pin`, `displayName`, `loc`, `online`, and a `host` flag. The `host` flag is true for 38 of 50
  panelists, so it's the co-host shield, **not** the show host. The "tagged host" exclusion is
  therefore dropped. Exclusions are CVP's own: the Zoom host, people excluded from the speaker
  director, the CoreVideo account, and the scene's `ExcludedSourceIds`.
- **Link lifetime:** panelist numbers differ between events (Alan Scott is #1483 in the owner's
  screenshot and #1064 on the live server). So links are scoped to the current Zoom meeting, the
  same as `BoundMeetingId`, and survive a rejoin within it. They are not saved permanently: a
  stale permanent link would put a wrong face on air marked ✓.
- **Between questions:** hands belong to one live question. A real empty list shows an empty wall
  on Preview; "no data" (polling without hands, a disconnect, the moment just after a socket
  closes) keeps the last list. The client must tell the two apart. It must not clear `Hands` just
  because the socket ended (today at `MukanaQuestionSource.cs` ~line 217).
- **Polling mode:** REST `active-hands` omits raised-only hands. In polling mode the wall shows
  queued hands from REST and marks "Raised hands need the live connection".

## Left to the builder
- Exact UI controls and placement inside the existing Tiles settings panel, following
  `docs/reference/winui-crash-class-0xc000027b.md` for bound collections.
- The name-normalisation details and their tests.
- Where the in-memory freeze capture lives: the Tiles payload builder or a small owner type it
  consults.
- REST polling of hands in polling mode.

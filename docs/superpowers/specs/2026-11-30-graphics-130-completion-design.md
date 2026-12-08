# Graphics 1.3.0 completion: design

Date: 2026-11-30. Status: approved by the owner ("Create a plan and spec for this whole process and then start executing", 23:05). PR #1285, branch `feat/graphics-operate`.

## Why

The owner ran the first 1.3.0 test build (`6ca6099`) on 2026-11-30 and missed that night's show. Verdict: "while there are improvements there is no auto lower thirds outside of the tiles lower thirds. The lack of ability to design the look of the tiles lower thirds is really bad. The UI of the graphics stuff on the studio tab is not good at all." Earlier the same evening: editing Tile names broke it, and graphics drew over Fade to black. "Kinda sad that we are still having some of these basic issues."

1.3.0 must be the big graphics release: automatic names that just work, a names look the operator designs, and best-in-class graphics controls on the Studio tab. Per-task tests missed plain operator paths; every workstream below is judged on the operator's plain path end to end.

## Goals

1. Every person on Program is named automatically, solo or multi-up, with one look and one per-scene switch.
2. The Tile names plate (full and compact) is designed in the Designer like any graphic.
3. The Studio graphics rail is rethought so the operator works with pictures, not text rows, to the standard of mimoLive, Ecamm, Singular.live, Ross and Chyron, and better than vMix.
4. Nothing ships that breaks the plain path: open, edit, save, show, update, hide, for every graphic kind.
5. Fade to black covers everything.

## Non-goals

- No change to how graphics play on air (core playout semantics, slots, ties, the Update rule) beyond what solo names and designed plates need.
- No Mac shell UI rethink in 1.3.0. The Mac keeps working through the shared core and control API; Mac parity for the new rail is recorded as follow-up.
- No new graphic kinds.

## Anti-goals (failure even if it "works")

- An operator has to read text to know what is on air.
- Anything on Program changes without an explicit operator action.
- A setting the operator typed is dropped without a message.
- The redesign looks tidier but is the same list (the owner rejected "cleanup only").

## Constraints

- Owner rulings 2026-11-30: Tile names covers solo shots; full Designer for Tile names; rail "looks bad"; FTB over everything.
- Earlier rulings stand (115 programme rulings; all-rulings.md), including Update-on-air (amber), names leave with the picture on a cut, 200 ms in-scene fades, 32-instance cap, 16 full + 16 compact plates within 64 MiB.
- Product rules: low latency and per-frame output identity are the release gate; GPU path only; honest UI; loud failures; no brittle paths; tests never touch owner data; WinUI crash-class rules.
- One PR (#1285), one release (v1.3.0).

## Workstreams

| # | Workstream | State |
|---|---|---|
| W0 | Tile names edit bug + startup repair; edit round-trip regression for 12 kinds x 16 paths (7 bugs fixed); Tile names look editor; FTB over graphics (+ NDI key) | Done, reviewed (commits 4510764..65d56ac, 4bff368, 9e2a432) |
| W1 | Rail visual cleanup | Done (54abfbd); superseded in layout by W4, keeps its tokens |
| W2 | Solo-shot names | In progress |
| W3 | Designer-backed Tile names | Planned |
| W4 | Graphics rail rethink | Planned; mockup first |
| W5 | Data-bound row thumbnails | Planned |
| W6 | Acceptance automation | Planned |
| W7 | Release | Planned |

### W2 Solo-shot names

A person alone or dominant on Program gets the full plate at the frame's lower-third position (safe area, the row's anchor and size). Multi-up unchanged. Screen share and media never get a plate. Active-speaker changes hand over with the 200 ms fade; cuts take names with the picture. The per-scene switch is renamed "Name people on screen" and governs solo scenes too. Owner defect 2026-12-02 (coordinator rulings): the switch is live for the scene on Program (no cut needed; other scenes change at their next cut); the one-time upgrade turns an untied Tile names row into names on in every scene (never a silent "off" for Tiles walls), shows any exception it makes in Manage, and repairs shows the first upgrade already changed; every graphics press and Tile names tie change is one launch.log line (design note S19-S21, `.superpowers/sdd/programme-final/solo-names-design.md`). No double names: if a lower third in the lower-third slot is on air for that person, Tile names does not plate them.

### W3 Designer-backed Tile names

- "Design tile names..." on the Tile names row (rail, Manage, look editor) opens the Designer on the plate. The full and compact versions are two linked designs, switched by a tab, both seeded from the current pack look.
- The design must carry the tile-name contract: a `name` text variable (required), a `title` variable (optional), and a compact version that fits 90..180 px tall tiles. Saving refuses with a reason if the contract or the 64 MiB budget would break.
- Size rule (owner defect 2026-12-02, round 2: shrink to fit): full when the tile is 180 px or taller and the full plate fits its width; else compact when the tile is 90 px or taller and the compact plate fits; else the compact plate scaled down uniformly to fit the width (its own raster, prepared once at that size), while the scaled name text stays at least 16 px at the 1080 reference (plate height at least 24 px for a design with no name text layer); else none ("too small"). Never upscaled. Details in `docs/reference/graphics-playout.md`, "Shrink to fit".
- The row pins both designs. Every person's plate renders the pinned design with their name and title. The look editor's pack picker stays as "Start from a look".
- On air, a design change follows the existing rule: Show again for a new design; colours and text follow Update.
- Export/import (.cvpgraphics) carries the pinned designs.

### W4 Graphics rail rethink

Approaches considered:

| Approach | Trade-off | Verdict |
|---|---|---|
| A. Picture tiles + "for this shot" (Ecamm/Singular style) | Glanceable; needs data-bound thumbnails (W5) | Recommended |
| B. Layer stack with live switches (mimoLive style) | Strong for persistent layers; weaker for one-shot names | Mockup alternative |
| C. Cleanup of today's list | Cheapest | Rejected by owner |

Structure of A, top to bottom:

1. **On air**: one live key preview (16:9) of everything over Program, a count, and one Hide all (keeps the Ctrl+Shift+F12 confirm).
2. **For this shot**: follows Program. The person or people on air with their name ready to show in one click; the Tile names state and switch for this scene.
3. **Show**: graphics as large picture tiles drawn with real data. Red border = on air (with time on air or hides-in), green = cued, amber = changed (Update). Click = Show/Hide; the F-key is printed on the tile; text edits inline on the tile.
4. **Branding**: logos, bugs, sponsor as on/off switches.
5. **Data**: Q&A (waiting count), crawls, tables, feeds.
6. **Shot layouts** stay, below or as a tab.

Keyboard first: F-keys, Ctrl+F cue, Shift+F1..F11 layouts, Menu-key context menus, an optional "next" key that steps through Show in order. Automation names and control API commands are kept. Width rules stay (380 px, 300..560, 44 px collapsed tally column).

Process: a clickable HTML mockup of A and B, real Studio tokens, shown to the owner; the owner's pick is binding. If no pick arrives while other work runs out, build A and record the ruling.

### W5 Data-bound row thumbnails

The core renders each row's thumbnail with the row's current data (the name and title that would go on air, current feed values) rather than template samples, through the existing lock-free thumbnail fetch, revisioned so the rail refreshes on data changes without extra snapshot traffic. Bounded cost; no render-thread stalls.

### W6 Acceptance automation

- Automate every acceptance-checklist item that does not need real Zoom guests or the owner's eyes, against the fake engine: plain path per kind, solo and multi names, designed plates, FTB with graphics on air.
- Outputs drill with a graphic on air and FTB: Program recording, vcam, NDI (incl. graphics key) judged per frame.
- What still needs the owner: a real show with real guests, stutter check, soak.

### W7 Release

CI green on the PR (Mac drill flake is pre-existing on main; reruns allowed, tolerances never loosened); local installer; owner acceptance and soak; merge; v1.3.0 per the beta-release runbook.

## Left to the builder

File layout, component split, how W5 batches thumbnail renders, mockup styling within the Studio tokens, test names.

# Pack looks: Office Hours Q&A and Talk Studio (#1420 follow-up), 2026-12-17

The owner watched the pack motion reels (#1458) and rejected two looks:
- **Office Hours Q&A:** "it didn't look like the one I use for questions."
- **Talk Studio:** "looks dumb with one line; it isn't lined up to be pleasing to the eyes."

## Office Hours

**Root cause.** The owner's live show plays `oh2-qa-question` **version 1** (v1.4.0): the panel reveals from the bottom up while
the bar rides up on its top edge (800 ms, ease-in-out). #1458 (4df24894) regenerated it as version 2 with roles and no layer motion,
so it played the generic oh2 pack style (panel push from 1.05, bar wipe, question focus pull). The layout was unchanged; the
entrance and exit were the "different look". The next release would also have re-pinned the owner's v1 row to v2
(`GraphicsPackMotionMigration`, newest built-in version).

**Fix.** The three Office Hours templates are the v1.4.0 documents again, version 1, byte for byte (their v1 rows in
`contracts/graphics-pack-template-hashes.json`; checked against v1.4.0's installed `packs/oh2/templates`). They carry no roles,
so the style's legacy skip leaves them as authored; version 1 is the newest built-in version, so the upgrade leaves the owner's row
as it is (`UpgradeOnTheOwnerShapedShowKeepsDeliberateChoices`). `pack.json` lists them in `metadata.authoredMotion`, the role rule's
only exemption. Details: `docs/reference/graphics-packs.md`, Office Hours, "Motion".

**Evidence.** The same reel harness and core recorded the OH2 Q&A from (a) a copy of the installed v1.4.0 app with its own packs,
(b) this branch, (c) origin/main. Aligned on the entrance, the rows of the Q&A band the graphic covers (out of 296):

| ms after onset | 0 | 100 | 200 | 300 | 400 | 500 | 600 | 700 |
|---|---|---|---|---|---|---|---|---|
| v1.4.0 | 0 | 21 | 87 | 136 | 182 | 219 | 257 | 290 |
| this branch | 42* | 58 | 96 | 137 | 181 | 229 | 265 | 290 |
| origin/main | 0 | 296 | 288 | 288 | 288 | 296 | 296 | 296 |

\* onset detection fires one to two frames early on this reel; from 150 ms the curves agree within a frame. origin/main covers the
whole band by 100 ms (the push). Side-by-side frames: `D:\dev\_qa\pack-looks-2026-12-17\oh2-side-by-side\`.

## Talk Studio

Seen in the reel: a one-line lower third in a pill sized for two lines with the name riding high, fixed-width pills (a short name
left a long empty bar), the lower third over the bottom row's tile names, and pills showing without their name for ~100 ms as Tile
names came and went (the plate popped, the name pushed 130 ms later and left first). Version 3 (pack 1.3.0): pills hug their text with
even insets, text sits on the capitals' centre, optional lines take their pill with them, lower thirds sit above the Tile names band
(y -160), the full tile plate's title is a tab above the name pill, and the `tile-name` family moves plate and name as one. Details:
`docs/reference/graphics-packs.md`, "Talk: Studio, version 3".

## Reels

`scripts/qa/pack-motion-reel.ps1` now launches a fresh app and profile per pack (the 2026-12-16 run reused one app: removed rows left
their instances, so the oh2 reel listed news-signal's lower third and ticker) and fails a pack whose final snapshot holds another
pack's instance. The Q&A plays twice, a one-line and a long question. Reels (pixel verdict PASS, owner data unchanged):

| Reel | Path |
|---|---|
| OH2, v1.4.0 app | `D:\dev\_qa\pack-looks-2026-12-17\v140\oh2.mp4` |
| OH2, origin/main packs | `D:\dev\_qa\pack-looks-2026-12-17\before\oh2.mp4` |
| OH2, this branch | `D:\dev\_qa\pack-looks-2026-12-17\after\oh2.mp4` |
| Talk Studio, origin/main packs | `D:\dev\_qa\pack-looks-2026-12-17\before\talk-studio.mp4` |
| Talk Studio, this branch | `D:\dev\_qa\pack-looks-2026-12-17\after\talk-studio.mp4` |

## Not changed, reported

#1458 moved every pack's authored per-layer motion into the pack styles, by design (owner ruling: motion is a per-pack style by
role). Besides Office Hours, the owner's own show pins `studio-hour-lower-third-2-line@1`, `news-signal-tile-name@1` and
`news-signal-clock-bug@1`; the upgrade will move those rows to version 2 and their pack styles. The other seven packs keep
fixed-width tile bars (Studio Hour's are a documented choice), two-line-tall full tile plates when a Zoom name has no title, and lower
thirds at y -64 over a multi-up wall's bottom names; none changed here.

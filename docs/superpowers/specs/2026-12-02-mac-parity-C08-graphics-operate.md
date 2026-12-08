# C8 Graphics operate (1.3 behaviour) on the Mac

Date 2026-12-02. Verified read-only against `origin/main` 8c80791d and `origin/feat/graphics-operate` 8a460dff
(PR #1285, unmerged; merge base 9bfc6e0d). Nothing was built or run.
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `N/` = `native/src/`, `MC/` = `native-shell/CoreVideoPro.MediaCore/Services/`,
`W/` = `native-shell/CoreVideoPro.WinUI/`. "1.3" means the branch.

## 1. Capabilities to match

| ID | The operator must be able to | Windows 1.3 | Mac today (main) |
|---|---|---|---|
| GFX-4 | Run graphics from the Studio screen: on-air list, show list, shot layouts, quick edit | `W/Controls/GraphicsRail*.cs` | Partial. Operate is only in the Graphics tab (`M/TabPageLayout.swift:74`); Studio has F-keys and the footer L3 button (`M/StudioFooter.swift:270-362`) |
| GFX-5 | Fix text on an on-air graphic and press Update; Program changes with no entrance replay | `MC/GraphicsPlayoutService.Update.cs` | Missing. Edits reach air on the next Cue or Show (`M/GraphicsModel+Playlist.swift` header) |
| GFX-30 | Recolour graphics already on air (palette Update on air) | `MC/GraphicsPlayoutService.Palette.cs` | Missing |
| GFX-7 | F1-F12 toggle a row, modifier+F cues it, Shift+F1-F11 cue a shot layout, Hide all asks first | `W/Services/GraphicsHotkeyRouter.cs` | Partial. `M/GraphicsHotkeys.swift:23-31`: F-key only Shows, no cue key, Shift+F12 clears with no question |
| GFX-11 | Slots: a new lower third replaces the old; bug and clock coexist; a full-screen card holds and restores the lower third; "replaces…" hint; per-row slot or Stack | `N/graphics/GraphicsSlots.h`, `MC/…Slots.cs` | Missing in core and shell |
| GFX-10 | A shot layout whose graphics would hide each other is refused with the reason | `N/core/GuardedLayoutTake.cpp` | Missing |
| GFX-12 | Tie a row to scenes (Only in / All except); cuts bring and remove it; Preview shows what the Take brings; a manual Hide holds until the next entry | `N/graphics/GraphicsSceneTies.h`, `MC/…SceneTies.cs` | Missing in core and shell |
| GFX-13 | Never stop on the graphics limit: 32 loaded, an idle hidden graphic is released automatically | `N/graphics/GraphicsInstances.h:29`, `MC/…Capacity.cs` | Missing. Main core refuses at 8 (`N/graphics/GraphicsInstances.cpp:547`) |
| GFX-14 | See a picture of each row | `N/graphics/GraphicsInstanceThumbnails.*` | Missing. Row cards are text |
| GFX-3 | See time on air and "hides in N s" | `MC/GraphicsAirClock.cs` (shell-observed) | Missing |
| GFX-24 | Caption rows: Show puts the caption up, Hide clears it | `MC/…NonInstance.cs` (`ICaptionAir`) | Missing. Captions sit in the legacy drawer (`M/Overlays.swift`) |
| GFX-46 | Legacy lower-third keyer retired; its settings converted once, with a backup | `W/Services/LegacyOverlayMigration.cs` | Missing. Legacy path still live (`M/Overlays.swift`, `ProgramLowerThird.swift`, `LowerThirdAuthority.swift`) |

Found in the 1.3 key router but not in the inventory row: the optional **step key** (`graphics.show.next`, Ctrl+Space, off
by default, `GraphicsHotkeyRouter.cs:14,41`). It is included here so it is not dropped.

## 2. Operator jobs

1. A guest's name is misspelled on air. Fix it and push the fix without the plate animating in again.
2. Mid-show, bring up the next speaker's name, a sponsor card or a full-screen card with one key, and trust that it replaces
   what should go and leaves the bug and clock alone.
3. Cut between scenes and have each scene's graphics arrive and leave by themselves, having seen them on Preview first.
4. Three hours in, with dozens of graphics used, press Show and never be told "limit reached".

## 3. macOS constraints and opportunities

- **F-keys are media keys by default.** Unless "Use F1, F2, etc. keys as standard function keys" is on, a bare F-key
  sends brightness or volume and the app never sees it; the operator must hold fn (Apple Support, "How to use the
  function keys on your Mac"). Keys arrive through an in-app `NSEvent` local monitor (`M/TransportKeys.swift:108`,
  `M/AppModel.swift:4348-4370`), so they work only while CoreVideo is frontmost. No permission is needed.
- **Modified F-keys collide with system shortcuts.** Ctrl+F1 to F8 are keyboard-navigation shortcuts, Cmd+F5 toggles
  VoiceOver, Ctrl+Space switches input source, Cmd+Space is Spotlight (Apple Support, "Mac keyboard shortcuts"). The
  system takes an enabled shortcut before the app sees it. Not tested on hardware.
- **Precedent: Cmd stands in for Ctrl** (owner call recorded at `M/TransportKeys.swift:8`). Cmd+Return is already Take.
- **A sheet or alert is modal to the window**, so Space (Take) would not reach the transport monitor while one is up.
- **Mac operators spread across displays.** Single-instance pop-out windows already exist for the multiviewer,
  Program/Preview and the mixer (`M/ShellApp.swift:118-181`).
- **Menu bar.** Commands belong in the menu bar with their shortcuts (HIG, "The menu bar"); the shell's `.commands`
  block is empty today (`ShellApp.swift:113-116`).
- **Width.** Studio is scene rail 205, multiviewer, Video-in-room rail 200 (`ShellApp.swift:755-766`) in a window of at
  least 1360 pt. A third 300 pt column would leave the multiviewer about 620 pt.
- **Thumbnails need no GPU work.** The 1.3 cache renders off the render thread and has an Apple raster branch
  (`N/graphics/GraphicsThumbnail.cpp:62-66`, `N/compositor/CoreTextThumbnail.h`). The inventory's "MT" tag looks
  unnecessary; confirm by building.

## 4. Proposed Mac workflow

**Where it lives.** The right column of Studio becomes a 300 pt sidebar (resizable 260 to 420, width remembered) with a
two-way switch, **Graphics | Room**. Graphics is the default. Above the switch, an **ON AIR** strip is pinned and stays
visible in both modes, so a live graphic is never out of sight. A graphic held by a slot shows there as a dimmed
"held" chip. **Pop Out** opens the same rail as a single-instance "Graphics" window for a second display. The Graphics
tab keeps the playlist and inspector (C9 turns it into Manage) and shows the same rail in place of its strip.

```
┌ ON AIR ───────────────────── Hide all… ┐
│ ● Jordan Wallace · Host   0:42  [Hide] │
│   edits not on air            [Update] │   amber
│ ● LIVE bug          12:07       [Hide] │
│ ○ Sponsor card · cued   [Show]     [×] │   green
├ [ Graphics | Room ]          [Pop Out] ┤
│ SHOW GRAPHICS · Broadcast pack         │
│ F1 ▣ Guest · names from Sources   LT   │
│      Jordan Wallace       [Cue] [Hide] │
│ F2 ▣ Title · Dr. Chen   LT · with Panel│
│      replaces Guest       [Cue] [Show] │
│ F3 ▣ Caption                           │
│      "Back in five"       [Cue] [Show] │
│ SHOT LAYOUTS                           │
│ ⇧F1 Interview   ⇧F2 Panel   [Cue]      │
│ EDIT · Guest                           │
│ Name  [Jordan Wallace      ]           │
│ Title [Host                ]           │
│ Hides after [Off ▾]   Key [F1 ▾]       │
│ Could not show Sponsor: no image yet   │   footer, 6 s
└────────────────────────────────────────┘
```

**Live steps.**
- Show or Hide: click the row's button or press its F-key. A second press while it is coming up hides it once landed.
- Cue: click Cue or press the cue key. The chip appears green in ON AIR with Show and ×.
- Fix a typo: click the row or chip, type in EDIT. Preview changes at once; the field and chip turn amber "edits not on
  air". **Update** (button, or **Cmd+U**, which works while the text field has focus) puts it on Program. If the design
  changed, Update is not offered and the row says "Design changed: Show again to put it on air".
- Hide all: the button becomes an inline "Hide all graphics? [Hide all] [Cancel]" in the strip for a few seconds. It
  is not a sheet, so Space still Takes. The key uses the same question.
- Shot layouts: click selects, Cue cues; the take button reads "Cue and Take" or "Take".

**Keys (Mac map).**

| Action | Windows | Mac proposal |
|---|---|---|
| Toggle row | F1-F12 | F1-F12 (fn+F when media keys are the default) |
| Cue row | Ctrl+F-key | Cmd+F-key; Ctrl+F-key also accepted when it reaches the app |
| Cue shot layout | Shift+F1-F11 | same |
| Hide all (asks) | Ctrl+Shift+F12 | Cmd+Shift+F12 |
| Update on air | button | button and Cmd+U |
| Step key (optional) | Ctrl+Space | Option+Space |

When F-keys are media keys, row badges read "fn F1" and the rail shows one line with a button that opens Keyboard
settings. A new **Graphics** menu in the menu bar lists every action above, so the map is discoverable. Hotkey strings
in the show file stay "F1".."F12" and "Shift+F1"; only the modifier the Mac listens for differs.

**Pointer.** Right-click menus on rows and chips arrive with C18. Slot and scene ties are set per row in the existing
inspector (`M/GraphicsInspector.swift`, beside Hides after and Hotkey): a Slot picker with "Stack instead", and a
Scenes control with Only in / All except.

**Errors.** A refused action shows on its row for 6 s and in the rail footer, in the same words as Windows. Never an
alert. Only the busy row is disabled. While the core reconnects, the rail greys out with the reason. An empty playlist
shows "Add graphics" leading to the Graphics tab.

**Differences from Windows, and why.**
- A sidebar shared with Room and a pinned ON AIR strip, not a third rail: the Mac Studio already has a right column and
  a 1360 pt minimum. The pinned strip does the job of Windows' collapsed tally column.
- A pop-out window, because Mac operators already put the multiviewer and mixer on other displays.
- Cmd for Ctrl, fn-aware badges, a Graphics menu and an inline Hide-all question, for the reasons in section 3.
- Cued turns green (the Mac strip uses amber today); amber now means "edits not on air" on both platforms.

## 5. Behaviour that must be identical to Windows

- **On air.** Update swaps content with no entrance and leaves a waiting cue alone; edits never reach Program without
  Update, Show or Take. Slot replacement, held graphics, replace timing, tie entry and exit, "manual Hide holds until
  the next cut", and what counts as a cut are decided in the core, never the shell.
- **Capacity.** Only a hidden graphic nothing refers to is released, least recently used first, untied before tied
  (`Capacity.cs`).
- **Words.** `MC/GraphicsOperateWords.cs` is the source: Cue, Remove cue, Show, Hide, Update, Update on air, "Hide all…"
  with "Hide all graphics?", the section headers, "edits not on air", "held", "Stack instead", and "Not armed: the core
  holds 32 graphics. Remove one or untie a row."
- **Show file.** `~/Library/Application Support/CoreVideoPro/graphics/default.json` (`M/GraphicsDocument.swift:450`)
  keeps the Windows schema: slot, stack, ties, hotkeys, Caption rows. Web page and Tile names rows written by Windows
  must load, read "not available on this Mac yet", and survive a save unchanged (they belong to C5 and tile names).
- **Remote.** 1.3 action ids and results; `graphics.lowerThird.toggle/set` keep their ids and drive the Guest row.
  Unblocking ids in `contracts/control.platforms.json` is C13.
- **Air clock.** Shell-observed as on Windows, never invented; blank when unknown.

## 6. What must be built, by layer

**Free when #1285 merges (shared core, compiled for Apple).** Slot occupancy, held state and replace reports; scene ties
reacting to every cut; the 32 limit; the slot-aware layout refusal; the thumbnail queue, cache and fetch request; the
caption explicit clear (`N/core/MediaCore.cpp:3555`); slot and tie fields on `graphics-instance-create/update`;
`graphics-slots-configure` and `graphics-cut-ties`. The branch also brings the regenerated
`M/ControlManifest.generated.swift`, small gateway and state-parsing edits (`M/GraphicsGateway.swift`,
`GraphicsState.swift`) and a Metal test for Fade to black over graphics.

**Not free: the Windows operate logic is C#, not core.** `GraphicsPlayoutService` is shell-side, and the Mac has its own
Swift port (`M/GraphicsPlayout.swift`). Each 1.3 part needs a Swift counterpart: Update and dirty tracking, Toggle,
Capacity, Slots, SceneTies, caption rows, thumbnail fetch, air clock, layout cue guard (about 2,300 C# lines).

- **Shared core.** No change proposed. `set-overlay-asset` and `graphics-authority-set` are still in the 1.3 core, so
  retiring the Mac keyer needs no core change and cannot affect Windows.
- **Metal.** None expected: the branch does not touch `MetalCompositorAdapter.mm`. Confirm with the Mac build.
- **Mac Zoom engine, packaging.** None.
- **Mac shell.** Rail and pop-out (`ShellApp.swift` `StudioWorkspaceView`); ON AIR strip from `GraphicsOnAirStrip`
  (`M/GraphicsOperatePane.swift`); row cards with thumbnail and badges (`M/GraphicsPlaylistPane.swift`); quick EDIT
  (`M/GraphicsRowFields.swift`); inspector Slot and Scenes controls; keys (`M/GraphicsHotkeys.swift`); Graphics menu;
  state parsing (`M/GraphicsState.swift`); Caption row kind (`M/GraphicsModel+Playlist.swift:225-231`).
- **Retirement.** Remove `M/Overlays.swift` legacy sections, `M/ProgramLowerThird.swift` keying, the legacy and managed
  branches of `M/LowerThirdAuthority.swift`, and the footer flyout. The footer L3 button stays as a one-click toggle of
  the Guest row. Instances become the only lower-third authority.
- **Migration, once, on first launch of the new version.** Back up the graphics document and legacy settings to a dated
  folder. Convert a typed legacy lower third into a Title row, and saved caption text into a Caption row; rows get no
  hotkey and are not on air (as `LegacyOverlayMigration.cs`). Carry brand-kit colours into the show palette only if the
  palette is still the default. Log every conversion, and show a one-time summary with "Show backup in Finder". Idempotent.
- **Contracts.** Add shared decision vectors for Update, capacity release, slot defaults and tie rules under
  `contracts/graphics-shell/` (as `playout.vectors.json`), run by C# and Swift tests. Additive, but it is Windows
  test work: the only item here that touches Windows.
- **Remote control.** C13.

## 7. How it is verified

- **Logic.** Swift tests on the shared vectors for every ported decision; hotkey route tests
  (`M/ShellTestsGraphicsHotkeys.swift`) for the Mac key map and text-focus rule.
- **Core on Mac.** `GraphicsSlotsTest`, `GraphicsSceneTiesTest`, `GraphicsInstanceThumbnailsTest` and
  `MetalCompositorTest` on Apple Silicon after the merge.
- **Pixels on Program.** Headless core over the control API, Program read back or recorded: (a) Update changes the text
  and no frame shows the entrance or half-typed text; (b) a second lower third replaces the first while a bug stays;
  (c) a full-screen card holds and restores the lower third; (d) a cut brings and removes a tied row, shown on Preview
  first; (e) the 33rd graphic shows and nothing else on Program changes; (f) Caption Hide leaves no caption pixels.
- **Thumbnails.** A fetched PNG decodes non-blank for each shipped pack.
- **Migration.** Fixture settings in, expected rows and backup out; a second run converts nothing; Windows Web page
  and Tile names rows round-trip unchanged.
- **Screens.** Offscreen snapshots (`TabSnapshotHarness`) at 1360 and 1920: populated, empty, error, reconnecting, amber.
- **Needs a person and hardware.** F-keys with and without the standard-function-keys setting, laptop and external
  keyboard; whether Cmd+F5, Cmd+Shift+F12 and Option+Space reach the app; a rehearsal in a real meeting with the
  owner at the keyboard, pop-out on a second display.

## 8. Size, dependencies, order

**XL.** The core half is free, but the operate logic must be ported to Swift, plus a new Studio surface, a key map, a
menu, a retirement and a migration.

Waits for: #1285 merged to main and the Mac core building green with it. Nothing else.
Unblocks: C9 (Manage builds on the same row model), C13 (remote ids), the graphics menus of C18, Web page rows in C5,
and the tile names work.

Suggested order, each shippable: rail with today's capabilities, toggle keys, air clock and Hide-all question; Update
on air (text, then palette); capacity; slots; scene ties; thumbnails; Caption rows with the legacy retirement and
migration last, so the legacy keyer is only removed once the rail fully covers it.

## 9. Decisions for the owner

1. **Where the rail sits.** (a) Right sidebar shared with Room, ON AIR pinned, plus pop-out [recommended]; (b) a third
   column, raising the minimum window width to about 1600; (c) pop-out window only.
2. **Cue modifier.** (a) Cmd+F-key, matching the earlier Cmd-for-Ctrl call, pending a bench test of Cmd+F5
   [recommended]; (b) Option+F-key; (c) Ctrl+F-key as on Windows, accepting that macOS takes Ctrl+F1 to F8 by default.
3. **F-keys when media keys are the default.** (a) Keep F-keys, show "fn" badges and a link to Keyboard settings
   [recommended]; (b) also offer a second key set that needs no fn (for example Option+1 to 0), stored only as a Mac
   preference so the show file is unchanged.
4. **Hide all confirmation.** (a) Inline question in the rail that never blocks Take [recommended]; (b) a standard
   macOS alert.
5. **Update key.** Add Cmd+U on Mac [recommended], or button only as on Windows.
6. **Footer L3 button.** Keep as a Guest-row toggle [recommended, matches Windows], or remove it once the rail is up.
7. **Step key.** Port it now with Option+Space, off by default [recommended], or defer.
8. **Migration summary.** One-time summary window at first launch [recommended], or log only.
9. **Shared vectors.** Accept the extra Windows test work so both shells prove the same decisions [recommended], or
   Swift-only tests transcribed from the C# tests.

## 10. Not verified

- Nothing was built: that the 1.3 core compiles for Apple, its tests pass on Mac, and thumbnails render there.
- That slots, held graphics and ties need no Metal change (inferred: the branch does not touch the Metal adapter).
- Every shortcut collision in section 3 and the proposed keys (Apple documentation and memory, not tested), and whether
  the app can read the standard-function-keys setting (believed `com.apple.keyboard.fnState`).
- Where the Mac persists legacy lower-third text, timing, brand kit and captions, and whether its brand kit was already
  folded into the show palette; the migration mapping depends on both.
- Whether `M/GraphicsDocument.swift` preserves unknown row kinds on save today.
- How the Mac arms auto-hide (needed for "hides in N s").
- Whether Cmd+Return (Take) is ignored while a text field has focus; this drove choosing Cmd+U.
- The 1.3 rail's FOR THIS SHOT, BRANDING and DATA groupings (`GraphicsOperateWords.cs`) were not studied; the Mac rail
  may need them.

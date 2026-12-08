# C12 — Show portability and file safety (Mac)

Verified read-only 2026-12-02 against `origin/main` 8c80791d (Mac, Windows 1.2) and
`origin/feat/graphics-operate` 8a460dff (Windows 1.3, PR #1285, still open).
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `W/` = `native-shell/CoreVideoPro.WinUI/`,
`MC/` = `native-shell/CoreVideoPro.MediaCore/`.

The cluster splits in two:

- **C12a, buildable now:** settings-file recovery, pre-upgrade backup and rollback, and a show file for
  scenes / inputs / outputs. None of it needs #1285.
- **C12b, waits for #1285:** `.cvpgraphics` export and import, and the two remote actions.

## 1. Capabilities to match

| ID | Operator must be able to | Windows | Mac today | Part |
|---|---|---|---|---|
| OPS-33 | Survive a damaged settings file: recover from a backup and be told at startup | `W/Services/ProductionOutputPreferencesStore.cs` `LoadWithResult` (`Recovered` from `BackupPath`, `prefs:` launch-log lines); `W/Services/ProductionPreferencesNotice.cs` | Missing. `M/ShellPrefs.swift:405-410` returns `ShellPrefs()` on any decode failure; `save()` (`:412-420`) keeps no backup, so the next save overwrites the damaged file. `M/SourceGrade.swift` `load`: "An unreadable file is an empty file with no notice" | a |
| OPS-35 | Roll back after an upgrade: files the old version needs are copied before any migration | 1.3 `MC/Services/PreUpgradeBackup.cs` (`<name>.pre-1.3.0-<ts>.bak`, one-time flag, migrations wait if the copy fails); `W/ViewModels/StudioViewModel.PreUpgradeBackup.cs` | Missing. `ShellPrefs.version` is written but never read for a decision | a |
| OPS-36 | Move scenes, inputs and outputs to another machine or platform | No feature. A show is `production-output-preferences.json` + `show-input-roster.json` copied by hand; stream secrets are DPAPI-protected, so they do not survive the copy | Partial. `shell-preferences.json` copied by hand between Macs; different schema from Windows (`PersistedScene.layers` by `slotId` vs `PersistedScene.Routes`) | a |
| GFX-45 [OPS-37] | Export a show's graphics to one file; import with per-item review, scene matching, backup first, Program untouched | 1.3 `MC/Models/GraphicsShowPackage.cs`, `MC/Services/GraphicsShowExport.cs`, `GraphicsShowImportPlanner.cs`, `GraphicsShowPackageReader/Writer.cs`, `GraphicsShowFileService.cs`, `GraphicsShowFileWords.cs`; `W/Controls/GraphicsShowExportDialog.cs`, `GraphicsShowImportDialog.cs` | Missing. No zip reader or writer in `M/` (`Diagnostics.swift:746` shells out to `ditto`). `graphics.show.export/import` are `"mac": "blocked"` (`contracts/control.platforms.json:96-97` on the branch) | b |

Already matched and reused: the graphics document store (`M/GraphicsDocument.swift`: `.bak` fallback,
`.v2.bak`, newer schema read-only, unknown sections written back verbatim).

## 2. Operator jobs

1. A show built on the studio PC has to run from a MacBook at the venue tomorrow (or the reverse).
2. The app or the Mac died mid-save the night before; at call time the operator needs yesterday's scenes back
   and needs to be told that something was recovered.
3. A new version misbehaves an hour before air; the operator reinstalls the previous version and needs the
   show files that version can read.
4. A freelancer hands over a lower-thirds look for tonight; it must go in without touching what is on air.

## 3. macOS constraints and opportunities

- **No sandbox.** The shell reads `~/Library/Application Support/CoreVideoPro/` by plain path
  (`ShellPrefs.swift:393`), so `NSOpenPanel` / `NSSavePanel` need no security-scoped bookmarks. The codebase
  already uses both (`GradeEditorWindow.swift:362-384`, `GraphicsInspector.swift:214`).
- **No zip API in Foundation.** `Compression` gives raw deflate only. C12b needs a small in-process zip
  reader/writer so the format's limits (64 MiB archive, 256 MiB expanded, 512 entries, 200x ratio rule) are
  enforced before anything is unpacked. `ditto` cannot do that.
- **Secrets live in the Keychain** (`M/StreamKeychain.swift`, `KeychainStore.swift`), not in the prefs file,
  so a Mac show file carries none by construction. Windows 1.3 states the same rule for graphics ("Sign-ins,
  feed tokens, font files and the built-in packs are never included").
- **Fonts differ.** The core maps five Windows families to Mac ones
  (`native/src/graphics/GraphicsTextCoreText.cpp:30-36`); other families must be installed or strict Program
  graphics fail (`M/ShellTestsGraphicsFonts.swift:1-9`). The file's font list has only `pack`, `windows` and
  `left-out` sources (`GraphicsShowPackage.cs`).
- **Mac conventions worth using:** a File menu, Finder double-click and drag onto the window for a registered
  document type, Reveal in Finder, and a non-modal window instead of a blocking dialog.
- **Harness isolation must hold.** Every new file path follows `ShellHarness` (`ShellPrefs.swift:14-41`) so
  tests never touch the operator's files.

## 4. Proposed Mac workflow

### C12a.1 Settings recovery (no new screen)

Every successful save first keeps the last good file as `shell-preferences.json.bak`. On launch: primary
unreadable or damaged, try `.bak`; if that fails too, load defaults. Before the first save after a failed
load, the damaged file is moved aside as `shell-preferences.damaged-<ts>.json` so nothing is destroyed. The
same rule covers `source-grades.json`. The operator sees one amber line under the title bar until dismissed,
and the line is written to the launch log and the support bundle:

```
┌──────────────────────────────────────────────────────────────────────────────┐
│ ▲ Scenes and output settings were recovered from a backup. Recent changes    │
│   may be missing. Review the studio settings before going live.              │
│                                          [ Show Files… ]  [ Dismiss ]        │
└──────────────────────────────────────────────────────────────────────────────┘
```

Difference from Windows: the damaged file is kept and a button opens the files card. A Mac operator expects
to be able to get at the file in Finder.

### C12a.2 Pre-upgrade backup and rollback

On the first launch of any version newer than the one that last ran, before any migration or save, the shell
copies `shell-preferences.json`, `source-grades.json` and `graphics/default.json` to
`<name>.pre-<version>-<yyyyMMddHHmmss>.bak` beside each, then records the version. A failed copy means
migrations wait and the next launch retries, as on Windows. Windows hard-codes the tag `pre-1.3.0`; the Mac
keys it on the running version, because the Mac will migrate more than once (the legacy keyer retirement in
DECISIONS 3 is the first). Rollback is a card, where Windows has a changelog instruction:

```
Settings › System › Show files
  Current       shell-preferences.json · saved 21:14            [ Reveal in Finder ]
  Backups       Before 1.1.0 · 2 Dec 2026 19:02 · 3 files        [ Restore… ]
                Before import · 2 Dec 2026 20:40 · graphics      [ Restore… ]
                Last good save (.bak) · 21:13                    [ Restore… ]
  [ Export Show… ]   [ Import Show… ]
```

Restore asks for confirmation, copies the current files to a "Before restore" set, swaps the files and
relaunches. It is refused while recording, streaming or in a meeting.

### C12a.3 Show file (scenes, inputs, outputs)

File › Export Show… writes one `.cvpshow` file through a save panel (default `~/Documents`), then offers
Reveal in Finder. File › Import Show…, a double-click in Finder, or a drop on the window opens a review
window. It is a separate non-modal window, so Take, the transport and the multiview stay usable while it is
open; Windows uses a blocking dialog.

```
Import Show — "Town Hall" · exported 2 Dec 2026 18:30 · Windows 1.3.0
  Scenes (6)          Wide two-shot      New           [ Add      ▾ ]
                      Panel              Same name     [ Replace  ▾ ]
  Inputs (10 slots)   3 Camera "Sony FX3" not on this Mac   [ Choose device ▾ ]
  Outputs             Stream destinations (2), keys not included   [ Replace ▾ ]
  Not carried         Recording folder · stream keys · Zoom guests · 2 text items (not on Mac yet)
  A backup of the current show is saved first. Program does not change.
                                                   [ Cancel ]  [ Import ]
```

Rules: the current show is backed up first; Program and Preview never change (imported scenes arrive in the
scene list only); a scene that is on Program can be replaced only on disk and applies at the next Take;
capture devices are matched by name, otherwise the slot arrives empty and named; Zoom participant ids,
recording folder and secrets are never carried; anything the Mac cannot show yet (route modes, source
zoom/pan, text items: clusters C3, C6) is listed under "Not carried" and kept in the imported record so a
later version can use it. Errors appear in the window and nothing is written.

### C12b `.cvpgraphics`

The same review window with a Graphics section (rows, layouts, designs: New / Same name / Same content with
Add / Replace / Skip; palette and slot settings Replace / Keep; scene ties matched by name or Drop tie).
Entry points: File menu, the Graphics tab's playlist header and row context menu (Export…), double-click and
drop. A `.cvpshow` may embed one `.cvpgraphics`, so one file moves a whole show. A replaced on-air graphic
turns amber and changes only on Update. Fonts missing on this Mac are listed by family before Import.

## 5. Behaviour that must be identical to Windows

- `.cvpgraphics` format version 1 byte rules: entry paths, limits, manifest, per-item content hashes
  (`GraphicsShowPackageHash`: keys sorted ordinally, .NET `Utf8JsonWriter` escaping), and the newer-format
  refusal. A file from either platform imports on the other with the same plan.
- Import order: verify again, check the image store, back up, stage images, one save, install designs. Never
  a trigger, never an Update, never `graphics.palette.updateOnAir`.
- Backups: `graphics/backups/before-import-<yyyyMMdd-HHmmss>.cvpgraphics` plus the `.bak`.
- Remote actions `graphics.show.export` and `graphics.show.import`: same arguments, preview by default, apply
  needs `packageSha256`, reads and writes only `graphics/exports`, never overwrites, one operation at a time.
- Every sentence in `GraphicsShowFileWords.cs` and `ProductionPreferencesNotice.cs`, including limits
  (64 rows, 32 layouts, 16 templates, 32 datasets, 32 feeds, 256 images). See decision 4 for "this PC".
- Feeds arrive disabled, without credentials, with "address needed" where the address was left out.

## 6. What must be built, by layer

| Layer | C12a | C12b |
|---|---|---|
| Shared core, Metal, Mac Zoom engine | nothing | nothing (image staging and design install use existing core commands; not verified on Mac, see 10) |
| Mac shell | `ShellPrefs.load/save` become a store with `.bak`, load status and damaged-file retention; same for `SourceGradeFile`; startup notice state on `AppModel` next to `warnings`; `PreUpgradeBackup` port called before `applyRestoredPrefs` (`AppModel.swift:1060`); Show files card in `SettingsPane.swift` "System"; `.cvpshow` writer, reader, planner and review window | Zip reader/writer; ports of the package model, export selection, import planner (633 lines of C#), file service and words; Graphics section of the review window; hooks in `GraphicsPlaylistPane.swift` |
| Packaging | Document type and exported UTI for `.cvpshow` in the Info.plist written by `scripts/make-macos-shell-bundle.sh`; File menu items in `ShellApp.swift:113-116` (shared with C18) | UTI for `.cvpgraphics` |
| Remote control | none | Unblock the two actions in `contracts/control.platforms.json`; Mac handlers |
| Contracts | New `contracts/show-file/` schema and vectors for `.cvpshow` | New package vectors: Windows-written fixture files with their expected plans, and Mac-written files |

Windows impact: C12a changes no shared code. `.cvpshow` on Windows is new Windows work (decision 1). C12b adds
contract vectors and one Windows test that reads a Mac-written file; no Windows behaviour changes.

## 7. How it is verified

- **Recovery:** shell tests that truncate, corrupt and remove the primary and the backup in each combination
  and assert the loaded values, the exact notice, the kept damaged file, and that no save overwrites a file
  that failed to load. A test that adds a field and loads an older file.
- **Pre-upgrade:** tests for copy once, never replace an earlier copy, failed copy blocks migration, restore
  round trip returns byte-identical files.
- **Show file:** round trip Mac to Mac is lossless for everything listed as carried; a Windows 1.2
  preferences fixture translated to `.cvpshow` imports with every non-carried item named.
- **`.cvpgraphics`:** conformance vectors both ways: the Mac produces the recorded plan for each
  Windows-written fixture and identical item hashes; damaged, oversized, over-ratio and newer-format files
  give the exact refusal text. Control fixtures on the branch (`control.fixtures.json:993-1049`) pass on Mac.
- **On air:** with a graphic on Program, hash the Program frame before and after an import that replaces that
  graphic; the hash must not change until Update. Same check for a scene import while that scene is on Program.
- **Needs hardware or a live session:** one real show moved PC to Mac and Mac to PC with a Windows 1.3
  machine; a reinstall of the previous Mac build followed by Restore.

## 8. Size, dependencies, order

- **C12a: M.** Recovery and pre-upgrade backup are small and shell-only; the show file and review window are
  the bulk. No dependencies. Order: recovery, then pre-upgrade backup, then the show file. The first two
  should land before C8, because C8 brings the first Mac migration (legacy keyer) and 1.3-only rows.
- **C12b: L**, larger than the inventory's M: about 1,500 lines of C# to port with byte-exact hashing, plus a
  zip implementation. Waits for #1285 to merge (format, actions, slots and ties sections). Its engine does not
  need C9; its Graphics tab entry points sit best after C9. Feed sign-in prompts after import depend on C11.
- Unblocks: authoring on Windows and operating on Mac (the reason the owner put graphics operate first), and
  C13's two show actions.

## 9. Decisions for the owner

1. **How scenes, inputs and outputs cross platforms.** (a) A neutral `.cvpshow` format in `contracts/`, Mac
   reads and writes it now, Windows gains it later; (b) the Mac only translates the two Windows JSON files,
   one way, no Windows work; (c) Mac-to-Mac only. Recommend (a), plus (b)'s translator as the PC-to-Mac path
   until Windows writes `.cvpshow`.
2. **Media in the show file.** Reference media by asset id only (ids are byte-compatible, `M/MediaBin.swift:1-5`),
   or offer "Include media files". Recommend ids only by default with an opt-in, and a missing-media list on import.
3. **Review surface.** A non-modal window (recommended, the console stays live) or a sheet as on Windows.
4. **"This PC" wording.** `GraphicsShowFileWords` says "on this PC" in two sentences. Recommend the Mac says
   "on this Mac" there and is otherwise word-for-word; the alternative is changing Windows to "this computer".
5. **Fonts across platforms.** Recommend the Mac writes the existing three font sources unchanged (no format
   bump) and import lists families this Mac cannot draw, without refusing.
6. **Backup retention.** Windows keeps every copy forever. Recommend the Mac keeps the last three pre-upgrade
   sets and the last ten before-import sets, with older ones removed only from the Show files card.
7. **Keep the damaged settings file** (a Mac addition). Recommend yes.
8. **Where the planner lives.** Port to Swift (recommended, matches how the graphics document was ported) or
   move the planner into the shared C++ core for both shells (changes Windows 1.3 code).

## 10. Not verified

- Whether Windows 1.3's reader accepts an unknown font `Source` value or a manifest written with different
  key order; settle with vectors before choosing decision 5.
- That a Swift encoder can reproduce `Utf8JsonWriter` output for every value in a real show (number
  formatting, escaping). Assumed achievable; needs the vectors.
- The core commands the import uses to stage images and install designs, and that they behave the same on
  Metal. Not traced.
- Where Windows keeps its preferences and graphics folders on disk, and how its `AtomicJsonFile` rotates the
  backup; only the callers were read.
- What Windows does to a damaged primary with no usable backup on the next save.
- Whether any Mac build already in testers' hands writes prefs fields a later build would misread.
- The proposed menu shortcuts and UTI identifiers; none exist yet and C18 owns the menu bar map.
- #1285's merge state beyond "open" (one `gh pr view` call; nothing was fetched or checked out).
- Nothing was built or run.

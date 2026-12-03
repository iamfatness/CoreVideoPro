# C13 Graphics remote control on the Mac

Date 2026-12-02. Verified read-only against `origin/main` 8c80791d and `origin/feat/graphics-operate` 8a460dff
(PR #1285, still unmerged). Nothing was built or run. Fits the approved C8 (rail, Update, slots, ties, Caption rows,
legacy retirement) and C9 (Manage, Library, import, source text) specs.
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `W/` = `native-shell/CoreVideoPro.WinUI/`,
`CT/` = `native-shell/CoreVideoPro.Control/`, `CM/` = `companion-module-corevideopro/src/`. "1.3" means the branch.

## 1. Capabilities to match

| ID | The operator must be able to | Windows 1.3 | Mac today |
|---|---|---|---|
| OPS-15..23 [GFX-51] | Run graphics from Companion, OSC or HTTP: 59 actions | Registry `CT/ControlActionRegistry.cs:174-302,360`; handlers `W/Services/StudioControlSurface.cs:432-754,818` | 0 of 59. All `blocked GFX` in `contracts/control.platforms.json`; the binder answers 422 before the surface (`M/ControlApi.swift:92-110`). Only `graphics.lowerThird.toggle/set` work (`M/ControlSurface.swift:173-176`) |
| OPS-30 (graphics part) | Light buttons from advertised fields `lowerThirdOnAir`, `autoLowerThirds` | `StudioControlSurface.cs:1215`; `CM/feedbacks.ts:15,19` | `lowerThirdOnAir` supported (`M/ControlSurface.swift:377`); `autoLowerThirds` blocked GFX |
| OPS-31 (graphics part) | Read `graphicsStrip`, `graphicsPlaylist`, `graphicsLayouts` in `/state` and `/ws`; per-row red, green, amber, held, armed tally | `CT/ControlState.cs:18-47,154-158`; built at `StudioControlSurface.cs:1265-1267`; Companion presets `CM/graphicsPresets.ts` | Not published: none of the three keys is in `M/ControlSurface.swift` `state` |
| OPS-03 (graphics part) | OSC feedback `/cvp/state/graphics/…` (counts, per-row flags, per-layout lines) | `CT/Osc/OscFeedback.cs:51-72` | Not sent: `M/ControlOscRouter.swift:40-87` emits scalar fields and inputs only |

### The 59 actions and what each waits for

"Local today" names the Mac function a handler would call. Stages: **a** = after #1285 merges, on the playout the Mac
already has; **C8 / C9 / C7 / C10 / C12b** = lands with that spec's stage; **N/A** = not applicable.

| Action | Local today (Mac) | Waits for | Stage |
|---|---|---|---|
| `graphics.playIn` | `GraphicsPlayout.show` (`M/GraphicsPlayout.swift:218`) | #1285 | a |
| `graphics.toPreview` | `cue` (`:215`) | #1285 | a |
| `graphics.playOut` | `hide` (`:97`) | #1285 | a |
| `graphics.preview.remove` | `clearCue` (`:98`) | #1285 | a |
| `graphics.playOutAll` | `clearAll` (`:101`) | #1285 | a |
| `graphics.preview.clear` | `clearCued` (`:116`) | #1285 | a |
| `graphics.strip` (read) | strip model in `M/GraphicsOperatePane.swift` | #1285 | a |
| `graphics.playlist.list` (read) | `lines()` (`M/GraphicsModel+Playlist.swift:280`) | #1285 | a |
| `graphics.playlist.hotkey.set` | `setHotkey` (`:166`) | #1285 | a |
| `graphics.playlist.clock` | `clock(rowId:action:)` (`:318`) | #1285 | a |
| `graphics.data.publish` | `publishData` (`M/GraphicsPlayout+Data.swift:75`) | #1285 | a |
| `graphics.layout.list` (read) | `document.shotLayouts` | #1285 | a |
| `graphics.layout.set` | `setLayout` (`M/GraphicsLayouts.swift:149`) | #1285 | a |
| `graphics.layout.remove` | `removeLayout` (`:161`) | #1285 | a |
| `graphics.layout.cue` | `cueLayout` (`M/GraphicsPlayout+Layouts.swift:250`) | #1285 | a |
| `graphics.layout.take` | `cueAndTakeLayout` (`:301`) | #1285 | a |
| `graphics.layout.cancel` | `cancelLayout` (`:267`) | #1285 | a |
| `graphics.instance.create` / `.update` / `.cue` / `.trigger` / `.remove` (5) | Gateway already validates the versioned JSON (`M/GraphicsGateway.swift:122-139,289`) | #1285 | a |
| `graphics.clock.control`, `graphics.program.clear` | same gateway | #1285 | a |
| `graphics.template.install` / `.remove` / `.list` (3) | same gateway | #1285; path rule in section 3 | a |
| `graphics.cut.ties` | gateway row is on the branch (`:127`) | #1285 | a |
| `graphics.row.toggle`, `graphics.graphic.toggle` (alias) | none (F-key only Shows) | C8 toggle | C8 |
| `graphics.show.next` | none | C8 step key | C8 |
| `graphics.row.update` | none | C8 Update on air | C8 |
| `graphics.palette.updateOnAir` | none | C8 palette Update | C8 |
| `graphics.playlist.slot.set`, `graphics.slots.settings.set` | none | C8 slots | C8 |
| `graphics.slots.configure`, `graphics.group.trigger` | Not in the Mac gateway table (Windows `GraphicsCommandGateway.cs:128,132`) | C8 slots; Tile names routing with C7 | C8 |
| `graphics.playlist.ties.set` | none | C8 scene ties | C8 |
| `graphics.caption.set` | no Caption row kind | C8 Caption rows | C8 |
| `graphics.authority.set` | gateway validates it, but the legacy keyer is still an authority | C8 legacy retirement ("legacy" then refused, as Windows) | C8 |
| `graphics.playlist.row.set`, `.row.remove` | `setRows` only; rules and remove-from-layouts missing | C9 row operations | C9 |
| `graphics.playlist.default` | `addDefaultRows` (Interview only; no `starterId`) | C9 starters | C9 |
| `graphics.template.select`, `graphics.image.import` | no private selection; C9 Library selection is the nearest thing | C9 Library and image import; decision 4 | C9 |
| `graphics.logo.import` | Windows applies to "the selected private logo draft" (`StudioControlSurface.cs:477`); the Mac has no draft | C10 draft; decision 4 | C10 |
| `graphics.tileNames.fixName`, `.person.set` | none | Tile names (C7) and C9 source text | C7 |
| `graphics.show.export`, `graphics.show.import` | none | C12b | C12b |
| `graphics.cue.create`, `.cue.select`, `.cue.action`, `.cue.save`, `graphics.saved.restore` (5) | none | Owner decision 3: cue rack and cue workspace not built | N/A |
| `graphics.studio.assign` | none | Windows always refuses it (retired in 1.3); decision 5 | refuse |
| `automation.lowerThirds.set` | none | Owner decision 11 | N/A |
| `graphics.automation.configure`, `.control` | gateway validates them; no Mac screen shows or disarms rules | Decision 2 | N/A proposed |

Totals: a 28, C8 12, C9 5, C10 1, C7 2, C12b 2, not applicable 6 decided + 2 proposed, refuse 1 = 59.

## 2. Operator jobs

1. A producer on a Stream Deck (Companion) shows, hides, cues and updates lower thirds while the Mac operator cuts.
2. A show-control system fires a shot layout or "hide all graphics" over OSC at a cue point.
3. A script publishes scores to an on-air table, or imports tonight's show graphics, over HTTP.
4. Every button is red, green or amber from what is truly on Program, so nobody presses blind.

## 3. macOS constraints and opportunities

- **No platform limit on the transport.** HTTP, WebSocket and OSC listeners already run on the Mac
  (`M/ControlHttpServer.swift`, `M/ControlOscServer.swift`); loopback needs no token, a LAN bind refuses to start
  without `COREVIDEO_CONTROL_TOKEN` (`ControlHttpServer.swift:8,72`). No new listener.
- **Files-and-folders consent.** The app is not sandboxed (`scripts/macos-shell.entitlements`, per C9), but macOS still
  asks before a process first reads Desktop, Documents, Downloads or a removable volume. A remote action that names a
  path there (`graphics.image.import`, `graphics.logo.import`, `graphics.template.install` with `packagePath`) could
  raise a system prompt on the operator's screen mid-show, or fail silently when nobody answers. From Apple platform
  knowledge, not tested. Windows 1.3 already confines `graphics.show.import/export` to the graphics folder's `exports`.
- **OSC feedback targets are capped at 16** on the Mac (`ControlOscServer.swift:18`); Windows is unbounded. Per-row
  lines multiply datagrams (7 per row), so the cap matters more once graphics feedback is on.
- **Opportunity.** Remote handlers call the same model functions as the rail, so a remote refusal can show in the
  rail footer the Mac operator is already watching.

## 4. Proposed Mac workflow

There is no new screen. The remote surface is common to both platforms, so the design rule is: **a remote action does
exactly what the Mac's own button does, and becomes available in the same change that ships that button.** Each action
is unblocked by flipping its row in `control.platforms.json` at the stage in section 1, never ahead of the local feature.

What the Mac operator sees when someone else drives graphics:

```
ON AIR strip (C8)                              Companion page (built from /state)
● Jordan Wallace · Host   0:42  [Hide]         [Guest F1 ] red      toggle
  edits not on air            [Update]         [Guest upd] amber    update
○ Sponsor card · cued   [Show]     [×]         [Sponsor  ] green    cued
Remote: could not show Title: design changed   [Interview ⇧F1]      layout
```

- A remote Show, Hide, Cue or Update moves the same chips as a local one; nothing marks the row as "remote".
- A refused remote action appears in the rail footer for 6 s prefixed "Remote:", in Windows' words. The caller gets the
  same text in the HTTP 422 body or the OSC reply.
- Remote actions never ask. `graphics.playOutAll` hides at once; the "Hide all graphics?" question is for the keyboard
  and pointer only (Windows registry comment, `ControlActionRegistry.cs:290`).
- Hotkey strings stay "F1".."F12" and "Shift+F1" in replies and feedback; the fn and Cmd differences of C8 are local.
- Not-applicable ids keep answering 422 with the reason, and are absent from `GET /manifest`, so Companion never offers
  a button the Mac cannot honour.

Difference from Windows: only the "Remote:" footer line, which is a Mac addition (decision 6), and the path rule
(decision 3).

## 5. Behaviour that must be identical to Windows

- **Ids, OSC addresses, parameters and order**: generated from `contracts/control.manifest.json`; never hand-written.
- **Results.** Success, failure text and data shape per action, including: unknown row refused; `graphics.row.update`
  on an up-to-date row succeeds and changes nothing; `graphics.playOut` accepts an instance id as its only argument
  (`StudioControlSurface.cs:639-643`); `graphics.playlist.default` refused when rows exist; `graphics.playlist.hotkey.set`
  moves a key from another row; `graphics.authority.set` refuses "legacy".
- **Read replies.** `graphics.strip` (`onProgram`, `onPreview`, `auto`, `automationMode`, `automationArmed`),
  `graphics.playlist.list`, `graphics.layout.list`: same JSON keys.
- **State and feedback.** `graphicsStrip`, `graphicsPlaylist` rows (`id, kind, name, hotkey, playOutAfterMs, onProgram,
  onPreview, updatePending, slot, held, tieMode, tieSceneIds, armed`) and `graphicsLayouts` (`id, name, sceneId,
  hotkey`), always present, empty with no core. OSC lines and their order as `OscFeedback.cs:51-72`.
  `lowerThirdOnAir` means the Guest row is on Program once C8 retires the keyer (Windows `GraphicsLowerThirdOnAir`).
- **On air.** A remote action goes through the same playout path as the rail, so slots, ties, capacity and Update
  behave as C8 specifies. Tally comes from core instance truth, never from the request.

## 6. What must be built, by layer

- **Shared core, Metal, Mac Zoom engine, packaging.** Nothing.
- **Contracts.** `control.platforms.json`: flip rows per stage; mark the not-applicable rows with reasons;
  `autoLowerThirds` field to `notApplicable`. Regenerate `M/ControlManifest.generated.swift` (`contracts/generate.mjs`).
  Add graphics cases to `contracts/control.fixtures.json` (router level; 1.3 has 7 graphics cases at `:694-850`) and
  graphics sections to `contracts/control.action-vectors.json` for result texts, run by C# and Swift. **Additive
  Windows test work; no Windows product change** unless decision 3 is extended to Windows.
- **Mac shell, actions.** A new `M/ControlSurface+Graphics.swift` beside the existing `+Production`, `+Scenes` files:
  one `case` per id calling the functions in section 1; raw ids forward the `request` string to
  `GraphicsGateway.invoke(_:request:)`. Add `graphics.slots.configure` and `graphics.group.trigger` to
  `GraphicsCommandRequest.parameters` with C8's slots stage.
- **Mac shell, state.** `graphicsStrip`, `graphicsPlaylist`, `graphicsLayouts` in `M/ControlSurface.swift` `state`,
  projected in `M/ControlStateProjection.swift`; include tally flags in the push key (`ControlStateProjection.key`,
  `:47`) and exclude the air clock so `/ws` does not push every second.
- **Mac shell, OSC.** Graphics lines in `ControlOscFeedback` (`M/ControlOscRouter.swift:40`).
- **Mac shell, rail.** The "Remote:" footer line (needs the C8 rail).
- **Companion.** No module code change: presets already build from state (`CM/graphicsPresets.ts`). Re-record
  `CM/fixtures/mac-control.json`, update `CM/mac.test.ts` (count 50, `autoLowerThirds` note) and the README macOS table.

## 7. How it is verified

- **Catalog.** The existing test that every supported id has a dispatcher case, and that every unavailable id answers
  422 with its reason (`M/ControlApiTests.swift:143-152`), updated each stage.
- **Same answers.** Shared router fixtures and action vectors pass in C# and Swift for every unblocked id, HTTP and OSC.
- **State.** Golden `/state` graphics section and OSC feedback lines against a scripted core snapshot, equal to the
  Windows fixture (`control.fixtures.json` `osc` section, `:1410`).
- **Pixels on Program.** Headless core driven only through the Mac control API, Program read back: `graphics.playIn`
  puts the plate up; `graphics.row.update` changes text with no entrance frame; `graphics.playOutAll` leaves no
  graphics pixels; `graphics.layout.take` brings scene and graphics on one Take; a refused action changes no pixel.
- **Untrusted input.** Oversize, deep or malformed `request`, `rowJson`, `layoutJson`; paths outside the allowed folder.
- **Needs hardware and a person.** Companion on a Stream Deck against a signed Mac build in a rehearsal meeting: tally
  colours, the generated per-row presets, and OSC feedback to a second device.

## 8. Size, dependencies, order

**M overall**, in slices that each ride another spec's stage: handlers are thin, the cost is fixtures and tests.

- **C13a (S-M):** the 28 stage-a actions plus state, OSC feedback and Companion fixture. Waits only for #1285 merged
  and the Mac build green. Gives Companion graphics buttons before the rail exists.
- **C13b (S):** the 12 C8 actions, one or two per C8 stage, plus the "Remote:" line.
- **C13c (S):** the 5 C9 actions; then C7 (2), C12b (2), C10 (1) as those land.
- Contract-only, any time: not-applicable rows and `autoLowerThirds`.

Unblocks: Companion and OSC graphics on the Mac; the control-API pixel checks C8 and C9 rely on for their own evidence.

## 9. Decisions for the owner

1. **When stage-a actions ship.** (a) Right after #1285, on today's Mac playout, so remote equals the Mac's own buttons
   at every moment [recommended]; note that until C8's slots stage a second lower third stacks instead of replacing.
   (b) Hold all graphics remote until C8 is complete.
2. **Graphics rules (`graphics.automation.configure/control`).** Decision 11 names auto lower thirds; these two arm the
   same native rules. (a) Not applicable with Set & Forget; the strip still reports `auto` and `automationArmed` from
   the core [recommended: the Mac has no screen to see or disarm an armed rule]. (b) Support as raw pass-through.
3. **Paths in remote imports.** (a) On the Mac, `image.import`, `logo.import` and `template.install` `packagePath`
   accept only files inside the app's graphics folder (an `imports` folder beside `exports`), others refused with the
   show-import wording [recommended]; ask before filing the same hardening for Windows. (b) Any readable path, as Windows.
4. **Actions that target Windows' private workspace.** (a) `template.select` and `image.import` select the look in C9's
   Library (nothing reaches air, as on Windows); `logo.import` waits for C10's draft [recommended]. (b) All three wait
   for C10. (c) `logo.import` applies to the row selected in Manage.
5. **`graphics.studio.assign`.** (a) Supported and always refused with Windows' retired text, so a Windows-built button
   explains itself [recommended]. (b) Not applicable.
6. **"Remote:" footer line.** (a) Show remote refusals in the rail footer [recommended]. (b) Caller only, as Windows.
7. **OSC feedback target cap.** (a) Keep 16 and document it [recommended]. (b) Match Windows (unbounded).

## 10. Routing

Per `ROUTING.md`. The final whole-branch review is fable.

| Work package | Layer | Implementer | Reviewer | Why |
|---|---|---|---|---|
| Platform rows, not-applicable reasons, regenerated catalog, Companion fixture, test counts, README table | contracts | haiku | sonnet | Mechanical contract edits |
| Router fixtures and action vectors for graphics, plus the C# tests that run them | contracts, Windows tests | sonnet | sonnet | Transcribing existing Windows answers into shared fixtures |
| Stage-a playlist and layout handlers (17 ids) | Mac shell remote | sonnet | opus | Thin wiring from a precise plan, but every call changes Program or Preview |
| Raw pass-through ids to the gateway (11, later 2 more) | Mac shell remote | sonnet | opus | Network input straight into core commands; size and shape limits must hold |
| Path-taking ids: template install by path, image and logo import, show export and import | Mac shell remote | opus | opus, plus a fable pass before release | Untrusted file paths arriving through a network listener |
| `graphicsStrip` / `graphicsPlaylist` / `graphicsLayouts` projection and push key | Mac shell state | sonnet | sonnet | Port of Windows projection against a golden fixture |
| OSC graphics feedback lines | Mac shell OSC | sonnet | sonnet | Port with shared fixtures; no socket change |
| C8, C9, C7, C12b follow-on ids as their features land | Mac shell remote | sonnet | opus | Same wiring; reviewer checks Update and slot semantics on air |
| "Remote:" rail footer line | Mac shell screen | sonnet | sonnet | Small view change with a snapshot test |
| Program read-back runs through the control API | verification | opus | none (controller reviews results) | Evidence run on a quiet Mac |

## 11. Not verified

- Nothing was built or run; #1285 is unmerged, so every line number on the branch may move.
- That the files-and-folders prompt appears for this unsandboxed app on a remote-triggered read (Apple behaviour from
  memory, not tested), and whether the control API already limits `packagePath` in the Mac gateway.
- That the existing Mac functions in section 1 return Windows' exact refusal texts; the vectors will show the gaps.
- How Windows builds the playlist and strip JSON in detail (`PlaylistJson`, `ControlStrip`), and whether `graphics.strip`
  on the Mac can report `auto` chips today.
- Whether the shared OSC fixture covers every graphics line or only the counts (`control.fixtures.json:2003` was the
  only line checked).
- Whether raw `graphics.instance.*` calls from a remote can confuse the Mac playout's own row-to-instance bookkeeping;
  Windows allows the same calls, the Mac interaction was not traced.
- Whether decision 11 was meant to cover all of OPS-21 (the inventory lists the whole row as out of scope); decision 2
  asks.
- The 1.3 Windows behaviour of `graphics.template.select` after the cue workspace's retirement from operator UI
  (the handler is still live at `StudioControlSurface.cs:432`).

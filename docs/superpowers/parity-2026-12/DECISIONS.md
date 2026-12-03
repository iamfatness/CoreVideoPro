# Owner decisions on the inventory (2026-12-02)
1. macOS minimum: RAISE to 14.2.
2. Graphics order: operate + playlist + import first; Designer/Builder last.
3. Legacy graphics (keyer, cue rack, cue workspace): do NOT build; retire Mac legacy keyer when the new rail lands, with migration.
4. NDI graphics key: IN scope, after the Program buffer.
5. view.setMode: NOT APPLICABLE on Mac (no view modes).
6. Jump-to-edit: Mac right-click menus + Edit/Back now; remote ui.edit.* later.
7. GPU limits: WARN by chip class, do not refuse.
8. Network ingest: SRT, RTMP and NDI receive ALL TOGETHER as one piece of work (owner chose against the recommended split).
9. Crash/update: crash-report offer + log retention NOW; update check when a feed exists.
10. Uninstall: a SEPARATE UNINSTALLER APP shipped in the installer package (owner chose against in-app action).
11. Auto lower-thirds remote actions: NOT APPLICABLE (with Set & Forget).
13. Media audition: AUDIBLE on the monitor/cue output only, never Program.
12. Capture cards (which card for a bench test): still open, asked in chat.

## C06 scene builder spec: APPROVED 2026-12-02 22:55, all recommendations
Undo in Edit menu/Cmd-Z + toolbar; ship one open-licence bold sans for Text; sliders + drag/pinch framing; Windows' six starters + keep Picture in picture; keep Mac's three seeded scenes; fix the routes+wall warning on both platforms; undo per scene, cleared on cueing another scene, never across Take.

## C16 audio/media spec: APPROVED 2026-12-02 22:58
System audio EXCLUDES the Zoom app (and our own processes) — deliberate difference from Windows. Audition still plays when Monitor is off; audition sound ON by default; lip sync = slider applying live. Taken as recommended (procedural): split C16a now / C16b after a 2-day signed-build spike; permission-prompt fallback decided with spike evidence. Two Windows defects (audition leak, lip sync on non-guest strips): ask owner before filing.

## C12 show portability spec: APPROVED 2026-12-02 22:59
Neutral .cvpshow shared by both apps (NEW WINDOWS WORK; interim one-way Mac import of Windows files); media optional, off by default; import review in a separate non-modal window; keep last 3 pre-upgrade and last 10 pre-import backups. Taken as recommended: "this Mac" wording; keep three font sources and list unavailable families; keep the damaged settings file aside; port the planner to Swift (no shared-core move).

## C15 stream options spec: APPROVED 2026-12-02 23:00
Build a REAL independent stream size (core + Metal, Windows follow-up); 60 fps stream picker NOW gated on GPU-direct, no delivery claim until the buffer (this REVERSES the 2026-11-22 "no 60 fps picker" ruling, whose condition — GPU-direct encode — is now met); patch ffmpeg for HLS https cert check, warn meanwhile; same seven presets. Taken as recommended: chip-class advisory bands are provisional until measured; H.265 without Enhanced RTMP gets an inline hint and the Windows refusal.

## C03 Zoom screen share spec: APPROVED 2026-12-02 23:01
Owner CONFIRMS share-on-air does not work on Windows either -> fix the shared core for BOTH platforms. When the share stops while on Program: HOLD THE LAST PICTURE until the operator changes the scene (owner chose against "hold then empty"). Share starts: one-click cue-to-Preview button, never auto-Take. Spotlight target: not applicable; real Zoom-spotlight follow is a future feature. Taken as recommended: share computer audio out of scope here, tracked under audio.

## C08 graphics operate spec: APPROVED 2026-12-02 23:02
Rail = Studio right column switches Graphics | Room with always-visible ON AIR strip, plus pop-out Graphics window. Cue = Cmd+F-key. F-keys: fn badges + settings link AND a second no-fn shortcut set. Hide-all confirm inline in the rail (never blocks Take). Taken as recommended: Cmd+U for Update on air; keep footer L3 button as a Guest-row toggle; port the step key as Option+Space; one-time migration summary shown; shared decision vectors for both shells (adds Windows test work). Build waits for PR #1285.

## Parity principle (owner, 2026-12-02)
"Capability and features need to be matched but the actual workflow needs to make sense for the operator and within OS limitations. This is why I went native so I can serve each platform how it is needed."

## C05 browser sources spec: APPROVED 2026-12-02 23:08
Private WebKit occlusion call with ScreenCaptureKit fallback; web pages saved across restart on BOTH platforms (new Windows follow-up; Mac first); UI name "Web page"; no interim overlay card before the C8 rail. Taken as recommended: key over a Tiles scene matched to Windows now and fixed on both as a separate issue; page audio and clicking the page out of scope, tracked cross-platform.

## C04 network ingest spec: APPROVED 2026-12-02 23:09
One "Network sources" list; remembered across relaunch (passphrase in Keychain); NDI runtime from the operator's NDI Tools install (not bundled); allow 16 of each, publish the measured 60 fps number, warn above it, never refuse. Taken as recommended: allow removing the last source; hardware decode on by default if measurement shows it helps, software fallback.

## C18 context menus spec: APPROVED 2026-12-02 23:10
Unavailable items dimmed with the reason; Remove confirms in a non-blocking popover; Cmd+1..9 switch tabs; Back = Cmd+[ only. Taken as recommended: "split" surfaced as the multiview layout-mode menu only; Edit processing brings the mixer pop-out forward when open; shared menu vectors with Windows for C18b only; ask before filing the unused Windows split preference.

## C09 graphics playlist/library spec: APPROVED 2026-12-02 23:11
Add rows through a look picker now; BUILD Sources graphics columns + field mapping (reverses the earlier Mac "out of scope" ruling); whole-show pack switch in the header; saved cues from Windows files shown read-only with "Add as row". Taken as recommended: Cmd-Z for playlist edits with remove still confirming; accept HEIC/TIFF converted to PNG; register .cvgraphics with Finder; source text editable from both the Sources row and the rail's EDIT. Waits for C8 / PR #1285.

## C03 addition (owner, 2026-12-02 23:12)
"The screenshare issue needs to be fixed on windows and CoreVideo Edge." Scope of C03 now covers Mac, the Windows shell, and CoreVideo Edge (repo iamfatness/CoreVideoEdge, Windows, feeds Pro over NDI/SRT; not cloned locally).

## C16a addition (2026-12-02 23:15)
Audition safety rule NARROWED: silent only when the monitor device is a loopback device or is itself captured as a source. One interface for mic + headphones is audible.

## C19 supportability spec: APPROVED 2026-12-02 23:15
Upload-only ingest key BAKED into the Mac release (reverses "nothing baked in"; Windows unchanged unless owner says); guest names and meeting IDs STRIPPED from uploads; upload HELD while a stream is live. Taken as recommended: independent fable privacy review after opus fixes (gating); keep one previous session of logs, 8 MiB cap; memory pressure / recording-disk free / thermal state readouts; archive dSYMs per release; update check links only and waits for a feed.

## C10 graphics authoring spec: APPROVED 2026-12-02 23:16
Designer in its own window; Builder folded into "New Graphic" (look picker -> fill in -> play in/out -> save); first release = Colours + New Graphic (stages A+B), Designer layout/content/motion follow; live inspector controls with Undo AND Redo. Taken as recommended: add "Pick from Screen" beside "Pick from Program"; our colour popover plus the macOS Colors window; SVG rasteriser bundled in the Mac shell; text editing in the inspector first, in-place later; layer copy/paste between designs later.

## C20 install lifecycle spec: APPROVED 2026-12-02 23:17
Minimum macOS 14.2 for all releases including 1.0.0 (drop 13.0-14.1); uninstaller keeps shows/settings unless a box is ticked (which also resets privacy grants); one-time skippable permissions checklist, also in Settings; older installer over newer app REFUSED. Taken as recommended: uninstaller lives in /Library/Application Support/CoreVideo Pro/, reached from the app menu and Settings; one admin password prompt, no helper left installed; bump the camera extension version now. FINDING to fix regardless: native core is stamped minos 26.5 (no deployment target set) -> pin to 14.2 with a release gate.

## C14 NDI spec: APPROVED 2026-12-02 23:18
NDI frame rate: OFFER 60 NOW (owner chose against the recommendation to hold at 30). Controller note: until the buffer feeds NDI per frame the Mac delivers 30 unique pictures; the UI must say so plainly next to the 60 choice (CLAUDE.md: repeated output must not conceal missed rendering). Key preview in the Graphics rail and pop-out (collapsible). Taken as recommended: Mac "NDI key" status line; no matte view now; ndiOutputOn = selection; CPU un-premultiply first. Also to fix: no NSLocalNetworkUsageDescription exists.

## C07 tile names spec: APPROVED 2026-12-02 23:18
Interim "Name each tile" ON now, converted when smart names land; Fix name inline and non-blocking. Taken as recommended: scene.tiles.names.set with 1.2 meaning meanwhile; People list under the Tile names row; remote Tiles edits shown on the Studio status line; migration notice folded into C8's summary; interim style = core default in brand colours.

## C12a plan rulings (controller, from owner decisions)
Backups: auto-keep last 3 pre-upgrade and last 10 pre-import (owner decision wins over the plan's "never delete"). .cvpshow in C12a is JSON with a missing-media list; "include media files" arrives with the zip container in C12b (told owner). New operator sentences need the owner's read before merge.

## C13 graphics remote control spec: APPROVED 2026-12-02 23:20
Ship the 28 actions as soon as #1285 is on main (stacking lower thirds until C8 slots); remote import confined to the app's graphics folder. Taken as recommended: graphics.automation.* not applicable; template.select and image.import map to the C9 Library, logo.import waits for C10; graphics.studio.assign supported but always refused with Windows' text; "Remote:" footer line in the rail; OSC feedback target cap stays 16.

## C11 remote data feeds spec: APPROVED 2026-12-02 23:20
ALLOW LAN (private-address) feeds on BOTH platforms (owner chose against the recommended refusal; this CHANGES WINDOWS and weakens the DNS-rebinding/SSRF rule — the spec must restate the protection: resolve once, pin and show the address, token only to the pinned address; get a security review before it ships). "Check Now" preview before enabling. Taken as recommended: own vetted Network.framework connection after a one-day spike; Data segment in the Graphics tab; token on this Mac only (no iCloud Keychain); one-line "reaches Program unreviewed" note on Live follow.

ALL 17 SPECS APPROVED as of 2026-12-02 23:20.

## 2026-12-03 (owner answers, morning)
- 50 fps: leave it off on the Mac until a real 50 Hz Program clock exists (the render loop is fixed 60 Hz on both platforms). Windows defect to be filed.
- File all follow-up defects as `backlog` issues.
- Lid-close sleep test: not now; proceed on the measured battery-sleep result (Outcome A); lid-close check at release qualification.
- Keep the Mac awake while work runs (renew the hold while agents/builds run, drop when idle).
- Stream status word: "dropped N".
- 10 -> 16 slot migration: confirmed as built.
- Audition silent on Dante/AVB: acceptable for 1.0.0, dimmed with a sentence.
- No capture hardware: capture proven by synthetic devices only; say so in release notes.

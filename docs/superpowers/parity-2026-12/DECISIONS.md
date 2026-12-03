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

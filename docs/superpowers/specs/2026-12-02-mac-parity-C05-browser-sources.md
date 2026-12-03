# C5 Browser sources and web graphics on the Mac

Refs checked read-only: `origin/main` 8c80791d (Mac, Windows 1.2), `origin/feat/graphics-operate` 8a460dff (Windows 1.3,
PR #1285). Shorthands: `W/` = `native-shell/CoreVideoPro.WinUI/`, `MC/` = `native-shell/CoreVideoPro.MediaCore/`,
`M/` = `mac-shell/Sources/CoreVideoProShell/`, `N/` = `native/src/`.

This cluster already has a design and a measured spike on `main`: `docs/superpowers/specs/2026-11-15-mac-outputs-ingest-browser-design.md`
§5.3 and the Phase 4 plan and outcomes (`docs/superpowers/plans/2026-11-22-mac-outputs-ingest-browser-phase4*.md`, Tasks 12-16,
rows B-1 to B-4). None of Tasks 12-16 was built: the host on `main` and on `origin/mac-outputs-phase4*` has no occlusion
fix. This spec keeps that engineering design, updates it for 1.3 (Web page rows replace the overlay card) and for the
owner's "no legacy graphics" ruling, and designs the Mac workflow.

## 1. Capabilities to match

| ID | Operator must be able to | Windows | Mac today |
|---|---|---|---|
| IO-9 / STU-32 | Add a web page (URL, size) as a live source; assign it to a show input or scene layer; reload; remove | `W/Views/SourcesInputsPage.xaml:63-81`, `W/ViewModels/StudioViewModel.cs:7235-7285` (three sizes, 30 fps, bare host gets `https://`); host `native/browser-host/main.cpp`; core `N/modules/BrowserSourceHostAdapter.cpp` | Missing. `M/Overlays.swift:373-377` says "Unavailable on macOS"; `M/SourcesWorkspace.swift:10-12` has no web type. `M/ControlSourceId.swift:49` already labels a `browser:` slot "Browser" |
| IO-10 / GFX-25 (1.2) | Key one page over Program as a downstream key, independent of the scene; stage it on Preview | `W/Services/BrowserOverlayProgramService.cs` (one full-canvas top route per keyed id) | Missing |
| GFX-25 (1.3) | Add a **Web page row** to the graphics playlist; Cue, Show, Hide it from the rail and its F-key; one page on air at a time; Reload from the row | `MC/Services/GraphicsPlayoutService.NonInstance.cs` (`IBrowserOverlayAir`), `W/Controls/GraphicsPlayoutControl.NonInstance.cs:27-73`, `MC/Models/GraphicsPlaylist.cs:17,62` | Missing. `M/GraphicsDocument.swift:38` lists five kinds; no `webPage` |
| OPS-29 | Remote `browser.add`, `browser.remove`, `browser.reload` | `contracts/control.manifest.json:1620-1672` | `contracts/control.platforms.json:121-123` blocked on BRW |

Existing Mac pieces: `native/browser-host/main-macos.mm` (319 lines, WKWebView, snapshot capture, same shared-memory
segment as Windows); CMake target `native/CMakeLists.txt:549-557`; POSIX spawn and mapping in the adapter (`:624-673`,
`:811-833`). Not built (`scripts/release-macos.sh:181-191`), not bundled (`scripts/make-macos-shell-bundle.sh:181-183`).

## 2. Operator jobs

1. A scoreboard, countdown or chat widget from a web graphics tool sits over Program for part of the show and comes off cleanly.
2. A web page (slides, a dashboard, a venue's signage URL) fills a box in a scene like any camera.
3. The page goes stale or the tool restarts mid-show; the operator reloads it without touching what is on air.
4. A Companion button adds or reloads a page.

## 3. macOS constraints and opportunities

- **A hidden WKWebView does not paint.** Measured (outcomes row B-1): off-screen, the current host publishes 40-57
  fully transparent frames per second and calls that healthy. The public `inactiveSchedulingPolicy = .none` (macOS 14)
  does not fix it. The private `-[WKWebView _setWindowOcclusionDetectionEnabled:NO]` fixes it (60 page paints/s at
  640x360). Developer ID distribution permits private API; an OS update could break it. The public fallback is
  ScreenCaptureKit capture of the host's own window, which needs the Screen Recording grant.
- **Capture rate.** `takeSnapshotWithConfiguration:` is the supported way to read WKWebView pixels (the view renders
  out of process). The rate at 1080p is unmeasured. Windows reaches about 28 fps and delivers nothing for a static page
  (`docs/reference/browser-sources.md`), so the bar is "30 fps at 1080p for a moving page".
- **Plain http.** Graphics tools often serve `http://`. Measured (B-2): LAN and localhost `http://` load with no plist
  keys; public `http://` needs `NSAllowsArbitraryLoadsInWebContent`. So the host must be a helper **bundle** with an
  Info.plist, not a bare executable.
- **Local Network prompt.** Unmeasured on a clean account (B-3): which app the prompt names is unknown.
- **Signing.** Helper signed with Developer ID and hardened runtime, no JIT or library-validation entitlements (WebKit's
  JIT runs in Apple's own WebContent process). Signing library: `scripts/macos-sign-lib.sh`.
- **Shared memory name.** 31-character limit on macOS; the host already checks it (`shmNameFitsPlatformLimit`).
- **Opportunities.** Drag a URL from Safari's address bar or an `.html` file from Finder; paste; `NSOpenPanel` for local
  pages; no runtime to install (WebKit is in the OS, unlike WebView2).

Sources: the Phase 4 outcomes rows above (measured on this project); Apple documentation for `WKWebView`,
`WKSnapshotConfiguration`, App Transport Security keys and ScreenCaptureKit (not re-fetched for this spec).

## 4. Proposed Mac workflow

**One list of web pages, two ways to use one.** A web page is a source. The operator adds it once and then either
routes it into a scene (Sources) or plays it as a graphic (the C8 rail). Windows 1.3 has two add points that create the
same thing; the Mac has the same two, but both open the same sheet.

**Add.** Sources tab: the add control gains **Web Page…**. Graphics tab (Manage): **Add ▸ Web page…**, which also
offers "existing web page with no row yet", as Windows does. Dropping a URL or an `.html` file on the Sources table or
the playlist opens the sheet prefilled. File ▸ **New Web Page Source…** in the menu bar.

```
┌ Add Web Page ─────────────────────────────────────────┐
│ URL   [https://tool.example/overlay?show=12        ]  │
│       [Choose File…]   a bare host gets https://      │
│ Name  [Scoreboard                                  ]  │
│ Size  (•) 1920×1080 full-canvas  ( ) 1280×720         │
│       ( ) 960×540 widget                              │
│ Transparent areas of the page show Program through.   │
│ Pages are silent and cannot be clicked.               │
│                                   [Cancel]  [Add]     │
└───────────────────────────────────────────────────────┘
```

Return adds. A refusal (empty or malformed URL, core not running) shows in the sheet, in the Windows words, and the
sheet stays open.

**In Sources.** The page appears as type **Web page** in its own "Web" picker group, with the row status the core
reports: Starting, Live (measured fps), Restarting in N s, or Stopped with the host's sentence. The source inspector
(`M/SourceInspector.swift`) shows URL, size, **Reload** (Cmd+R while the row is selected) and **Remove**. Remove asks
first when the page is on Program or cued.

**On air as a graphic (after C8).** A Web page row sits in the rail like any other row: F-key toggles, Cmd+F-key cues,
Hide all includes it. The thumbnail box reads WEB. The EDIT area shows the page name, Reload, and "Web page: no longer
available" if the source is gone. Showing a second page takes the first off (Windows rule).

```
│ F4 ▣ Web page · Scoreboard        Free │
│      Live 30 fps          [Cue] [Show] │
```

**Errors.** Never an alert. A page that fails to load, a host that crashes and the five-failure give-up all read on
the source row and on the rail row, with Reload beside the message; Reload clears give-up. While a host restarts, the
last frame holds 2 s and then the layer goes empty (core behaviour, shared).

**Differences from Windows, and why.**
- A sheet with a name field and file picker instead of an inline URL box: a Mac operator expects drag, paste and
  Choose File, and a named source reads better in the rail than a URL.
- "Web page" in the UI everywhere; Windows 1.2 says "browser source". Remote ids keep `browser.*`.
- No interim "Browser overlays (DSK)" card. Windows 1.3 retired it and the owner ruled out legacy graphics (decision 3).
  Until C8 lands, an operator can still overlay a page by routing it as the top layer of a scene.
- Web pages are re-created after a core restart and (if the owner agrees, section 9) after an app restart. Windows does
  neither today.

## 5. Behaviour that must be identical to Windows

- Wire: `browser-add {url,width,height,fps}`, `browser-remove`, `browser-reload {browserId}`; ids `browser:<n>`; frames
  keyed `capture:browser:<n>`; `browserSources` snapshot node; URL rules (http, https, file, data; no quotes or spaces).
- Sizes 1920x1080, 1280x720, 960x540 at 30 fps. The `bg` query parameter is stripped when a page is added as a graphic
  (`NormalizeBrowserOverlayUrl`).
- Key semantics: the on-air page is one full-canvas, fit, top-most capture route appended to the scene's routes, id
  `<sceneId>-browser-key-<n>`; removing the key never removes an authored layer. One key on Program, one on Preview.
  Show from Preview consumes the cue. The key does not ride Take unless cued.
- Row rules: one Web page row per source; no slot ("Free"), no scene ties, no duplicate, no Shot Layout membership.
  Refusal text from `GraphicsPlayoutService.NonInstance.cs` verbatim, including "Caption rows have no Preview stage…"
  and "Two Web page rows use the same browser source…".
- Supervision: restart ladder 5, 10, 20, 40, 60 s, give up after 5, Reload resets (`N/modules/BrowserHostRestartPolicy.h`).
- No page audio. No interaction. Popups and downloads blocked. Real alpha.
- Show file: `kind: "webPage"`, `browserSourceId`, written exactly as Windows writes them.
- Support bundle and `/snapshot` redact the page URL's credentials (Mac test already exists: `M/ControlApiTests.swift:498-519`).

## 6. What must be built, by layer

- **Browser host** (`native/browser-host/main-macos.mm`): keep painting off-screen (one function wrapping the private
  call, with a test that reads real pixels); stop counting transparent frames as published; obey `reload` on stdin
  (today it reads and discards); `loadFileURL:` for local files; deny popups, cancel downloads, require a gesture for
  all media so the page is silent; App Nap off; Windows' `--dump-bmp` self-test flags; exit codes 0/2/4/5/6.
- **Shared core** (`N/modules/BrowserSourceHostAdapter.cpp`, POSIX branches only): reap a dead host (`:504-531` is
  Windows-only, so a dead Mac host is never noticed); close the pipe and signal on Remove and Reload (`:756-759` only
  nulls fields, so the host leaks); kill a spawn-race orphan (`:583-591`); resolve the host inside the app bundle
  (`:57-69` returns empty without the env var); keep host output off the core's stdout. `N/modules/BrowserHostExitMessage.h`
  gains Mac sentences. **Windows impact:** none intended; the header is shared, so code 3 keeps the WebView2 sentence
  and the Windows suite must stay green.
- **Metal**: settle premultiplied versus straight alpha for a capture BGRA frame. The segment is premultiplied
  (`N/modules/BrowserSourceShm.h:12`); Metal's content pipeline blends straight (`N/compositor/MetalCompositorAdapter.mm:528-531`).
  Decided by the pixel test in section 7; the fix is either a premultiplied draw for browser frames or an un-premultiply
  in the host.
- **Mac Zoom engine**: nothing.
- **Mac shell**: `SourceType.webPage` and a "Web" picker group (`M/SourcesWorkspace.swift`); add sheet, drag and paste;
  inspector section; a web-page list model that re-sends `browser-add` on every core generation and re-keys by URL when
  the core hands out a new id; a Swift twin of `ApplyKeyState` in the route builder; `webPage` in `M/GraphicsDocument.swift`
  kinds and a `BrowserAir` equivalent in `M/GraphicsPlayout.swift`; remove the "Unavailable" card.
- **Packaging**: build the target in `scripts/release-macos.sh` (`-DCOREVIDEO_WITH_BROWSER_HOST=ON`, add to `--target`);
  wrap as `Contents/Helpers/CoreVideo Browser Host.app` (`LSUIElement`, `NSAllowsArbitraryLoadsInWebContent`,
  `NSAllowsLocalNetworking`, a local-network usage string) in `scripts/make-macos-shell-bundle.sh`; new entitlements
  file; sign and notarize with the rest.
- **Remote and contracts**: `browser.*` to `supported` in `contracts/control.platforms.json`; regenerate
  `M/ControlManifest.generated.swift`; implement in `M/ControlSurface+Inputs.swift`. The manifest description says
  "WebView2 host process"; make it platform-neutral (**shared text change**, regenerates the Windows manifest too).
  `CHANGELOG.md:66` drops the "Not yet" line.

## 7. How it is verified

- **Host pixels.** Run the helper standalone against a page that animates a known colour: the dumped frame must carry
  the colour (not alpha 0) and the paint rate must be reported. This is the test the current host fails.
- **Alpha on Program.** A page with a 50% white box over a known Program colour: Program readback (`programFullBgra`)
  equals the blended value within tolerance, with no dark fringe; fully transparent areas equal the scene beneath.
- **Supervisor.** Kill the host: the core reports it, restarts on the ladder, gives up after five, Reload recovers.
  Remove and core SIGKILL leave no host process. Native tests beside `native/tests/BrowserSourceTest.cpp`.
- **Key decisions.** The four `W/…Tests/BrowserOverlayProgramServiceTests.cs` cases as shared fixtures for the Swift
  twin; `GraphicsNonInstanceRowsTests` vectors for the row (ties into C8's shared decision vectors).
- **Show file.** A Windows 1.3 document with a Web page row loads, plays and saves byte-equivalent.
- **Remote.** Contract fixture for the three actions; OSC and HTTP both.
- **Frame delivery.** 1080p60 Program with a 1080p web page on air and a stream running: per-frame delivery gate, plus
  render-thread ingest cost under 1 ms per tick.
- **Needs a signed build and a person:** Local Network prompt on a clean account; public `http://` page from the
  notarized bundle; a real graphics tool page for 30 minutes; the 1080p capture rate on the owner's Mac.

## 8. Size, dependencies, order

**L**, in two parts.
- **C5a, web page as a source plus remote (M).** Host, supervisor, packaging, Sources UI, `browser.*`. Waits for
  nothing; can start now. Most of the risk is here (off-screen painting, capture rate, signing).
- **C5b, Web page rows (S-M).** Waits for PR #1285 to merge and for C8's rail and row model. C8 already reserves the
  kind: Windows-written Web page rows load and read "not available on this Mac yet" until C5b.

Unblocks: OPS-29, the `CHANGELOG` "Not yet" line, C12 portability of shows that contain Web page rows. If the snapshot
path cannot hold 30 fps at 1080p, a ScreenCaptureKit capture slice is added (M) before C5a is called done.

## 9. Decisions for the owner

1. **Private WebKit call to keep the hidden page painting.** (a) Use it behind one tested function, with
   ScreenCaptureKit as the fallback if an OS update breaks it; (b) ScreenCaptureKit only (public, needs Screen
   Recording, more work, alpha unproven). **Recommend (a).**
2. **Do web pages survive an app restart?** On Windows a Web page row stores only the session id `browser:<n>`; no URL
   is saved anywhere, so after a restart the row reads "no longer available". (a) Save URL, size and name with the
   source and re-create on launch, on both platforms (shared show-file addition, new Windows work); (b) Mac only;
   (c) match Windows. **Recommend (a)**, with (b) as the interim. The earlier plan recommended (c), before rows existed.
3. **Interim overlay card before C8?** (a) None; route the page as a top scene layer until rows land; (b) build the
   1.2 card and migrate it later. **Recommend (a)**, per decision 3.
4. **Name in the UI.** "Web page" everywhere on Mac (matches 1.3 rows) or "Browser source" (matches Windows Sources).
   **Recommend "Web page".**
5. **Key over a Tiles scene.** The earlier plan reports Windows drops the key on a Tiles scene. Match, or fix on both?
   **Recommend fix on both** as a separate shared issue; match meanwhile.
6. **Page audio and clicking the page.** Not on Windows either. **Recommend** out of scope, tracked as cross-platform.

## Routing

Per `ROUTING.md`. The final whole-branch review is fable.

| Work package | Layer | Implementer | Reviewer | Why |
|---|---|---|---|---|
| Host: off-screen painting, reload, popups, downloads, silence, exit codes, dump self-test | browser host (Mac only) | opus | opus | Private API, process lifetime and a blank-frame defect that reads as healthy; wrong pixels reach air |
| POSIX supervisor (reap, close, orphan kill, host path) and exit sentences | shared `native/src` | opus | opus | Shared file that ships on Windows; child-process lifetime and supervisor threading |
| Alpha convention for browser frames | Metal | opus | opus, adversarial | Blending on the Program path; a wrong choice fringes or darkens on air |
| Capture-rate and frame-delivery measurement (1080p rate, ingest cost, 1080p60 with a page on air) | measurement | opus | none (controller reviews results) | Measurement run on a quiet Mac |
| ScreenCaptureKit capture, only if the snapshot path misses 30 fps | browser host | opus | opus | Capture pacing and alpha; real-time path |
| Helper bundle, Info.plist network keys, entitlements, signing, notarizing | packaging | opus | opus, plus a fable pass before release | Entitlements, signing and a loosened web-content network policy |
| Web page source type, add sheet, drag and paste, inspector, status row | Mac shell | sonnet | sonnet | Shell feature from a precise plan with tests |
| Web page list model: re-add on each core generation, re-key by URL, saved across launches | Mac shell | sonnet | opus | Persistence and state that decides what is on air after a core restart |
| Key route builder (Swift twin of `ApplyKeyState`) | Mac shell | sonnet | opus | Port with shared vectors, but it writes Program routes |
| Web page row kind, air adapter, rail and Manage entries (C5b) | Mac shell | sonnet | sonnet; opus for the on-air adapter | Port of Windows row logic with shared vectors |
| Saved URL in the show file on both platforms (decision 2a) | shared contract, Windows shell | opus | opus | Show-file schema change that ships on Windows; import of files from another machine |
| `browser.*` actions, platforms file, manifest wording, regenerated manifests, changelog | remote and contracts | sonnet | sonnet | Control actions from a precise plan; regeneration is mechanical |
| Plan for C5a and C5b | design | fable | fable (independent) | Design work |

## 10. Not verified

- 1080p capture rate of the snapshot path with the occlusion fix (640x360 only was measured).
- Whether ScreenCaptureKit returns real alpha for the host's window.
- Local Network prompt attribution (outcomes B-3).
- Which alpha convention Metal's route path needs for browser frames.
- That the Windows key is really dropped over a Tiles scene on 1.3: `W/Services/SceneWorkspacePolicy.cs` `IsAuthoredRoute`
  exists as described; the end-to-end path was not traced.
- That Windows 1.3 never re-adds browser sources at launch: no URL persistence was found by search; not run.
- Whether the private selector still responds on macOS 27 (this machine); the spike predates it.
- The Mac Sources add control's current shape (`M/SourcesTable.swift`, `M/SourceSheet.swift`) was not read in detail,
  and `docs/design-reference/mac/*.png` were not opened; the placement of "Web Page…" may need adjusting to it.
- Apple documentation was cited from knowledge, not re-fetched. Nothing was built or run for this spec.

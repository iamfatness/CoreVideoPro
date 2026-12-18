# NDI licensing

Read this before adding or moving an NDI control, changing NDI copy, or bundling anything
from the NDI SDK. Source: the NDI SDK licensing page,
<https://docs.ndi.video/all/developing-with-ndi/sdk/licensing> (read 2026-12-17). The
licence text itself governs; this page records what CoreVideo Pro does about it.

## What we use

- **The standard NDI SDK**, which is royalty-free. CoreVideo Pro sends Program
  (`ndi`), the graphics key (`ndi-graphics`, see [`ndi-graphics-key.md`](ndi-graphics-key.md)),
  and on Windows receives NDI sources as Show Inputs (`NdiReceiveCaptureAdapter.cpp`).
- **The runtime is not bundled** (owner decision OD-1 = No,
  `docs/superpowers/plans/2026-11-22-mac-outputs-ingest-browser-phase4.md`). Bundling the NDI
  library is redistribution under the SDK licence. The core loads the operator's own install
  at run time: on Windows `Processing.NDI.Lib.x64.dll` from NDI Tools or the NDI Runtime
  (`ndiLibraryCandidates` in `NdiOutputSenderAdapter.cpp`, `loadNdiRuntime` in the receive
  adapter); on the Mac `libndi.dylib` from NDI Tools (`NdiRuntimeCandidates.h`). The adapters
  declare the v5 ABI they call locally instead of including the SDK headers.
- **Missing runtime.** The sender's warning names what to install and where
  (`ndiRuntimeMissingWarning`, `NdiRuntimeCandidates.h`): Windows "NDI output needs the NDI
  runtime. Install NDI Tools or the NDI Runtime from ndi.video, then restart CoreVideo Pro.",
  Mac "... Install NDI Tools from ndi.video ...". The probe detail (`missing:libNDI runtime`)
  and every candidate tried stay in the sender row's `runtimeDetail` / `runtimeCandidates`,
  which the support bundle carries. The NDI ingest capability reads
  `omitted` / `ndi-runtime-missing` in the core profile; the Show Input picker has no NDI
  group until a source is found.

## Attribution the licence asks for

1. **Trademark.** "NDI® is a registered trademark of Vizrt NDI AB" in the About box and
   anywhere trademark attribution is given, with ® only on the first use in a document.
2. **Link to ndi.video** close to every place NDI is used or selected in the product, on
   the website, and in the documentation.

Where the app meets them. The strings live once per shell: `NdiAttribution.cs` (WinUI) and
`NdiAttribution.swift` (Mac), which carry the same literals. `WinUI.Tests/NdiAttributionTests.cs`
checks the Windows surfaces and that the Swift file matches; `--verify-operator-settings` checks the
rendered About card (`settings-window-about-ndi-attribution`). The Mac case
`ndi/attribution-matches-windows` (`ShellTestsPhase4Ndi.swift`) checks the About credits.

| Surface | Windows (reference) | Mac |
|---|---|---|
| About box | Settings > Health and support > About: version, trademark line, link (`AppAbout`; the texts are set in the window constructor: a OneTime `x:Bind` to a static property rendered empty in the offscreen probe) | App menu > About CoreVideo Pro: standard panel, credits carry the trademark line and an ndi.video link (`AboutPanel`) |
| NDI output on/off and names | Studio footer NDI options flyout and Settings > Streaming > NDI end with `NdiAttributionLink` ("NDI® — ndi.video") | `NdiOutputEditor` (footer flyout and Settings card) ends with `NdiAttributionLink` |
| NDI graphics key | Same two NDI panels (the key rides with NDI output) | Not on Mac (`NdiOutputPolicy.graphicsKeyUnavailable`) |
| NDI source as a Show Input | `SourceAssignmentPicker`: the NDI submenu ends with a separator and an "NDI® — ndi.video" item that opens the site | No NDI ingest on Mac |

A new place where the operator turns on or picks NDI gets the same link, on both shells.
The website (separate `corevideo-site` repo) and docs follow the same two rules: the
release guide and README carry the trademark line and a link.

## What would cost money

Sending NDI|HX2, NDI|HX3 or NDI HDR is not in the standard SDK. It needs the paid NDI
Advanced SDK and an NDI vendor ID. CoreVideo Pro sends full-bandwidth NDI only; do not add
an HX or HDR send mode without the owner's decision on the Advanced SDK licence.

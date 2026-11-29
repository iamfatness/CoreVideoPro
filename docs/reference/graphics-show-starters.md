# Graphics show templates

> **Retired (graphics operate P1 Task 10, 2026-11-29):** the Studio-look assignment UI (**Use in Studio**, the "Studio look"
> caption, the follow-source checkbox and **Remove Studio assignment**) was removed. The Studio Lower third button plays the
> Graphics playlist's Guest row, so an assigned look had no effect on air. A stored `StudioLowerThird` assignment is loaded and
> ignored. To air a graphic from Studio, add it to Show graphics and Show it from the Studio rail. The text below is history.


The **Graphics** navigation tab starts with four coordinated examples: Interview, Panel discussion,
Webinar and Simple branded show. They use the shipped native template catalog;
they are Graphics sets, not replacements for scenes, audio or output settings.
Each set contains a guest introduction, welcome title, show logo and live clock.
The card images are bundled reference PNGs rendered by the native typography
path from the managed starter drafts, including each set's actual colors. They
remain visible before the core connects; they are not a shell production renderer.

## Operator workflow

The [guest-text and automation workflow](graphics-operator-workflow.md) explains
the Sources handoff, default/custom/hidden text choices and guarded rule editing.

Choose **Try this template** to open a populated private sample. Select one of
the four sample graphics at the left, change its Content or Style, and see the
native authoring preview. Changes are retained while switching samples. The
brand color updates the private set immediately; a color picker and exact hex
entry are both available. Text is edited on its selected graphic, so recoloring
does not overwrite a customized welcome title. **Use my logo**
validates a local PNG/JPEG through the existing immutable image-package loader,
uses it for the logo graphic and references its verified bytes in the compatible
lower third. No Program, output or automation command is sent by browsing.

**Customize layout & motion** exposes Layout and Motion (layers are edited in
the Designer since Graphics Designer slice 2). Simple controls keep Content and
Style available. Individual templates, saved cues, styles, packages, automation
and existing overlays remain reachable through their existing drawers. Source-name binding is an
optional expander rather than the first expanded control.

**Use this look in Studio** is the primary action while trying a show look.
It adds four named, global, hidden cues, saves their drafts and exact
template/image pins, then assigns the guest-introduction look to the existing
Studio lower-thirds toggle. **Go to Studio** takes the operator to that existing
workspace; **LT in** remains the explicit on-air action. Guest names and titles
follow the Program source when that option is enabled. A save failure prevents
assignment and retains the current Studio look. Assignment never sends Cue,
Show, output-enable or automation commands.

**Save graphics only** retains the separate manual-cue workflow without Studio
assignment. Cue/Show/Hide/Update remain explicit. Existing saved cues still use
**Use in Studio** to assign an independent pinned copy of the selected draft.
Cue labels include the show-template name (for example, `Interview · Guest
introduction`), which also carries through to Studio's assigned-look label.
Graphics hides the live production footer while authoring; its explicit Studio
handoff restores the existing production controls. Studio's controls and commands
are preserved; their responsive footer arrangement is described in
[Studio layout fit](studio-layout-fit.md).

**Continue my show** returns to active cues. When no active cues exist, the
operator's click restores saved, unbound cues hidden. Bound cues require a current
guest identity; sets exceeding eight native slots require an explicit selection
in the saved-cue drawer. Loading a document alone never restores or shows cues.

## Admission and failure behavior

A complete set needs four free native instance slots. Existing/on-air instances
are retained, never evicted. Missing or changed template pins are refused before
creation. Native admission remains authoritative if capacity changes during the
operation. A partial refusal reports how many hidden cues were added; it never
retries or rolls back another client's work. Saving names only the operation's
returned instance IDs. Unsaved scratch layer edits must be saved as a template
version before adoption. A media-core epoch change invalidates the private set.
Persistence failures report that the added hidden cues still need saving.

## Preview wire contract and verification

Graphics uses the native private appearance canvas (`preview:lower-third`). Its
`LowerThirdPreview` carries `graphics` and **explicit `appearance:null`**. The
transport normally omits nulls, but this one discriminator must remain present:
the native controller accepts null and refuses a missing appearance field. The
model overrides null omission only for that property. Native identity/revision
and asset validation remain unchanged.

Local image manifests also include explicit no-animation defaults. The native
loader requires the `animations` section even for a static logo; staging bytes
alone is not evidence that an image package was admitted (#949).

`scripts/qa/graphics-starter-probe` runs the managed drafts against a separate
native stdin/stdout process. It checks all sixteen sample surfaces, adds each set
hidden, saves exact pins, removes/restores saved cues hidden and never starts an
output, camera or meeting. The focused D3D RPC regression reads actual shared
texture pixels for compatibility and declarative drafts and verifies text edits
change pixels without creating Program instances.

The compiled `--verify-graphics-workspace` probe checks the four-card starting
screen, private sample navigation, bounded 1080p controls and existing Studio
assignment. Its optional `COREVIDEO_GRAPHICS_PROBE_CATALOG` accepts a catalog
collected by the separate native probe for real native thumbnail bytes. RenderTargetBitmap
screenshots do not capture SwapChainPanel video. Neither these tests nor ready
surface counters establish physical-display continuity or output performance.

For reference-asset regeneration, the managed native probe writes
`starter-thumbnails.json` beside its report. Set `COREVIDEO_GRAPHICS_STARTER_FIXTURES`
to that file and `COREVIDEO_GRAPHICS_STARTER_ASSET_DIR` to the repository's
`native-shell/CoreVideoPro.WinUI/Assets/GraphicsStarters` directory, then run the
focused `GraphicsRpcPixel.PrivateGraphicsPreviewRequiresExplicitNullAppearanceAndProducesChangingPixels`
Release test. It renders the four reference PNGs within the existing bounded
thumbnail limits and still runs its unconditional RPC/shared-pixel assertions.

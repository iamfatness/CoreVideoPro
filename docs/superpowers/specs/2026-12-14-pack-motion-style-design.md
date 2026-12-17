# Pack motion style — better graphics movement (#1420)

Status: design, owner rulings 2026-12-14. Approach B chosen by the owner.

## 1. Intent

The owner says graphics movement looks **stiff and linear** and there are **too few move types**. That covers lower thirds, Tile name plates, the Q&A question graphic and the crawl. The feel should come **from the style pack**: each pack has its own motion character and the operator just picks the pack.

Success means every graphic in a pack enters and leaves with that pack's signature choreography: plate first, then the name, then the second line, with eases that settle. That includes graphics the operator builds in the Designer, and it needs no per-graphic motion work. Two new moves are added: **Push / scale-zoom in** and **Blur-in / focus pull**.

## 2. What exists today (recon, origin/main 2026-12-14)

- The native motion core (`native/src/graphics/GraphicsMotion.*`) supports cut, fade, rise, slide, wipe, grow, pop and reveal. Easings are linear, ease-in, ease-out, ease-in-out, expo-out and quint-out; only `pop` overshoots, and that is hard-coded. It also has per-layer start and duration (each phase ≤ 3000 ms, ≤ 16 animated layers), line/word stagger and loops. Per-layer scale already runs on the GPU in `placeRun` on both D3D11 and Metal. **There is no per-layer blur.**
- **Pack motion lives only in the Python generator** (`scripts/graphics/generate-style-packs.py`) as per-pack helper functions, baked into each template. `pack.json` has no motion field, and layers have no role tag; roles exist only as id conventions (`plate`, `name-bar`, `name-text`, …) and field bindings (`name`, `title`, `label`, `asker`, `question`…).
- Most Q&A, crawl, ticker, bug, sidebar and opener templates in every pack are a plain whole-graphic fade 200. Several packs' Tile names are fade or slide only. The crawl layer has no in/out of its own.
- On the Windows rail, a row's own **Motion** (Fade/Cut/Slide plus Quick/Normal/Slow) is sent as `layers:"whole"`, which **flattens all layer choreography** into one block (`GraphicsBuilder.EffectiveMotion`). A pack template with no row motion plays its own animations ("Pack default"). Designs default to their own motion.
- **Mac defect:** `GraphicsPlayout.swift:272-275` has no pack branch. A pack look loses its authored in/out and plays fade 250/200, and Mac drops the speed multiplier.

## 3. Goals

1. **Pack motion style.** Each pack declares its signature moves **once, by layer role**. Every template in the pack and every Designer graphic made from or shown in that pack inherits them.
2. **Explicit wins.** A layer with its own authored motion keeps it. A role style only fills layers that have none.
3. **New moves**, available both in pack styles and in the Designer:
   - **Push:** the layer scales from slightly larger (push-in) or smaller (pull-in) to 1.0 while it fades in, and settles.
   - **Focus pull:** the layer goes from blurred to sharp while it fades in.
4. **Overshoot / spring easing on any move.** This is my call, from "stiff/linear": a `back-out` style ease with an amount, available on slide, wipe, grow, push and rise, not only pop.
5. **The rail plays pack motion by default.** Override is deliberate and still offers Cut and a speed; the override list is in §6.5.
6. **All nine packs get a motion style** (corporate-clarity, esports-neon, minimal-line, news-signal, oh2, sports-kinetic, studio-hour, talk-studio, worship-grace). Each pack's lower third, Tile names, Q&A and crawl visibly use it.
7. **Mac parity:** fix the Mac pack-motion defect and the dropped speed. The style and the new moves render on Metal from the shared core.

## 4. Non-goals

- No keyframe/timeline editor beyond today's Designer motion strip.
- No change to the crawl's scroll itself (px/s, loop, boundary adoption). Only the crawl band's in/out gets pack motion.
- No new Mac Builder/Designer surfaces. The Mac Designer is a separate parity programme (GFX-38/39).
- No motion blur, 3D flips or per-character builds. The owner picked Push and Focus pull only; character builds were not chosen.

## 5. Anti-goals: failures even if it "works"

- **Missed frames.** Any Program underrun or missed output deadline caused by the new moves fails (CLAUDE.md frame-delivery rule). A focus pull that costs too much must be fixed in the pipeline, not quietly dropped.
- **A silent change to the owner's show.** Upgrading must not quietly re-animate rows the operator deliberately set (see §8, question O1).
- **Inconsistent looks:** the same pack moving differently on Windows and Mac.
- **Making motion longer and slower in the name of "nicer".** Phase totals stay within today's 3000 ms cap, and pack styles should finish in-moves in about 400–900 ms.

## 6. Design

### 6.1 Layer roles

A new optional layer key, `role`. The vocabulary is closed and validated by the core:

| Role | Meaning | Typical layers |
|---|---|---|
| `plate` | main background shape the content sits on | plate, name-bar, panel, card, band, name-pill |
| `accent` | strips, rules, edges, glows, highlights | strip, rule, accent-bar, edge, panel-glow, highlight |
| `primary` | the main text | name-text, question-text, headline |
| `secondary` | supporting text | title-text, location-text, attribution |
| `label` | small caps/tag text | label-text, section, tag |
| `media` | images/logos/flags | flag-image, logo |
| `decoration` | texture that should not animate on its own | scanlines, speed-lines, wash |
| `crawl` | the crawl layer | crawl |

**Inference when `role` is absent:** this covers existing templates, imported shows and Designer layers. The shared resolver infers the role in this order:

1. Field binding: `name`/`question`/`asker`→`primary`; `title`/`location`/`topic`→`secondary`; `label`→`label`.
2. Layer kind: image→`media`; crawl→`crawl`.
3. A shape that contains a text layer's box→`plate`.
4. Any other shape→`accent`.

The Designer inspector shows **Role** with the inferred value marked "(auto)" and lets the operator change it. The pack lint requires an explicit role on every layer of shipped pack templates, so the packs don't depend on inference.

### 6.2 Pack motion style

`pack.json` gains an optional `motion` object, validated by the core:

```json
"motion": {
  "in": {
    "order": ["plate", "accent", "primary", "secondary", "label", "media"],
    "gapMs": 90,
    "roles": {
      "plate":     {"type": "push",  "from": 1.06, "durationMs": 380, "easing": "expo-out"},
      "accent":    {"type": "wipe",  "direction": "left", "durationMs": 300, "easing": "quint-out"},
      "primary":   {"type": "focus", "radius": 12, "durationMs": 340, "easing": "expo-out", "stagger": {"by": "word", "ms": 40}},
      "secondary": {"type": "rise",  "distance": 10, "durationMs": 300, "easing": "back-out", "overshoot": 0.6},
      "label":     {"type": "fade",  "durationMs": 200},
      "media":     {"type": "pop",   "durationMs": 300}
    }
  },
  "out": {"mirror": true, "speed": 1.6}
}
```

(These values are illustrative, not a pack's final numbers.)

- `order` and `gapMs` give the build. Each role's start is the previous role's start plus `gapMs`, and roles missing from a template are skipped, so the gaps close up. Several layers with the same role start together.
- `out` is either `mirror` (the reverse order with reversed eases, like today's "Out mirrors In"), sped up by `speed`, or its own `roles` block.
- `decoration` follows its parent. `crawl` gets only the band's in/out; the scroll is unchanged.
- **Where it resolves:** in the core, at template load. The pack's style is applied to every layer with no `animations` of its own, producing ordinary per-layer motion. After resolution, the sampler, atlas, renderers, 16-layer cap and 3000 ms cap stay exactly as today, and the cap checks run on the resolved result. Windows and Mac get identical motion from the one shared resolver.
- **Which pack applies:** for a pack template, its own pack. For a design made "from a look", that look's pack. For a blank design, the show's pack, chosen by the same rule Tile names use ("the pack most guest / lower third rows use"); with no show pack, no style applies and today's behaviour remains.
- **The generator:** `generate-style-packs.py` moves each pack's helper functions into that pack's `motion` block. Templates drop their duplicated per-layer animations unless a layer is a deliberate exception, such as an esports glitch cut or a news name-bar sweep loop.

### 6.3 New moves

- **`push`**: parameter `from` is a scale (0.80–1.25, default 1.06; under 1 is pull-in). The layer scales from `from` to 1 around its centre (or an anchor matching `direction`), with opacity 0→1. It reuses the existing sx/sy path in `sampleUnit` and `placeRun`, so it needs no new GPU work.
- **`focus`**: parameter `radius` is the start blur in template px (2–24, default 12). The blur goes from radius to 0 while opacity goes 0→1. The sample gains a `blurPx` value.
  - **GPU:** a per-run blur pass reusing the backdrop/fit-blur machinery: downsample → separable Gaussian, radius cap 12 taps, sampling only within the run's own atlas slice with clamped loads. This follows the `FitBlur` precedent, so it never bleeds into neighbouring slices.
  - The pass runs only while `blurPx > 0`. A settled layer costs nothing.
  - D3D11 and Metal are judged against a CPU reference, the same pattern as `kBackdropReferenceTolerance`.
- **Overshoot easing**: a new easing, `back-out`, with `overshoot` 0–1 (default 0.5), valid on any move with spatial travel or scale: slide, rise, wipe, grow, push, pop. `pop` keeps its behaviour, now expressed as `back-out`.
- The whole-graphic `GraphicsTransition` easing list gains `expo-out`, `quint-out` and `back-out`, sharing one easing implementation instead of today's duplicate in `GraphicsTimeline.h`.
- The Designer's Move list gains **Push** and **Focus pull**, and its Feel list gains **Overshoot**, each with captions. The new controls are Scale (Push), Blur (Focus pull) and Amount (Overshoot).

### 6.4 Packs re-authored

Every pack gets a `motion` block with its own character. These are my calls; the owner reviews them on the demo reel (§9):

| Pack | Character (in) |
|---|---|
| corporate-clarity | plate push 1.04 → strip wipe → name rise with soft overshoot → title fade; calm, 600 ms total |
| esports-neon | frame cut + glitch (kept as explicit) → accent wipe fast → name focus pull 8 px → snappy, 450 ms |
| minimal-line | rule wipe → name soft reveal → title fade; no scale, 650 ms |
| news-signal | strip wipe → name-bar reveal → name rise → highlight sweep loop (kept); crisp, 550 ms |
| oh2 (Office Hours) | panel push 1.05 + glow → bar wipe → asker/question focus pull → location fade; 750 ms |
| sports-kinetic | plate slide with strong overshoot → name cut-in → title slide; punchy, 450 ms |
| studio-hour | edge wipe → bar reveal → name focus pull 10 px → title rise; 700 ms |
| talk-studio | pill pop → name push-in 1.08 → title fade; friendly, 600 ms |
| worship-grace | wash fade → rule wipe → name rise slow ease → title fade; gentle, 900 ms |

All Q&A, Tile names, lower third and crawl templates in every pack carry explicit roles and inherit the pack style. Bugs, sidebars and openers inherit it too, because they come along with the role pass.

### 6.5 Rail and Builder: pack motion by default

- A row with no Motion set plays the resolved motion, `layers:"own"`. This is the default for every pack template and design.
- The row Motion list becomes: **Pack motion** (default, shown as the pack's name, e.g. "Studio Hour motion"), **Fade**, **Cut**, and **Slide** ×4. Fade, Cut and Slide still play `whole` because an explicit choice is honoured. The **speed** (0.5×–2×) now also applies to Pack motion; today it does on Windows, and it will on Mac.
- **Mac fix:** `GraphicsPlayout.swift` gets the pack branch and passes `speed`, so Windows and Mac send the same instance request for the same row.

### 6.6 Performance budget

- Push and overshoot: no new GPU passes; the cost is the same as grow/pop today.
- Focus pull: one blurred run costs 1 copy + 4 draws, like one glass plate, and only during its in/out. The worst case is a lower third and a Q&A both entering with focus pull on 1–2 text runs each while Tile names enter on a 16-up wall. Tile-name styles therefore **do not use focus pull** (my call), which keeps the 16-up wall to scale and opacity only.
- Acceptance is per CLAUDE.md: 1080p60 and 4K30 recorded A/B of that worst case against today, with render mean/p95 within 10 % and **0 underruns**.

## 7. Acceptance

1. **Roles:** every shipped pack template layer has an explicit role (pack lint). Inference unit-tests cover every rule in §6.1.
2. **Resolution:** for each of the 9 packs × {lower third, Tile names, Q&A, crawl}, the resolved per-layer motion matches the pack style (role order, gaps, moves), pinned by golden tests in `GraphicsStylePacksTest`. Explicit layer motion is untouched.
3. **New moves:** native sampler tests for push (scale curve and opacity), focus (blurPx curve) and back-out (overshoot peak and settle). The D3D11 and Metal blur pass match the CPU reference within tolerance. Validation refuses out-of-range parameters with named reasons.
4. **Designer:** Push, Focus pull and Overshoot are selectable, previewable and saved. The Role picker shows (auto) and overrides work. A blank design shown in a Studio Hour show plays Studio Hour motion.
5. **Rail:** a row with no Motion plays pack motion at speeds 0.5×–2× on Windows and Mac. Fade, Cut and Slide still flatten. The Mac pack look plays its authored motion (regression test).
6. **Demo reel for owner review:** an MP4 per pack showing lower third, Tile names (2-up and 9-up), Q&A and crawl in and out on Program, recorded from the real app.
7. **Performance:** the worst-case A/B in §6.6 passes at 1080p60 and 4K30.

## 8. Owner rulings after review (2026-12-14)

- **O1 — upgrading existing shows: "Upgrade, keep deliberate choices."**
  - Rows on built-in pack looks are migrated to the new template versions, which play pack motion (§8.1).
  - Rows whose Motion equals the old built-in default, Fade at Normal speed 1.0×, switch to Pack motion.
  - A deliberate choice is kept: Slide, Cut, any non-default speed, or a Fade at another speed.
  - One launch.log line lists every row changed and every row kept.
  - The upgrade follows the repo's upgrade rules: back up first, never silent; see [[test with real upgraded show]].
  - Test it on a copy of the owner's real show file, not only on fixtures.

### 8.1 Builder decisions (author's calls after the builder check; correct if wrong)

1. **Resolution is per instance, not at template load.**
   - The core doesn't know which show is loaded, so the shell sends `motionStyle: <packId>` on `graphics.instance.create`/update. This is the same pattern as `palette`, applied on both shells.
   - The core resolves the role style when it prepares the instance.
   - The style is part of the prepared-instance identity (cache, thumbnail and admission keys); the template's own identity is unchanged.
   - The Designer preview lease sends the style the same way.
2. **Immutability.** A template id@version never changes content.
   - The style lives in `pack.json` under the pack's version. Templates are regenerated at a new version, with explicit `role`s and their duplicated per-layer motion removed.
   - Pinned rows reach the new motion only through the O1 migration, which re-pins built-in pack rows to the new version.
   - Designs and imported shows pinned to old versions keep their baked animations: they count as explicit, so explicit wins.
3. **Family overrides.** `motion` may carry `families: {"tile-name": {...}, "crawl": {...}}`, which override `roles` for templates of that family. Every pack's `tile-name` family excludes focus pull (§6.6). The compact and `compact-scaled` plates use the tile-name family.
4. **16-unit cap.** Role motion is assigned to the **highest node carrying a role**.
   - Descendants with the same or no role ride that node, and same-role siblings under one parent share one unit.
   - If the resolved result would still exceed 16 units, the lowest-priority roles in `order` fall back to riding their parent.
   - The template is never refused for a cap that only the style caused; a log line names the folded roles.
   - A template that loads today must still load.
5. **Groups.**
   - A group takes the role of its largest descendant shape when that shape contains its text; otherwise it has no role and doesn't animate.
   - Children with a different role animate on top of the group's move: units already nest, and parent masking stays.
   - `decoration` always rides its parent.
6. **Partial authoring.** Pack style fills per phase: a layer with an explicit `in` but no `out` gets the pack's `out`, and vice versa. Explicit wins per phase.
7. **Whole-graphic transition.**
   - When a style applies under `layers:"own"`, the template-level in/out becomes `none`, so the choreography alone carries the graphic, and the instance leaves air when the last unit finishes (today's rule).
   - Under `layers:"whole"` (an explicit row Fade, Cut or Slide), the template-level transition is used as today.
   - Golden tests pin both modes.

## 9. Left to the builder

- Exact per-pack numbers (durations, gaps, overshoot, radii), tuned on the demo reel. The table in §6.4 is the brief.
- The blur kernel details within the existing backdrop machinery, and the downsample factor per radius.
- How `role` appears in the Designer inspector (dropdown placement and wording).
- The plan's slicing. Suggested order:
  1. roles + resolver + golden tests (no visual change)
  2. push + back-out
  3. focus pull GPU pass
  4. pack styles + generator
  5. rail default + Mac fix
  6. demo reel + performance

## 10. Approaches considered

- **A. Re-author templates by hand:** add the moves and hand-tune about 120 template files. Rejected by the owner: Designer graphics would not inherit the motion, and the packs would drift apart.
- **B. Pack motion style by role:** **chosen by the owner.** Consistent per pack, inherited by new graphics, and explicit motion still wins.
- **C. Motion only on the rail (operator-chosen choreography presets):** rejected because the owner wants motion per pack, not chosen by the operator at show time.

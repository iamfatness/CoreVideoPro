# CEF off-screen at Program clock: spike results (OGraf lane 0)

Plan: `docs/superpowers/plans/2026-12-24-cef-browser-host-lane1.md`, Task 0.
Spec: `docs/superpowers/specs/2026-12-24-ograf-cef-design.md` §11 step 0.
Run: 2026-12-25 on the owner's box (RTX 4090, driver 621.47, Windows 11 26300). Throwaway code in
`D:\dev\cvp-cef-spike` (not in the repo).

## Verdict

**FAIL against the strict gate, by a small margin, after one fix.** The details are in "Gate" below.

- **1080p60, 1 browser, 10 min: PASS.** 36 000 begin frames, 36 000 paints, every counter +1, worst
  begin → paint 5.5 ms.
- **1080p60, 4 browsers, 10 min: FAIL on the 12 ms rule only.** All 4 × 36 000 frames arrived, exactly
  one per begin frame, and every counter advanced by 1. One begin frame (t = 232 s) painted 2 of the 4
  browsers at 14.3 ms and 14.5 ms. Both were still inside the 16.7 ms frame, so neither missed its slot.
  p99.9 was 1.6–5.8 ms.
- Both passing figures need `--disable-component-update`. Without it, both 10-minute runs dropped 4–5
  consecutive frames on every browser in the host. The cause: Chromium's component updater blocks the
  browser UI thread for 45–90 ms once, about 6–8 min after launch.

The plan's Step 5 defines "late" as p99.9 begin → paint > 12 ms. Under that reading both 1080p runs
pass (p99.9 ≤ 5.8 ms). The stricter brief counts any single paint over 12 ms, and under that reading the
4-browser run fails on one begin frame. That call is the owner's.

## Pinned CEF

| | |
|---|---|
| Version | `150.0.26+g3457369+chromium-150.0.7871.323` (channel `stable`, newest windows64 stable in `index.json` on 2026-12-25, published 2026-12-22) |
| Archive | `cef_binary_150.0.26+g3457369+chromium-150.0.7871.323_windows64.tar.xz` (Standard Distribution), 271 941 752 bytes |
| URL | `https://cef-builds.spotifycdn.com/cef_binary_150.0.26%2Bg3457369%2Bchromium-150.0.7871.323_windows64.tar.xz` |
| SHA-1 (index.json and `.sha1`) | `2022a148f3405236e78ce3e806fe9119adb0c640`, matches the download |
| SHA-256 (CDN `.sha256`) | `2778948062a3f5246688d508355c5405d2078cd86fed268ab376cc0ab859bd12`, matches the download (`sha256sum`) |

`index.json` publishes only SHA-1. The CDN also serves a `.sha256` file next to each archive, and it
matches the computed hash. Use the SHA-256 for `FetchContent URL_HASH`.

## OnAcceleratedPaint in this version

```cpp
void OnAcceleratedPaint(CefRefPtr<CefBrowser>, PaintElementType, const RectList& dirtyRects,
                        const CefAcceleratedPaintInfo& info);
// include/internal/cef_types_win.h
typedef HANDLE cef_shared_texture_handle_t;
struct cef_accelerated_paint_info_t { size_t size; cef_shared_texture_handle_t shared_texture_handle;
                                      cef_color_type_t format; cef_accelerated_paint_info_common_t extra; };
```

- `shared_texture_handle` is an **NT handle** (a `HANDLE`, not a legacy KMT share handle). Open it with
  `ID3D11Device1::OpenSharedResource1`, as cefclient's `osr_d3d11_win.cc` does. It is valid only for the
  duration of the callback, and the header says the texture has **no keyed mutex**.
- Texture as received: `DXGI_FORMAT_B8G8R8A8_UNORM` (87), `info.format = CEF_COLOR_TYPE_BGRA_8888`,
  MiscFlags `0x802` (SHARED | SHARED_NTHANDLE), BindFlags `0x28` (SRV | RT), size = view size at device
  scale 1.
- `extra` (`cef_types_osr.h`) carries `timestamp` (µs), `coded_size`, `visible_rect`, `content_rect` and
  `source_size`.
- The callback runs on the CEF UI thread. The spike opened the handle on every paint, then did
  `AcquireSync(0)` → `CopyResource` → `ReleaseSync(0)` into the ring. Cost was p50 0.10–0.28 ms and
  p99.9 ≤ 2.1 ms, worst at 4K × 4.
- Ring: 3 textures per browser, created on the same adapter with
  `D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX` and
  `IDXGIResource1::CreateSharedHandle(name = Local\CvpSpike.b<i>.tex<k>)`. The second process opened them
  with `ID3D11Device1::OpenSharedResourceByName` and read the counter with
  `AcquireSync(0)` → `CopySubresourceRegion` → staging. Over 220 000+ frames there were no acquire
  failures and no overruns. **The cross-process NT-handle import works.**
- Begin frames: `CefWindowInfo::external_begin_frame_enabled = 1`, `shared_texture_enabled = 1`,
  `windowless_rendering_enabled = 1` (via `SetAsWindowless(nullptr)`), `CefBrowserSettings.background_color = 0`
  (transparent), `CefSettings.multi_threaded_message_loop = 1`. A `TIME_CRITICAL` thread with a
  high-resolution waitable timer, anchored to `t0 + k/60 s`, posts each `SendExternalBeginFrame` to
  `TID_UI`. Clock error vs anchor: p99.9 ≤ 1.3 ms, max 2.3 ms. Post → UI-thread run: p50 0.04 ms.
- Each begin frame produced exactly one `requestAnimationFrame` and exactly one paint, with the paint
  arriving before the next begin frame. The counter → slot offset stayed constant for the whole run.

## Adapter selection

- Switch: **`--use-adapter-luid=<HighPart>,<LowPart>`, both in decimal.** Verified on this box. The spike
  tried to open each first paint texture on a D3D11 device per DXGI adapter. A shared texture opens only
  on the adapter that made it, plus the physical GPU behind an indirect display adapter.

  | Value passed | Result |
  |---|---|
  | none | texture on adapter 0 (RTX 4090, LUID 0:0x132c2) |
  | `0,491786` (= 0x7810a, Parsec virtual display adapter) | opens on adapter 1 **and** adapter 0, so the GPU process moved to the Parsec LUID (same physical 4090) |
  | `0,174919` (= 0x2ab47, DisplayLink adapter) | opens on adapter 2 and adapter 0, so the switch is honoured |
  | `0,78530` (= 0x132c2, the 4090) | adapter 0, normal |
  | `0,90195` (= 0x16053, Microsoft Basic Render Driver) | ANGLE logs *"Non-hardware … D3D_LUID … Ignoring requested adapter"*; **no OnAcceleratedPaint at all**, 238 software `OnPaint` calls instead (silent CPU fallback) |
  | `0,12345` (no such adapter) | **silently falls back** to adapter 0 |
  | `0,132c2`, `0x0,0x16053` (hex) | GPU process fails to start (`GLDisplayEGL::Initialize failed`, "Exiting GPU process"); no frames |
  | `132c2` (one value) | ignored |

- Consequences for Task 3/4:
  - The switch is not a guarantee. A wrong LUID falls back silently, and a WARP LUID falls back to
    software paint.
  - The host must therefore check the adapter itself: `OpenSharedResource1` on the core's adapter fails
    with `E_INVALIDARG (0x80070057)` for a texture from another adapter. It must also treat any `OnPaint`
    (software) call as the adapter-mismatch failure.
  - Pass the LUID as two decimal numbers.
- This box has 4 DXGI adapters but one physical GPU: the RTX 4090, a Parsec virtual display adapter and
  a DisplayLink USB adapter (both enumerate as "NVIDIA GeForce RTX 4090" with their own LUIDs), plus WARP.
  No second physical GPU was available, so a real two-GPU (hybrid) mismatch was not tested.

## Measurements

Page: full-viewport 2D canvas, cleared every frame, with an animated gradient, 8 full-height bars, a
moving disc, and the rAF count as 32 8×8 blocks plus a validity row top-left.
"Late" = begin (timer tick) → `OnAcceleratedPaint` entry > 12 ms. Continuity = the consumer process
decodes every published frame and sees counter +1 and slot +1 each time.
Every run used a 3 s settle after browser creation and a further 3 s warm-up before the measurement
window (see "Startup" below).

### Gate runs (`--disable-component-update`, 10 min each)

| Run | begin→paint p50 / p99 / p99.9 / max (ms) | paints per begin | late > 12 ms | consumer continuity |
|---|---|---|---|---|
| 1080p60 × 1 | 0.86 / 4.30 / 4.81 / 5.50 | 1 × 36 000 | **0** | 36 000/36 000, all +1, **CONTINUOUS** |
| 1080p60 × 4 (per browser) | b0 0.93/1.29/1.58/3.36 · b1 1.18/1.59/1.96/3.59 · b2 1.41/1.92/2.38/**14.26** · b3 1.80/5.12/5.76/**14.54** | 1 × 36 000 each | **2** (b2 and b3, same begin frame at t = 232 s) | 4 × 36 000/36 000, all +1, **CONTINUOUS** |
| 1080p60 × 4 (all) | 1.30 / 4.40 / 5.35 / 14.54 | | | |

### Same runs without `--disable-component-update` (10 min each)

| Run | begin→paint p50 / p99 / p99.9 / max (ms) | paints per begin | missed begin frames | cause |
|---|---|---|---|---|
| 1080p60 × 1 | 1.41 / 4.67 / 5.14 / 8.25 | 0 × 5, 1 × 35 995 | 5 consecutive (t = 466 s) | UI thread blocked 86 ms; queued begins coalesced into one frame |
| 1080p60 × 4 | 2.13 / 3.54 / 5.50 / 90.4 | 0 × 4 per browser | 4 consecutive on **all 4** (t = 359 s) | UI thread blocked 74 ms |
| 1080p60 × 4, UI thread at `THREAD_PRIORITY_HIGHEST` | 1.35 / 4.60 / 5.46 / 13.2 | 0 × 3 per browser | 3 on all 4 (t = 358 s) | UI thread blocked 45 ms; the CEF log shows the component updater finishing the "Actor Safety Lists" install and reading it at the same millisecond (13:49:12.587) |

Raising the UI thread priority shortened the stall but did not remove it, so it is work on the UI thread,
not pre-emption. One host's browsers share one UI thread, so a stall hits every browser in the host at
once.

### 4K (`3840x2160`, 3 min each, without `--disable-component-update`)

| Browsers | begin→paint p50 / p99 / p99.9 / max (ms) | late > 12 ms | continuity | GPU util / VRAM used (box total) |
|---|---|---|---|---|
| 1 | 3.30 / 4.97 / 5.54 / 5.80 | 0 | 10 800/10 800 CONTINUOUS | 13 % / 3.5 GB |
| 2 | 1.44 / 4.72 / 5.28 / 6.13 | 0 | 2 × 10 800 CONTINUOUS | 14 % / 3.8 GB |
| 4 | 1.62 / 5.10 / 6.09 / 11.68 | 0 | 4 × 10 800 CONTINUOUS | 29 % / 4.9 GB |

**Largest 4K60 count tried that holds 60 fps: 4** (the most tried). GPU at 29 % suggests more fit; 8 was
not tried. These runs were 3 min, not 10, so they would not have caught the 6–8 min component-updater
stall.

### Per-host private memory (Private Bytes, sampled mid-run)

| Run | browser | GPU process | renderers | network + storage utility | total |
|---|---|---|---|---|---|
| 1080p × 1 | 89 MB | 158 MB | 31 + 14 (spare) MB | 11 + 8 MB | **311 MB** |
| 1080p × 4 | 102 MB | 286 MB | 4 × ~31 + 17 (spare) MB | 11 + 8 MB | **549 MB** |
| 4K × 1 | 88 MB | 316 MB | 26 + 14 MB | 11 + 8 MB | **462 MB** |
| 4K × 2 | 91 MB | 509 MB | 26 + 30 + 14 MB | 13 + 8 MB | **691 MB** |
| 4K × 4 | 95 MB | 800 MB | 4 × ~26 + 14 MB | 13 + 8 MB | **1 036 MB** |

- Fixed cost of one host process tree: about 230 MB.
- Each extra browser in the same host adds about 80 MB at 1080p and about 190 MB at 4K, mostly in the
  shared GPU process.
- One host per target would pay the fixed cost every time: about 4 × 311 MB = 1.25 GB for four 1080p
  targets, against 549 MB for four targets in one host.
- The trade-off is that browsers sharing a host also share its UI-thread stalls (see above).

### Runtime size

The runtime set is what CEF's cmake stages: `CEF_BINARY_FILES` + Resources. It excludes `libcef.lib` and
`bootstrap*.exe`. The sandboxed build adds about 3.2 MB more for `bootstrap.exe`.

| | Installed | LZMA (`tar` + `xz -9e`; 7-Zip not on box) |
|---|---|---|
| Full runtime (all 220 locale paks) | 405.8 MB (libcef.dll 275.9 MB, dxcompiler 25.6, resources.pak 16.1, icudtl 10.9, locales 50.9) | **125.0 MB** |
| en-US locales only | 355.5 MB | **116.8 MB** |

The spec estimated about 90–120 MB more in the installer and 250–350 MB more installed. Measured: about
125 MB (full) or about 117 MB (en-US only) more in the installer, and 356–406 MB more installed. Both
are slightly above the estimate. The WebView2 SDK removal is not netted off.

## Startup and other findings

- **Cold start stall.** With begin frames sent from the moment the browser is created, one begin frame
  went unpainted about 4 s in (slot 239, every run). With a 3 s settle before the clock starts, no frame
  was missed.
- **First begin frames after the settle.** In every 3 s-settle run, the UI thread was still busy for
  200–430 ms when the clock started (slots 4–31), so those begins were queued and coalesced. This
  happened before the measurement window.
- **Lane 1 should:** load the page, then keep the target in "starting" until the host reports steady
  paints, never live from browser creation.
- **`--disable-frame-rate-limit` must not be used.** It decouples rAF from begin frames: the counter
  jumped many steps per paint.
- **`--disable-gpu-vsync` and the backgrounding switches** (`--disable-renderer-backgrounding`,
  `--disable-background-timer-throttling`, `--disable-backgrounding-occluded-windows`) made no
  difference in 20 s runs. They are not needed for OSR with external begin frames.
- **Paint ordering.** Begin frames for N browsers are sent one after another in one UI task, so paints
  arrive in browser order. At 1080p × 4, b3's p50 is about 0.9 ms later than b0's.
- **Other load on the box during the runs.** A concurrent MSBuild/cl build and Zoom were running, CPU
  about 26 %. CoreVideo Pro was not running. These are owner-box conditions, not a quiet lab.

## Not measured / not done

- **Chromium sandbox.** The spike ran with `no_sandbox`. CEF 150 sandboxing on Windows needs the
  `bootstrap.exe` + client-DLL layout, and timings were not measured with the sandbox on.
- **4K runs were 3 min, not 10**, and were run without `--disable-component-update`.
- **4K × 8** was not tried.
- **Real hybrid two-GPU mismatch.** Only virtual/indirect adapters and WARP were available.
- **Static page (no change).** Not tested: the page animates every frame.
- **The 14.3/14.5 ms paints at t = 232 s (1080p × 4)** were not root-caused. No UI-thread delay was seen
  at that begin (post → run 1.3 ms), so the delay was in the renderer or GPU process.
- **Re-runs.** Each gate configuration was run once with the fix.

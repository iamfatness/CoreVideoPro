# Pack motion — performance A/B and demo reels (#1420 Task 17), 2026-12-16

Machine: the owner's dev PC (Windows 11). The machine was quiet for every run: the driver waits until no build is running and total CPU is under 40 %. Idle CPU at each start was between 9.6 % and 17.5 %.

## Performance A/B

**A** is origin/main's core, `D:\dev\cvp-t17-baseline` at 2b7ab479. **B** is this branch's core. Both are Release builds with their own `graphics-packs`.

Harness: `scripts/qa/pack-motion-ab.py`, driven by `run-ab.ps1`. Each run is the core alone with the fake Zoom engine and 16 participants on a 16-up Tiles wall. Program buffer depth is 3, with a Program recording. There are 20 show/hide cycles of the spec 6.6 worst case: a lower third and a Q&A entering with focus pull while 16 Tile names plates enter, using the `studio-hour` pack.
- **Render time** is the core's own render-thread CPU time per slot (`realtimeEvidence.render`), over the window from recording start to stop.
- **Underruns and output deadline misses** are `programBuffer` counts, over the same window and over the whole process.
- **GPU execution time is not measured** here; see [backdrop-blur.md "Frame budget"](../reference/backdrop-blur.md).
- **Deviation from the spec:** 16 participants, not 8, because a 16-up wall needs 16 sources. This makes the B side heavier than the spec asked.

Three runs per side per resolution, interleaved A, B, A, B:

| Run | Mean µs | p95 µs | p99 µs | Window underruns / output misses | Process underruns / output misses | Process render deadline misses |
|---|---|---|---|---|---|---|
| a-1080p60-1 | 2044.8 | 2700 | 3186 | 0/0 | 0/0 | 1 |
| a-1080p60-2 | 1747.3 | 2375 | 3050 | 0/0 | 0/0 | 0 |
| a-1080p60-3 | 1875.4 | 2627 | 3423 | 0/0 | 0/0 | 5 |
| b-1080p60-1 | 1621.9 | 1984 | 2390 | 0/0 | 0/0 | 7 |
| b-1080p60-2 | 2116.8 | 3023 | 3881 | 0/0 | 0/0 | 0 |
| b-1080p60-3 | 1973.6 | 2688 | 3221 | 0/0 | 0/0 | 0 |
| a-4k30-1 | 2260.4 | 3222 | 4433 | 0/0 | 4/0 | 14 |
| a-4k30-2 | 2115.8 | 2657 | 3215 | 0/0 | 3/0 | 5 |
| a-4k30-3 | 1653.9 | 2134 | 2591 | 0/0 | 3/0 | 5 |
| b-4k30-1 | 2004.2 | 2672 | 3285 | 0/0 | 5/0 | 3 |
| b-4k30-2 | 1867.7 | 2619 | 3188 | 0/0 | 4/0 | 6 |
| b-4k30-3 | 1698.6 | 2571 | 3237 | 0/0 | 4/0 | 5 |

| Resolution | Mean, B vs A | p95 (median of runs), B vs A | Window underruns / misses (B) |
|---|---|---|---|
| 1920x1080@60 | +0.8 % | +2.3 % | 0 / 0 |
| 3840x2160@30 | -7.6 % | -1.4 % | 0 / 0 |

**Verdict against the spec bar (mean and p95 within 10 % of A; 0 underruns and 0 output deadline misses): PASS at both resolutions.**
- The run-to-run spread within one side (p95 1984-3023 µs at 1080p) is larger than any A/B difference.

`--compare` prints FAIL for 4K because its stricter rule also requires 0 underruns over the **whole process**:
- Every 4K run, A and B alike, has 3-5 underruns, all in the first ~0.1 s, when the core resizes from its 1080p default to 4K (`[program-buffer-miss] stage=source` at t=0.10 s in the stderr logs). That is before the measured window and is the same on origin/main, so it is not a pack-motion cost.
- The render deadline misses over the whole process (0-14) are also on both sides and not in the window.

**4K ran without the Program recording, on both sides.** The recording was refused by the write-queue guard ("projected raw frame retention exceeds 512 MiB", `RecordingQueuePolicy`). The harness's ISO list defaults to all 16 sources, and 16 4K queues exceed the budget. The 4K numbers therefore have no encoder load on either side; 1080p does. A 4K re-run with ISO limited to the Program alone is open.

Raw data: `D:\dev\_qa\pack-motion-t17\ab` (per-run `summary.json`, `jsonl` snapshots, stderr).

## Demo reels

Harness: `scripts/qa/pack-motion-reel.ps1`. It runs the Release WinUI app on an isolated profile with the synthetic Zoom engine and 9 participants, driven only through the control API, and is closed with WM_CLOSE. The profile-isolation check passed.
- **Correction 2026-12-17:** this run kept one app for all nine packs, and removed rows left their instances behind (the oh2 reel
  listed news-signal's lower third and ticker; several listed another pack's crawl). The harness now runs a fresh app and profile per
  pack and fails on a foreign instance; see [pack-looks-2026-12-17.md](pack-looks-2026-12-17.md).
- **One Program recording per pack:** Tile names in and out on a 2-up wall, a cut to a 9-up wall, Tile names there, then the lower third, Q&A and crawl over the 9-up wall. Every row plays with no Motion set, so each pack's own motion is used.
- **Frame check:** each file is judged with `recording-pixel-verdict.py`, which checks the QA counter for dropped, repeated or reordered frames.

| Pack | Segments | Pixel verdict |
|---|---|---|
| corporate-clarity | tile names 2-up, 9-up, lower third, Q&A | PASS |
| esports-neon | tile names 2-up, 9-up, lower third, Q&A | PASS |
| minimal-line | tile names 2-up, 9-up, lower third, Q&A | PASS |
| news-signal | tile names 2-up, 9-up, lower third, Q&A, crawl | PASS |
| oh2 | tile names 2-up, 9-up, Q&A | PASS |
| sports-kinetic | tile names 2-up, 9-up, lower third, Q&A | PASS |
| studio-hour | tile names 2-up, 9-up, lower third, Q&A, crawl | PASS |
| talk-studio | tile names 2-up, 9-up, lower third, Q&A | PASS |
| worship-grace | tile names 2-up, 9-up, lower third, Q&A | PASS |

- **Skipped segments:** a pack with no lower third or crawl template skips that segment.
- **9-up wall:** it shows 8 name plates, because Pro seats 8 Zoom feeds.
- **Visual check:** done on `studio-hour` (1 fps contact sheet). The lower third is caught mid-entrance, the Q&A builds in from its header and leaves as a collapsing strip, and the crawl runs.
- **Not yet watched:** the other packs at full rate. The owner's eye on the reels is the acceptance for the look.

Reels: `D:\dev\_qa\pack-motion-reel\<pack>.mp4`.

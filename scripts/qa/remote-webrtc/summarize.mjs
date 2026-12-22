// Summarises a run-whip-live.sh run: browser-measured glass-to-glass and A/V
// offset per phase, receiver stats, the harness's publisher line, and
// nvidia-smi samples inside each phase window.
// Usage: node summarize.mjs <resultsDir> <gpu.csv> <harness.log>
import fs from "node:fs";
import path from "node:path";

const [resultsDir, gpuCsv, harnessLog] = process.argv.slice(2);
const pct = (a, q) => {
  if (!a || !a.length) return null;
  const s = [...a].sort((x, y) => x - y);
  return s[Math.min(s.length - 1, Math.floor(q * s.length))];
};
const f1 = (x) => (x === null || x === undefined || Number.isNaN(x) ? "-" : Number(x).toFixed(1));
const harness = fs.existsSync(harnessLog) ? fs.readFileSync(harnessLog, "utf8") : "";
const gpuRows = fs.existsSync(gpuCsv)
  ? fs.readFileSync(gpuCsv, "utf8").trim().split(/\r?\n/).map((l) => l.split(",").map((x) => x.trim()))
  : [];
const toMs = (s) => Date.parse(s.replace(/\//g, "-").replace(" ", "T"));

for (const file of fs.readdirSync(resultsDir).filter((f) => f.endsWith(".json")).sort()) {
  const r = JSON.parse(fs.readFileSync(path.join(resultsDir, file), "utf8"));
  const v = r.video || {};
  console.log(`\n=== ${r.phase} ===`);
  console.log(`video frames=${v.frames} decodeFailures=${v.decodeFailures} samples=${(v.presented || []).length}`);
  for (const key of ["received", "presented", "expectedDisplay"]) {
    const a = v[key] || [];
    console.log(`  ${key.padEnd(16)} p50=${f1(pct(a, 0.5))} p95=${f1(pct(a, 0.95))} p99=${f1(pct(a, 0.99))} max=${f1(pct(a, 1))} ms (n=${a.length})`);
  }
  const av = r.avOffsetMs || [];
  console.log(`  A/V offset (audio - video, + = audio late) median=${f1(pct(av, 0.5))} p5=${f1(pct(av, 0.05))} p95=${f1(pct(av, 0.95))} ms (clicks=${av.length}, byTrack=${JSON.stringify(r.audio && r.audio.clicksByTrack)})`);
  const clicks = (r.audio && r.audio.clicks || []).filter((c) => String(c.track) === String(r.audio.programTrackIndex)).map((c) => c.latencyMs);
  console.log(`  Program audio output latency p50=${f1(pct(clicks, 0.5))} p95=${f1(pct(clicks, 0.95))} ms`);
  for (const [k, s] of Object.entries(r.stats || {})) {
    if (k.startsWith("codec:")) continue;
    if (typeof s !== "object") { console.log(`  ${k}=${f1(s)}`); continue; }
    console.log(`  ${k}: lost=${s.packetsLost} nack=${s.nackCount ?? "-"} pli=${s.pliCount ?? "-"} decoded=${s.framesDecoded ?? "-"} dropped=${s.framesDropped ?? "-"} fps=${s.framesPerSecond ?? "-"} freezes=${s.freezeCount ?? "-"}/${f1(s.totalFreezesDuration)}s decodeMs=${f1(s.decodeMsAvg)} jitterBufMs=${f1(s.jitterBufferMsAvg)} target=${f1(s.jitterBufferTargetMsAvg)} concealed=${s.concealedSamples ?? "-"}/${s.totalSamplesReceived ?? "-"} ${s.frameWidth ? s.frameWidth + "x" + s.frameHeight : ""} ${s.decoderImplementation || ""}`);
  }
  if ((r.errors || []).length) console.log(`  errors: ${r.errors.join(" | ")}`);
  const line = harness.split(/\r?\n/).find((l) => l.includes(`[whip-live] phase=${r.phase} window=`));
  if (line) {
    console.log(`  publisher: ${line.replace(/^.*?seconds=/, "seconds=")}`);
    const m = line.match(/window="([^"]+)"\.\."([^"]+)"/);
    if (m && gpuRows.length) {
      const a = toMs(m[1]), b = toMs(m[2]);
      const rows = gpuRows.filter((row) => { const t = toMs(row[0].split(".")[0]); return t >= a && t <= b; });
      const col = (i) => rows.map((row) => Number(row[i])).filter((x) => !Number.isNaN(x));
      const mean = (x) => (x.length ? x.reduce((p, c) => p + c, 0) / x.length : null);
      console.log(`  nvidia-smi (n=${rows.length}): gpu=${f1(mean(col(1)))}% nvenc=${f1(mean(col(2)))}% sessions max=${Math.max(0, ...col(3))} nvencLatencyUs=${f1(mean(col(4)))}`);
    }
  }
}

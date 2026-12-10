import { spawnSync } from "node:child_process";
import { judgeOutputCapture } from "./stream-timing-judge.mjs";

// The SRT receiver remuxes to TS without re-encoding. Its last audio PES
// group can be incomplete at Stop. The finalized recording has no such tail.
const [capture, ffprobe, expectedSeconds, destination] = process.argv.slice(2);
const runSeconds = Number(expectedSeconds);
if (!capture || !ffprobe || !Number.isFinite(runSeconds) || runSeconds <= 0 ||
    !["srt", "recording"].includes(destination)) {
  console.error("Usage: node check-output-timing.mjs CAPTURE FFPROBE EXPECTED_SECONDS (srt|recording)");
  process.exit(2);
}

try {
  const probe = spawnSync(ffprobe, [
    "-v", "error", "-show_entries", "stream=index,codec_type:packet=stream_index,pts_time,dts_time,flags",
    "-of", "json", capture
  ], { encoding: "utf8", timeout: 60_000, maxBuffer: 64 * 1024 * 1024 });
  if (probe.error) throw probe.error;
  if (probe.status !== 0) throw new Error(probe.stderr.trim() || `ffprobe exited ${probe.status}`);
  const { failures, report } = judgeOutputCapture(JSON.parse(probe.stdout), { runSeconds, destination });
  console.log(JSON.stringify(report));
  for (const failure of failures) console.error(failure);
  if (failures.length) process.exitCode = 1;
} catch (error) {
  console.error(error.message);
  process.exitCode = 1;
}

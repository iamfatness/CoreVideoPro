import { resolve } from "node:path";
import { pathToFileURL } from "node:url";
import { setTimeout as delay } from "node:timers/promises";

const sports = {
  basketball: { period: "Game", prefix: "Q" },
  football: { period: "Quarter", prefix: "Q" },
  hockeylacrosse: { period: "Period", prefix: "P" },
};

// Dakbot /data supplies the All Sport 5000 RTD fields as trimmed strings.
// Only forward times observed at the scorer's table. A lost serial or network
// link then holds the last confirmed time even if the bridge serves cached JSON.
export function readSample(data, sport) {
  const rules = sports[sport];
  if (!rules || data?.console !== "daktronics" || data.sport !== sport)
    throw new Error("Waiting for the selected Daktronics sport.");
  const text = String(data.MainClockTime ?? "").trim();
  const clock = /^(?:(\d{1,4}):([0-5]\d)|(\d{1,2}))(?:\.(\d{1,2}))?$/.exec(text);
  const home = String(data.HomeTeamScore ?? "").trim();
  const away = String(data.AwayTeamScore ?? "").trim();
  const period = String(data[rules.period] ?? "").trim();
  if (!clock || !/^\d{1,3}$/.test(home) || !/^\d{1,3}$/.test(away) || !/^\d{1,2}$/.test(period))
    throw new Error("Waiting for a complete time, period and both scores.");
  const seconds = clock[1] === undefined ? Number(clock[3]) : Number(clock[1]) * 60 + Number(clock[2]);
  const milliseconds = seconds * 1000 + Number((clock[4] ?? "").padEnd(3, "0"));
  if (milliseconds > 86400000) throw new Error("Clock exceeds 24 hours.");
  return { milliseconds, score: [Number(home), Number(away), rules.prefix + Number(period)] };
}

async function invoke(base, action, args) {
  const headers = { "Content-Type": "application/json" };
  if (process.env.COREVIDEO_CONTROL_TOKEN) headers.Authorization = "Bearer " + process.env.COREVIDEO_CONTROL_TOKEN;
  const reply = await fetch(new URL("/invoke", base), {
    method: "POST", headers,
    body: JSON.stringify({ action, args }), signal: AbortSignal.timeout(2500),
  });
  const result = await reply.json();
  if (!reply.ok || !result.ok) throw new Error(result.error ?? ("CoreVideo returned " + reply.status));
}

export function connect(feed, base, row, sport) {
  let lastTime;
  let lastScore;
  let lastConfirmed = -Infinity;
  return async function poll() {
    const response = await fetch(feed, { signal: AbortSignal.timeout(2000), cache: "no-store" });
    if (!response.ok) throw new Error("Feed returned " + response.status);
    const sample = readSample(await response.json(), sport);
    const heartbeat = performance.now() - lastConfirmed >= 5000;
    if (sample.milliseconds !== lastTime || heartbeat) {
      await invoke(base, "graphics.playlist.clock.sync", [row, sample.milliseconds, false]);
      lastTime = sample.milliseconds;
      lastConfirmed = performance.now();
    }
    const scoreKey = sample.score.join("/");
    if (scoreKey !== lastScore) {
      await invoke(base, "graphics.scoreboard.set", [row, ...sample.score]);
      lastScore = scoreKey;
    }
  };
}

if (process.argv[1] && import.meta.url === pathToFileURL(resolve(process.argv[1])).href) {
  const [feed, row, sport] = process.argv.slice(2);
  if (!row || !Object.hasOwn(sports, sport) || !/^https?:\/\//i.test(feed ?? "")) {
    console.error("Usage: node daktronics-scoreboard.mjs http://BRIDGE/data ROW_ID basketball|football|hockeylacrosse");
    process.exitCode = 2;
  } else {
    const poll = connect(feed, "http://127.0.0.1:8011", row, sport);
    let previousMessage = "";
    for (;;) {
      let message;
      try { await poll(); message = "Following the scorer’s table. Press Ctrl+C to disconnect."; }
      catch (error) { message = error.message; }
      if (message !== previousMessage) console.log(message);
      previousMessage = message;
      await delay(250);
    }
  }
}

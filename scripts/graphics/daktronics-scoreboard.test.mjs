import test from "node:test";
import assert from "node:assert/strict";
import { createServer } from "node:http";
import { connect, readSample } from "./daktronics-scoreboard.mjs";

const report = { console: "daktronics", sport: "basketball", MainClockTime: "8:24",
  HomeTeamScore: " 17", AwayTeamScore: "12", Game: "2" };

test("reads whole seconds and tenths for each supported sport", () => {
  assert.deepEqual(readSample(report, "basketball"), { milliseconds: 504000, score: [17, 12, "Q2"] });
  assert.deepEqual(readSample({ ...report, sport: "hockeylacrosse", Period: "3", MainClockTime: "04.6" }, "hockeylacrosse"),
    { milliseconds: 4600, score: [17, 12, "P3"] });
  assert.equal(readSample({ ...report, sport: "football", Quarter: "4" }, "football").score[2], "Q4");
  for (const invalid of [{ Game: "" }, { AwayTeamScore: "" }, { MainClockTime: "1:65" }, { console: "colorado" }])
    assert.throws(() => readSample({ ...report, ...invalid }, "basketball"));
});

test("polls a simulated bridge, deduplicates and retries a refused score without moving the clock", async t => {
  async function serve(handler) {
    const server = createServer(handler);
    await new Promise(resolve => server.listen(0, "127.0.0.1", resolve));
    t.after(() => new Promise(resolve => server.close(resolve)));
    return "http://127.0.0.1:" + server.address().port;
  }
  let sample = { ...report };
  const feed = await serve((req, res) => res.end(JSON.stringify(sample)));
  const commands = [];
  let refuse = true;
  const studio = await serve(async (req, res) => {
    let body = "";
    for await (const chunk of req) body += chunk;
    const command = JSON.parse(body); commands.push(command);
    if (refuse && command.action === "graphics.scoreboard.set") {
      refuse = false; res.writeHead(422); res.end('{"ok":false,"error":"Busy"}');
    } else res.end('{"ok":true}');
  });
  const poll = connect(feed, studio, "game-1", "basketball");
  await assert.rejects(poll(), /Busy/);
  await poll(); await poll();
  assert.equal(commands.length, 3);
  assert.deepEqual(commands[0].args, ["game-1", 504000, false]);
  assert.deepEqual(commands[1], commands[2]);
  sample.MainClockTime = "8:23"; await poll();
  assert.equal(commands.length, 4);
  assert.deepEqual(commands[3].args, ["game-1", 503000, false]);
  sample.MainClockTime = ""; await assert.rejects(poll()); assert.equal(commands.length, 4);
});

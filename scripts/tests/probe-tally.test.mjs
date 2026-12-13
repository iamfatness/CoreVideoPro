import { test } from "node:test";
import assert from "node:assert/strict";
import { parsePublishLines, stateFor, transitions, pair, stats } from "../probe-tally.mjs";

const log = [
  "[2026-12-13T08:22:50Z] [pid=1 role=app] tally: fact received rev=3 at=1000.000 previewRev=2 via=fact status=live program=1685 preview=2201 known=1685,2201 publishAt=1000.050",
  "[2026-12-13T08:22:51Z] [pid=1 role=app] tally: status sending",
  "[2026-12-13T08:22:52Z] [pid=1 role=app] tally: fact received rev=4 at=2000.000 previewRev=3 via=fact status=live program=1685 preview=- known=1685,2201 publishAt=2000.040",
  "[2026-12-13T08:22:52Z] [pid=1 role=app] tally: fact received rev=5 at=2080.000 previewRev=3 via=fact status=live program=2201 preview=1685 known=1685,2201 publishAt=2080.030",
  "[2026-12-13T08:22:59Z] [pid=1 role=app] tally: fact received rev=5 at=9000.000 previewRev=3 via=none status=no-core program=- preview=- known=- publishAt=9000.000",
].join("\n");

test("parses only the publish lines, with empty lists as -", () => {
  const lines = parsePublishLines(log);
  assert.equal(lines.length, 4);
  assert.deepEqual(lines[1], { rev: 4, at: 2000, previewRev: 3, via: "fact", status: "live", program: [1685], preview: [], known: [1685, 2201], publishAt: 2000.04 });
  assert.equal(stateFor(lines[1], "2201"), "clear");
  assert.equal(stateFor(lines[0], "2201"), "preview");
  assert.equal(stateFor(lines[3], "1685"), "no-core");
  assert.equal(stateFor(lines[0], "999"), "not-found");
});

test("pairs each socket transition with the latest matching log transition before it", () => {
  const lines = parsePublishLines(log);
  const msgs = {
    "2201": [
      { t: 1010, state: "preview" }, { t: 2010, state: "preview" }, // heartbeat repeat collapses
      { t: 2090, state: "program" },                                // the clear at 2000 was coalesced away
      { t: 9010, state: "no-core" }, { t: 14000, state: "stale" },  // stale is the Worker's own timing
    ],
  };
  assert.equal(transitions(msgs["2201"]).length, 4);
  const { pairs, unmatched } = pair(lines, msgs);
  assert.deepEqual(unmatched, []);
  assert.deepEqual(pairs.map((p) => [p.state, p.factToPushMs, p.coalescedBefore]), [["preview", 10, 0], ["program", 10, 1], ["no-core", 10, 0]]);
});

test("nearest-rank percentiles", () => {
  const s = stats([5, 1, 4, 2, 3, 10, 9, 8, 7, 6, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20]);
  assert.deepEqual([s.n, s.p50, s.p95, s.max, s.min], [20, 10, 19, 20, 1]);
});

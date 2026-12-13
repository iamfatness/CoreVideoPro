import { describe, expect, test } from "vitest";
import { acceptPublish, stateForPin, validatePublish } from "./tallyState.mjs";

const body = (o = {}) => ({ v: 1, session: "s1", seq: 1, status: "live", program: [], preview: [], known: [], ...o });
const show = (o = {}) => {
  const r = validatePublish(body(o));
  expect(r.ok).toBe(true);
  return acceptPublish(null, r.value, 0).next;
};

describe("stateForPin", () => {
  test("program wins over preview", () => {
    expect(stateForPin(show({ program: [1685], preview: [1685] }), 1685, 100).state).toBe("program");
  });
  test("preview", () => {
    expect(stateForPin(show({ preview: [7] }), 7, 100).state).toBe("preview");
  });
  test("known but on neither is clear", () => {
    expect(stateForPin(show({ known: [2201] }), 2201, 100).state).toBe("clear");
  });
  test("unknown pin is not-found", () => {
    expect(stateForPin(show({ known: [2201] }), 9, 100).state).toBe("not-found");
  });
  test("no publish yet is no-show", () => {
    expect(stateForPin(null, 1685, 0).state).toBe("no-show");
  });
  test("older than 5 s is stale even if last was program", () => {
    const s = show({ program: [1685] });
    expect(stateForPin(s, 1685, 5000).state).toBe("program");
    const r = stateForPin(s, 1685, 5001);
    expect(r.state).toBe("stale");
    expect(r.ageMs).toBe(5001);
  });
  test("off does not go stale; live/no-core/no-meeting do", () => {
    expect(stateForPin(show({ status: "off" }), 1, 10000).state).toBe("off");
    expect(stateForPin(show({ status: "no-core" }), 1, 10000).state).toBe("stale");
    expect(stateForPin(show({ status: "no-meeting" }), 1, 10000).state).toBe("stale");
    expect(stateForPin(show({ status: "live" }), 1, 10000).state).toBe("stale");
  });
  test("status off/no-meeting/no-core pass through", () => {
    for (const status of ["off", "no-meeting", "no-core"]) {
      expect(stateForPin(show({ status, program: [1685] }), 1685, 10).state).toBe(status);
    }
  });
});

describe("acceptPublish", () => {
  test("newer session supersedes; older session gets 409", () => {
    const a = acceptPublish(null, validatePublish(body({ session: "A" })).value, 0);
    expect(a).toMatchObject({ accept: true, status: 200 });
    const b = acceptPublish(a.next, validatePublish(body({ session: "B", seq: 0 })).value, 1);
    expect(b).toMatchObject({ accept: true, status: 200 });
    expect(b.next.session).toBe("B");
    const old = acceptPublish(b.next, validatePublish(body({ session: "A", seq: 99 })).value, 2);
    expect(old).toMatchObject({ accept: false, status: 409 });
    expect(old.next).toBe(b.next);
  });
  test("older seq in same session ignored with 200", () => {
    const a = acceptPublish(null, validatePublish(body({ seq: 5 })).value, 0);
    const r = acceptPublish(a.next, validatePublish(body({ seq: 4, program: [1] })).value, 1);
    expect(r).toMatchObject({ accept: false, status: 200 });
    expect(r.next).toBe(a.next);
  });
  test("accepted publish refreshes receivedAtMs and sets", () => {
    const a = acceptPublish(null, validatePublish(body({ program: [3] })).value, 10);
    expect(a.next.receivedAtMs).toBe(10);
    expect(a.next.program).toBeInstanceOf(Set);
  });
});

describe("validatePublish", () => {
  test("rejects non-integer pins, >512 entries, bad status", () => {
    expect(validatePublish(body({ program: [1.5] })).ok).toBe(false);
    expect(validatePublish(body({ program: ["1"] })).ok).toBe(false);
    expect(validatePublish(body({ known: [-1] })).ok).toBe(false);
    expect(validatePublish(body({ known: [100000000] })).ok).toBe(false);
    expect(validatePublish(body({ known: Array.from({ length: 513 }, (_, i) => i) })).ok).toBe(false);
    expect(validatePublish(body({ known: Array.from({ length: 512 }, (_, i) => i) })).ok).toBe(true);
    expect(validatePublish(body({ status: "bogus" })).ok).toBe(false);
    expect(validatePublish(body({ v: 2 })).ok).toBe(false);
    expect(validatePublish(body({ seq: -1 })).ok).toBe(false);
    expect(validatePublish(body({ session: "x".repeat(65) })).ok).toBe(false);
    expect(validatePublish(body({ session: "" })).ok).toBe(false);
    expect(validatePublish(null).ok).toBe(false);
    expect(validatePublish([]).ok).toBe(false);
    expect(validatePublish(body({ seq: Number.MAX_SAFE_INTEGER + 1 })).ok).toBe(false);
    expect(validatePublish(body({ seq: NaN })).ok).toBe(false);
    expect(validatePublish(body({ seq: undefined })).ok).toBe(false);
    expect(validatePublish(body({ status: undefined })).ok).toBe(false);
    expect(validatePublish(body({ known: undefined })).ok).toBe(false);
    expect(validatePublish(body({ session: undefined })).ok).toBe(false);
    const bad = validatePublish(body({ status: "x" }));
    expect(bad.status).toBe(400);
  });
});

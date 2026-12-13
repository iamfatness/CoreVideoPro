// @vitest-environment node
import { describe, expect, it } from "vitest";
import { createPageState, onMessage, onResume, onTick, reconnectDelayMs, render } from "./pageLogic.mjs";

const NON_TALLY = ["not-found", "stale", "off", "no-meeting", "no-core", "no-show", "offline"];

describe("tally page logic", () => {
  it("watchdogShowsOfflineAfterSixSecondsWithoutMessage", () => {
    let s = createPageState(1685);
    expect(render(s).state).toBe("offline");
    s = onMessage(s, { state: "clear", ageMs: 0 }, 1000);
    expect(render(onTick(s, 6999)).colourClass).toBe("clear");
    s = onTick(s, 7000);
    expect(render(s)).toMatchObject({ state: "offline", word: "NO SIGNAL", colourClass: "unknown" });
    // A fresh message brings the colour back.
    s = onMessage(s, { state: "program", ageMs: 0 }, 7100);
    expect(render(s).colourClass).toBe("program");
  });

  it("pongKeepsLinkButNotAColour", () => {
    let s = createPageState(1685);
    s = onMessage(s, { state: "off", ageMs: 0 }, 0);
    s = onMessage(s, "pong", 5000);
    s = onTick(s, 10_000);
    expect(render(s).state).toBe("off");
    // A colour with only pongs (studio silent) is not trusted after 6 s.
    s = onMessage(s, { state: "clear", ageMs: 100 }, 10_000);
    s = onMessage(s, "pong", 14_000);
    s = onTick(s, 16_000);
    const r = render(s);
    expect(r.state).toBe("stale");
    expect(r.colourClass).toBe("unknown");
    expect(r.line).toBe("Lost touch with the studio 6 s ago. Don't trust this screen.");
  });

  it("resumeClearsColourUntilFreshMessage", () => {
    let s = createPageState(1685);
    s = onMessage(s, { state: "program", ageMs: 0 }, 1000);
    s = onResume(s);
    expect(render(s).colourClass).toBe("unknown");
    s = onTick(s, 1100);
    expect(render(s).colourClass).toBe("unknown");
    s = onMessage(s, "pong", 1200);
    expect(render(s).colourClass).toBe("unknown");
    s = onMessage(s, { state: "preview", ageMs: 0 }, 1300);
    expect(render(s).colourClass).toBe("preview");
  });

  it("unknownStatesNeverUseTallyColour", () => {
    for (const state of NON_TALLY) {
      const s = state === "offline" ? createPageState(1685) : onMessage(createPageState(1685), { state, ageMs: 0 }, 0);
      expect(render(s).state).toBe(state);
      expect(render(s).colourClass, state).toBe("unknown");
    }
    for (const state of ["program", "preview", "clear"]) {
      expect(render(onMessage(createPageState(1), { state, ageMs: 0 }, 0)).colourClass).toBe(state);
    }
    // Garbage is ignored, it never refreshes the watchdog or sets a colour.
    let s = onMessage(createPageState(1), { state: "green", ageMs: 0 }, 0);
    expect(render(s).colourClass).toBe("unknown");
    s = onMessage(s, "not json", 0);
    expect(render(s).state).toBe("offline");
  });

  it("wordsMatchSpec", () => {
    const at = (state, ageMs = 0) => render(onMessage(createPageState(1685), { state, ageMs }, 0));
    expect(at("program")).toEqual({ state: "program", word: "ON AIR", line: "You are on Program", colourClass: "program" });
    expect(at("preview")).toEqual({ state: "preview", word: "GET READY", line: "You are on Preview", colourClass: "preview" });
    expect(at("clear")).toEqual({ state: "clear", word: "OFF AIR", line: "You are not on Program or Preview", colourClass: "clear" });
    expect(at("not-found")).toMatchObject({
      word: "NOT FOUND",
      line: "No one in the meeting has 1685 in their Zoom name. Add it to your name, or ask the producer.",
    });
    expect(at("stale", 12_400)).toMatchObject({ word: "NO SIGNAL", line: "Lost touch with the studio 12 s ago. Don't trust this screen." });
    expect(at("off")).toMatchObject({ word: "TALLY OFF", line: "The studio has not turned tally on" });
    expect(at("no-show")).toMatchObject({ word: "WAITING", line: "The studio hasn't connected yet" });
    expect(at("no-meeting")).toMatchObject({ word: "WAITING", line: "The studio isn't in the meeting right now" });
    expect(at("no-core")).toMatchObject({ word: "WAITING", line: "The studio isn't in the meeting right now" });
    expect(render(createPageState(1685))).toMatchObject({ word: "NO SIGNAL", line: "This device lost its connection. Reconnecting…" });
  });

  it("reconnectBackoffSequence", () => {
    expect([0, 1, 2, 3, 4, 5, 50].map(reconnectDelayMs)).toEqual([500, 1000, 2000, 4000, 5000, 5000, 5000]);
  });
});

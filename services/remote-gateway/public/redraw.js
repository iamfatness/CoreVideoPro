// Rebuild a page section only when what it shows changed. CVP pushes a state frame about twice a
// second even when nothing visible moves; rebuilding buttons on each one replaced the element under
// the operator's pointer between press and release, and the click was lost (rehearsal 2026-12-20:
// lower-third Out). Pure: no DOM, so node --test can exercise it.
export class Redraw {
  constructor() { this.sigs = new Map(); }
  /** Runs build() when sig (any JSON-able value) differs from the last one drawn for key. Returns whether it ran. */
  when(key, sig, build) {
    const s = JSON.stringify(sig);
    if (this.sigs.get(key) === s) return false;
    this.sigs.set(key, s);
    build();
    return true;
  }
  invalidate(key) { if (key === undefined) this.sigs.clear(); else this.sigs.delete(key); }
}

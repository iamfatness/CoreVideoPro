// The "secret shown once" guard as plain state, no DOM: console.js (showSecret) drives it, and
// test/pages.test.ts checks it directly.
//
// Rules (Task 12 design rulings):
// - A secret counts as copied only when the clipboard write succeeded, or when the person copied or
//   selected the whole value themselves. The page's own select() (the fallback after a failed write)
//   never counts.
// - Done on a secret not yet copied asks first. Close anyway closes it.
// - The tracker counts secrets still on screen and not copied; the page asks before leaving only
//   while that count is above zero. Copying or closing a secret takes it off the count, once.

/** Counts the secrets on screen that nobody has copied yet. */
export function createSecretTracker() {
  let pending = 0;
  return {
    get pending() {
      return pending;
    },
    add() {
      pending++;
    },
    remove() {
      pending = Math.max(0, pending - 1);
    },
  };
}

/** One secret's state. Every method is safe to call more than once. */
export function secretState(tracker) {
  let copied = false;
  let closed = false;
  tracker.add();
  function markCopied() {
    if (copied) return false;
    copied = true;
    if (!closed) tracker.remove();
    return true;
  }
  function close() {
    if (closed) return;
    closed = true;
    if (!copied) tracker.remove();
  }
  return {
    get copied() {
      return copied;
    },
    get closed() {
      return closed;
    },
    /** navigator.clipboard.writeText resolved. */
    copySucceeded: markCopied,
    /** The write failed: nothing is copied, whatever the page selects next. */
    copyFailed() {
      return false;
    },
    /** A `copy` event from the person (Ctrl+C, the context menu). */
    userCopied: markCopied,
    /** A `select` event: counts only when the person made it and it covers the whole value. */
    selected(byPerson, whole) {
      return byPerson && whole ? markCopied() : false;
    },
    /** Done: "close" when copied, else "ask" (the not-copied check). */
    done() {
      if (copied) {
        close();
        return "close";
      }
      return "ask";
    },
    /** "Close anyway" in the check, or the secret being removed for any other reason. */
    closeAnyway: close,
  };
}

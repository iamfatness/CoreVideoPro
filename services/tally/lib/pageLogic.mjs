// The page state machine lives in public/pageLogic.mjs because the page imports it as a
// static asset (/pageLogic.mjs). This re-export is the one name tests and tools use, so
// there is a single copy of the logic.
export * from "../public/pageLogic.mjs";

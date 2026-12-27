// How machine activity changes a CEF acceptance verdict (#1609; coordinator ruling 2026-12-26).
//
// Load can only add defects, so it never takes a PASS away:
//   - recording PASS, machine activity TAINTED -> PASS, with the overlapping load listed (loadDuringRun);
//   - recording FAIL, machine activity TAINTED -> TAINTED (the failure says nothing about CVP), the
//     recording's own verdict kept as judgedVerdict;
//   - CLEAN, or a verdict that is not PASS / FAIL (NOT JUDGED) -> unchanged.
// UNKNOWN / INCOMPLETE machine activity is handled by the caller as a run error (never a clean pass).

/**
 * @param {{ verdict: string, machineActivity?: { verdict: string, overlapping?: Array<{category: string, what: string}> } }} result
 * @returns {{ verdict: string, judgedVerdict?: string, loadDuringRun?: Array<{category: string, what: string}> }}
 */
export function applyMachineActivity(result) {
  const activity = result.machineActivity;
  if (!activity || activity.verdict !== 'TAINTED') return { verdict: result.verdict };
  const overlapping = activity.overlapping ?? [];
  if (result.verdict === 'PASS') return { verdict: 'PASS', loadDuringRun: overlapping };
  if (result.verdict === 'FAIL') return { verdict: 'TAINTED', judgedVerdict: 'FAIL', loadDuringRun: overlapping };
  return { verdict: result.verdict, loadDuringRun: overlapping };
}

/** The runner's exit code: 0 PASS without errors, 3 stopped for the owner, 4 TAINTED, else 1. */
export function exitCodeFor(result, ownerStop) {
  if (ownerStop) return 3;
  if (result.verdict === 'TAINTED') return 4;
  return result.verdict === 'PASS' && (result.errors ?? []).length === 0 ? 0 : 1;
}

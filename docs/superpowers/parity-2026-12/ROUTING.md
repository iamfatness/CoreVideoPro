# Model routing for Mac parity work (owner request, 2026-12-02)

Every plan task and every spec work package names the model for its implementer and its reviewer, so the
controller can route work without re-deciding. Models: `haiku`, `sonnet`, `opus`, `fable` (most capable,
several times the cost).

## Rubric

| Kind of work | Implementer | Reviewer |
|---|---|---|
| Design: specs, plans, cross-area consolidation, deciding a workflow | fable | fable (independent) |
| Real-time / concurrency core: frame buffer, delivery clocks, pacing, lock ordering, Metal resource lifetime, anything that can put torn, late or stale video or audio on air | opus | opus, adversarial; escalate either seat to fable after two failed review rounds |
| Shared `native/src` change that also ships on Windows | opus | opus |
| Security-sensitive: credentials, redaction, network listeners, import of untrusted files, entitlements, signing | opus | opus, plus a fable pass before release |
| Mac shell feature from a precise plan (Swift models, views, control actions) with tests specified | sonnet | sonnet; opus if it touches on-air state or persistence migration |
| Port of existing Windows logic to Swift with shared test vectors | sonnet | sonnet |
| Mechanical: renames, fixtures, docs, test-only retries, script wording, contract regeneration | haiku or sonnet | sonnet (haiku for a re-check of a small fix) |
| Root-causing a failure with no known cause (flaky test, CI-only failure, perf regression) | opus | opus |
| Measurement runs on a quiet Mac | opus | none (results reviewed by the controller) |

## Rules
- Routing is per task, never one model for a whole spec or plan: the work inside one feature varies, so
  its tasks get different models. The route is a starting recommendation; the controller may change it at
  dispatch when the task turns out harder or easier than expected, and records why.
- Pick the least capable model that can do the task reliably; say why in one clause.
- A task that fails review twice is re-routed one tier up (implementer first), and the plan is updated.
- Reviews of small fix commits use one tier below the original reviewer, never below sonnet for native code.
- The final whole-branch review of a spec's work is always fable.

## Format
In a plan, directly under each task's **Files** block:
`**Route:** implementer <model> — <why>; reviewer <model> — <why>`
In a spec, a section "Routing" with a table: work package | layer | implementer | reviewer | why.

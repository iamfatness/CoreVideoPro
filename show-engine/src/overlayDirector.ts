/**
 * The overlay director — derives everything textual that goes on screen: a
 * nameplate under each occupied position, the current audience question,
 * and the operator headline. This is the successor to the legacy SPX
 * client: CoreVideo Pro renders these through its own lower-third/overlay
 * engine now, so there is no template name, no field payload, and no
 * rundown transport, just the derived state a renderer needs.
 *
 * `update` is meant to be called every tick by a future orchestrator. Its
 * boolean return — whether the derived state actually changed — is the
 * whole point of the class: re-rendering an identical lower third would
 * restart its on-air animation while a person is mid-sentence, so change
 * detection compares the derived state structurally, field by field, never
 * by object identity.
 */

import type { Headline, MukanaQuestion } from "./contracts.js";
import type { LookResolution, Nameplate } from "./lookDirector.js";

export type QuestionOverlay = {
  askerName: string;
  text: string;
  tag: string;
  votes: number;
};

export type OverlayState = {
  nameplates: Nameplate[];
  /**
   * The feed's current question as DATA, whether or not it is requested on
   * screen (P1 Task 12) — exactly like `headline`. `questionVisible` alone
   * is the engine's request to show it; the host owns what is on air.
   */
  question: QuestionOverlay | null;
  questionVisible: boolean;
  headline: Headline | null;
  headlineVisible: boolean;
};

export type OverlayInput = {
  look: LookResolution | null;
  question: MukanaQuestion | null;
  questionVisible: boolean;
  headline: Headline | null;
  headlineVisible: boolean;
};

function emptyState(): OverlayState {
  return { nameplates: [], question: null, questionVisible: false, headline: null, headlineVisible: false };
}

function cloneNameplates(nameplates: readonly Nameplate[]): Nameplate[] {
  return nameplates.map((plate) => ({ ...plate, position: { ...plate.position } }));
}

function cloneHeadline(headline: Headline): Headline {
  return { ...headline };
}

/**
 * The question as data. P1 Task 12 stopped nulling it out while it is not
 * requested on screen: the shell renders it as an operator-owned rail row,
 * which must hold the text to be shown from the rail. An empty-text question
 * is still no question.
 */
function deriveQuestion(input: OverlayInput): QuestionOverlay | null {
  if (input.question === null) return null;
  if (input.question.text === "") return null;
  const { askerName, text, tag, votes } = input.question;
  return { askerName, text, tag, votes };
}

/**
 * Unlike `deriveQuestion`, this never nulls the text out for invisibility —
 * the headline is operator-driven, not derived, and an invisible headline
 * still carries its content so toggling visibility back on restores it
 * without the operator retyping it mid-show. `headlineVisible` alone tells
 * a renderer whether to draw it.
 */
function deriveHeadline(input: OverlayInput): Headline | null {
  return input.headline === null ? null : cloneHeadline(input.headline);
}

function deriveState(input: OverlayInput): OverlayState {
  const nameplates = input.look === null ? [] : cloneNameplates(input.look.nameplates);
  const question = deriveQuestion(input);
  const headline = deriveHeadline(input);
  // The operator's explicit request, verbatim (ohg.gfx.question.in/out). It is NEVER derived from
  // whether a question exists: a question arriving, changing or clearing is data and must not move
  // the request (P1 Task 12 fix: a feed gap used to read as hide-then-show and air a new question).
  return { nameplates, question, questionVisible: input.questionVisible, headline, headlineVisible: input.headlineVisible };
}

function nameplatesEqual(a: readonly Nameplate[], b: readonly Nameplate[]): boolean {
  if (a.length !== b.length) return false;
  for (let index = 0; index < a.length; index += 1) {
    const left = a[index];
    const right = b[index];
    if (left === undefined || right === undefined) return false;
    if (
      left.position.kind !== right.position.kind ||
      (left.position.kind === "box" &&
        right.position.kind === "box" &&
        left.position.box !== right.position.box) ||
      left.slot !== right.slot ||
      left.name !== right.name ||
      left.location !== right.location ||
      left.tone !== right.tone
    ) {
      return false;
    }
  }
  return true;
}

function questionsEqual(a: QuestionOverlay | null, b: QuestionOverlay | null): boolean {
  if (a === null || b === null) return a === b;
  return a.askerName === b.askerName && a.text === b.text && a.tag === b.tag && a.votes === b.votes;
}

function headlinesEqual(a: Headline | null, b: Headline | null): boolean {
  if (a === null || b === null) return a === b;
  return a.name === b.name && a.location === b.location;
}

function statesEqual(a: OverlayState, b: OverlayState): boolean {
  return (
    nameplatesEqual(a.nameplates, b.nameplates) &&
    questionsEqual(a.question, b.question) &&
    a.questionVisible === b.questionVisible &&
    headlinesEqual(a.headline, b.headline) &&
    a.headlineVisible === b.headlineVisible
  );
}

/**
 * Holds the currently published overlay state and reports, on each
 * `update`, whether that state actually changed. No I/O: purely an
 * in-memory derivation over its last known state.
 */
export class OverlayDirector {
  private current: OverlayState = emptyState();

  state(): OverlayState {
    return {
      nameplates: cloneNameplates(this.current.nameplates),
      question: this.current.question === null ? null : { ...this.current.question },
      questionVisible: this.current.questionVisible,
      headline: this.current.headline === null ? null : cloneHeadline(this.current.headline),
      headlineVisible: this.current.headlineVisible
    };
  }

  update(input: OverlayInput): boolean {
    const next = deriveState(input);
    const changed = !statesEqual(this.current, next);
    this.current = next;
    return changed;
  }

  reset(): void {
    this.current = emptyState();
  }
}

// Seat summary for one organisation (R12, R44). STUB until grants and seat pools land (Task 6),
// which replaces this file: a new organisation has no seats, so every count is zero for now.

export type SeatCounts = { purchased: number; granted: number; in_use: number; available: number };
export type SeatSummary = { pro: SeatCounts; edge: SeatCounts; volt: { on: boolean } };

const zero = (): SeatCounts => ({ purchased: 0, granted: 0, in_use: 0, available: 0 });

export async function seatSummary(_db: D1Database, _org_id: string): Promise<SeatSummary> {
  return { pro: zero(), edge: zero(), volt: { on: false } };
}

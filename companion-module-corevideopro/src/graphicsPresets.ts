import { combineRgb, type CompanionFeedbackDefinitions, type CompanionPresetDefinitions } from '@companion-module/base'

// Tally colours match the app: StudioAirBrush red #E5433F, StudioLiveBrush #22C86E, StudioProgramBrush #E8A41F.
export const TALLY_RED = combineRgb(0xe5, 0x43, 0x3f)
export const TALLY_GREEN = combineRgb(0x22, 0xc8, 0x6e)
export const TALLY_AMBER = combineRgb(0xe8, 0xa4, 0x1f)
// Held (graphics operate P2): off air, suspended under a Full screen or waiting for a slot. The app dims a held chip
// (StudioDimBrush #5C656B), and amber is already Update pending, so held takes the app's dim grey.
export const TALLY_HELD = combineRgb(0x5c, 0x65, 0x6b)

// Armed (graphics operate P4): a Tile names row whose group is up but no plate is drawn yet (no multi-up scene). It is NOT on Program,
// so it is a dim red: TALLY_RED at 50 % over the dark button face (Companion has no alpha, so the blend is computed here).
const BUTTON_FACE = 40
const blend = (c: number): number => Math.round((c + BUTTON_FACE) / 2)
export const TALLY_ARMED = combineRgb(blend(0xe5), blend(0x43), blend(0x3f))

const white = combineRgb(255, 255, 255)
const black = combineRgb(0, 0, 0)
const dark = combineRgb(40, 40, 40)

type RowFlag = 'onProgram' | 'onPreview' | 'updatePending' | 'held' | 'armed'

interface GfxRow {
	id: string
	name: string
	kind: string
	hotkey: string
	onProgram: boolean
	onPreview: boolean
	updatePending: boolean
	held: boolean
	armed: boolean
}
interface GfxLayout {
	id: string
	name: string
	hotkey: string
}

function str(v: unknown): string {
	return typeof v === 'string' ? v : ''
}

function records(v: unknown): Record<string, unknown>[] {
	if (!Array.isArray(v)) return []
	return v.filter((r): r is Record<string, unknown> => !!r && typeof r === 'object' && str((r as Record<string, unknown>).id) !== '')
}

export function graphicsRows(state: Record<string, unknown>): GfxRow[] {
	return records(state.graphicsPlaylist).map((r) => ({
		id: str(r.id),
		name: str(r.name),
		kind: str(r.kind),
		hotkey: str(r.hotkey),
		onProgram: r.onProgram === true,
		onPreview: r.onPreview === true,
		updatePending: r.updatePending === true,
		held: r.held === true,
		armed: r.armed === true,
	}))
}

export function graphicsLayouts(state: Record<string, unknown>): GfxLayout[] {
	return records(state.graphicsLayouts).map((r) => ({ id: str(r.id), name: str(r.name), hotkey: str(r.hotkey) }))
}

/** Changes only when ids, names or hotkeys change (not on tally flips), so presets rebuild rarely. */
export function graphicsSignature(state: Record<string, unknown>): string {
	return JSON.stringify([
		graphicsRows(state).map((r) => [r.id, r.name, r.hotkey]),
		graphicsLayouts(state).map((l) => [l.id, l.name, l.hotkey]),
	])
}

const label = (name: string, hotkey: string): string => (hotkey ? `${name}\\n${hotkey}` : name)

export function buildGraphicsPresets(state: Record<string, unknown>): CompanionPresetDefinitions {
	const presets: CompanionPresetDefinitions = {}
	for (const row of graphicsRows(state)) {
		const n = row.name || row.id
		// Armed sits under Preview and Program: a drawn plate (onProgram) is red, an armed group that draws nothing yet is dim red.
		const armedFeedback = row.kind === 'tileNames' ? [{ feedbackId: `graphicsRowArmed${row.id}`, options: {}, style: { bgcolor: TALLY_ARMED, color: white } }] : []
		presets[`gfx-${row.id}-toggle`] = {
			type: 'button',
			category: 'Graphics rows',
			name: `${n}: toggle`,
			style: { text: label(n, row.hotkey), size: '14', color: white, bgcolor: dark },
			steps: [{ down: [{ actionId: 'graphics.row.toggle', options: { rowId: row.id } }], up: [] }],
			feedbacks: [
				// Later feedback wins in Companion: Program (red) goes last so it beats Preview (green), and both beat held (grey).
				{ feedbackId: `graphicsRowHeld${row.id}`, options: {}, style: { bgcolor: TALLY_HELD, color: white } },
				...armedFeedback,
				{ feedbackId: `graphicsRowOnPreview${row.id}`, options: {}, style: { bgcolor: TALLY_GREEN, color: black } },
				{ feedbackId: `graphicsRowOnProgram${row.id}`, options: {}, style: { bgcolor: TALLY_RED, color: white } },
			],
		}
		presets[`gfx-${row.id}-cue`] = {
			type: 'button',
			category: 'Graphics rows',
			name: `${n}: cue`,
			style: { text: `CUE\\n${n}`, size: '14', color: white, bgcolor: dark },
			steps: [{ down: [{ actionId: 'graphics.toPreview', options: { rowId: row.id } }], up: [] }],
			feedbacks: [{ feedbackId: `graphicsRowOnPreview${row.id}`, options: {}, style: { bgcolor: TALLY_GREEN, color: black } }],
		}
		presets[`gfx-${row.id}-update`] = {
			type: 'button',
			category: 'Graphics rows',
			name: `${n}: update on air`,
			style: { text: `UPDATE\\n${n}`, size: '14', color: white, bgcolor: dark },
			steps: [{ down: [{ actionId: 'graphics.row.update', options: { rowId: row.id } }], up: [] }],
			feedbacks: [{ feedbackId: `graphicsRowUpdatePending${row.id}`, options: {}, style: { bgcolor: TALLY_AMBER, color: black } }],
		}
	}
	presets['gfx-clear-all'] = {
		type: 'button',
		category: 'Graphics rows',
		name: 'Clear all graphics',
		style: { text: 'CLEAR\\nALL', size: '14', color: white, bgcolor: dark },
		steps: [{ down: [{ actionId: 'graphics.playOutAll', options: {} }], up: [] }],
		feedbacks: [],
	}
	for (const layout of graphicsLayouts(state)) {
		const n = layout.name || layout.id
		presets[`gfx-layout-${layout.id}`] = {
			type: 'button',
			category: 'Graphics layouts',
			name: `Layout: ${n}`,
			style: { text: label(n, layout.hotkey), size: '14', color: white, bgcolor: dark },
			steps: [{ down: [{ actionId: 'graphics.layout.cue', options: { layoutId: layout.id } }], up: [] }],
			feedbacks: [],
		}
	}
	return presets
}

/** Per-row boolean feedbacks; each reads the live state through `getState`. */
export function buildGraphicsFeedbacks(
	state: Record<string, unknown>,
	getState: () => Record<string, unknown>,
): CompanionFeedbackDefinitions {
	const defs: CompanionFeedbackDefinitions = {}
	for (const row of graphicsRows(state)) {
		const n = row.name || row.id
		const add = (id: string, name: string, bg: number, key: RowFlag): void => {
			defs[id] = {
				type: 'boolean',
				name,
				defaultStyle: { bgcolor: bg, color: white },
				options: [],
				callback: () => graphicsRows(getState()).some((r) => r.id === row.id && r[key]),
			}
		}
		add(`graphicsRowOnProgram${row.id}`, `Graphic on Program: ${n}`, TALLY_RED, 'onProgram')
		add(`graphicsRowOnPreview${row.id}`, `Graphic on Preview: ${n}`, TALLY_GREEN, 'onPreview')
		add(`graphicsRowUpdatePending${row.id}`, `Graphic update pending: ${n}`, TALLY_AMBER, 'updatePending')
		add(`graphicsRowHeld${row.id}`, `Graphic held off air: ${n}`, TALLY_HELD, 'held')
		add(`graphicsRowArmed${row.id}`, `Graphic armed, not on Program: ${n}`, TALLY_ARMED, 'armed')
	}
	return defs
}

export function graphicsFeedbackIds(state: Record<string, unknown>): string[] {
	return graphicsRows(state).flatMap((r) => [
		`graphicsRowOnProgram${r.id}`,
		`graphicsRowOnPreview${r.id}`,
		`graphicsRowUpdatePending${r.id}`,
		`graphicsRowHeld${r.id}`,
		`graphicsRowArmed${r.id}`,
	])
}

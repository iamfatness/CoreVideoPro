import { describe, expect, it } from 'vitest'
import { buildGraphicsFeedbacks, buildGraphicsPresets, graphicsFeedbackIds, graphicsSignature, TALLY_HELD, TALLY_RED } from './graphicsPresets.js'

const row = (id: string, name: string, extra: Record<string, unknown> = {}) => ({
	id, name, hotkey: 'F1', onProgram: false, onPreview: false, updatePending: false, held: false, ...extra,
})
const base = (): Record<string, unknown> => ({
	graphicsPlaylist: [row('a', 'Guest'), row('b', 'Title')],
	graphicsLayouts: [{ id: 'L1', name: 'Two shot', sceneId: 's', hotkey: 'Shift+F1' }],
})

describe('graphics presets', () => {
	it('buildsThreePresetsPerRowPlusClearAllAndLayouts', () => {
		const p = buildGraphicsPresets(base()) as Record<string, any>
		expect(Object.keys(p)).toHaveLength(2 * 3 + 1 + 1)
		expect(p['gfx-a-toggle'].steps[0].down[0]).toEqual({ actionId: 'graphics.row.toggle', options: { rowId: 'a' } })
		expect(p['gfx-a-toggle'].feedbacks.map((f: any) => f.feedbackId)).toEqual(['graphicsRowHelda', 'graphicsRowOnPreviewa', 'graphicsRowOnPrograma'])
		// Program (red) is last so it wins when a row is both on air and cued.
		const fbs = p['gfx-a-toggle'].feedbacks
		expect(fbs[fbs.length - 1].style.bgcolor).toBe(TALLY_RED)
		expect(p['gfx-a-toggle'].style.text).toContain('F1')
		expect(p['gfx-a-cue'].steps[0].down[0].actionId).toBe('graphics.toPreview')
		expect(p['gfx-a-update'].steps[0].down[0].actionId).toBe('graphics.row.update')
		expect(p['gfx-a-update'].feedbacks[0].feedbackId).toBe('graphicsRowUpdatePendinga')
		expect(p['gfx-clear-all'].steps[0].down[0].actionId).toBe('graphics.playOutAll')
		expect(p['gfx-layout-L1'].steps[0].down[0]).toEqual({ actionId: 'graphics.layout.cue', options: { layoutId: 'L1' } })
	})

	it('rowFeedbackIsTrueOnlyForThatRowsOnProgram', () => {
		let state: Record<string, unknown> = { ...base(), graphicsPlaylist: [row('a', 'Guest', { onProgram: true }), row('b', 'Title')] }
		const defs = buildGraphicsFeedbacks(state, () => state) as Record<string, any>
		expect(defs['graphicsRowOnPrograma'].callback()).toBe(true)
		expect(defs['graphicsRowOnProgramb'].callback()).toBe(false)
		expect(defs['graphicsRowOnPreviewa'].callback()).toBe(false)
		state = { ...state, graphicsPlaylist: [row('a', 'Guest', { updatePending: true }), row('b', 'Title')] }
		expect(defs['graphicsRowUpdatePendinga'].callback()).toBe(true)
		expect(defs['graphicsRowUpdatePendingb'].callback()).toBe(false)
	})

	it('heldRowLightsItsOwnDimFeedbackBeneathProgramAndPreview', () => {
		// P2: held = suspended under a Full screen or waiting for a slot. Off air, so never red; red and green go later and win.
		let state: Record<string, unknown> = { ...base(), graphicsPlaylist: [row('a', 'Guest', { held: true }), row('b', 'Title')] }
		const defs = buildGraphicsFeedbacks(state, () => state) as Record<string, any>
		expect(defs['graphicsRowHelda'].callback()).toBe(true)
		expect(defs['graphicsRowHeldb'].callback()).toBe(false)
		expect(defs['graphicsRowOnPrograma'].callback()).toBe(false)
		expect(defs['graphicsRowHelda'].defaultStyle.bgcolor).toBe(TALLY_HELD)
		expect(TALLY_HELD).not.toBe(TALLY_RED)
		state = { ...state, graphicsPlaylist: [row('a', 'Guest'), row('b', 'Title')] }
		expect(defs['graphicsRowHelda'].callback()).toBe(false)
		expect(graphicsFeedbackIds(state)).toContain('graphicsRowHelda')
	})

	it('renamingARowRebuildsItsPresetText', () => {
		const s1 = base()
		const s2 = { ...s1, graphicsPlaylist: [row('a', 'Host'), row('b', 'Title')] }
		expect(graphicsSignature(s1)).not.toBe(graphicsSignature(s2))
		expect((buildGraphicsPresets(s2) as Record<string, any>)['gfx-a-toggle'].style.text).toContain('Host')
		// tally flips do not change the signature
		const s3 = { ...s1, graphicsPlaylist: [row('a', 'Guest', { onProgram: true }), row('b', 'Title')] }
		expect(graphicsSignature(s3)).toBe(graphicsSignature(s1))
	})
})

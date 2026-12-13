import { readFileSync } from 'node:fs'
import { fileURLToPath } from 'node:url'
import { describe, expect, it } from 'vitest'

const here = (rel: string): string => fileURLToPath(new URL(rel, import.meta.url))

describe('companion module after the OHG show engine retirement (#1424)', () => {
	it('main.ts carries no OHG field handling', () => {
		const src = readFileSync(here('./main.ts'), 'utf8')
		for (const needle of ['ohg/', 'ohgFields', 'ohg_health_engine', 'OHG_TALLY_COLOR']) {
			expect(src).not.toContain(needle)
		}
	})

	it('the served manifest still carries the four ohg.gfx actions', () => {
		const manifest = JSON.parse(readFileSync(here('../../contracts/control.manifest.json'), 'utf8')) as {
			Actions: { Id: string }[]
		}
		const ids = manifest.Actions.map((a) => a.Id)
		expect(ids).toEqual(
			expect.arrayContaining(['ohg.gfx.question.in', 'ohg.gfx.question.out', 'ohg.gfx.headline.in', 'ohg.gfx.headline.out']),
		)
	})
})

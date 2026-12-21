// What each rebuilt page section shows, as a JSON-able signature (Redraw.when). Pure, so node --test can
// check that every visible input is in it: a field missing here is a section that goes stale.

/** TD scene rail: the scenes, which is on Program / Preview, the sources drawn in the thumbnails
 * (presence, look), Tile names (drawn on the Preview thumbnail) and pending taps. */
export function sceneSig(s, list, pending) {
  return [list, s.pgm, s.pvw, s.sources, s.tileNames, pending];
}

/** A1 strips: the strips, PFL availability, routing epoch, each source's tally, name, presence and look,
 * pending commands and the capabilities that enable buttons. */
export function stripSig(s, caps, pending) {
  return [s.audio.strips, s.audio.pfl, s.audio.routeEpoch,
    Object.values(s.sources).map(x => [x.id, x.tally, x.name, x.online, x.look ?? null]), pending, !!caps.pfl, !!caps.mixMinus];
}

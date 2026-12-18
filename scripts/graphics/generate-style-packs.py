#!/usr/bin/env python3
"""Generates the wave 1 style packs (graphics styles spec 6.3, slice 10).

Writes native/resources/graphics-packs/<id>/pack.json, palettes/*.json and
templates/*.json (the slice 7 pack format, docs/reference/graphics-packs.md). The JSON
files are the product (the core loads them); this script is how they were
authored, kept so a change to a shared convention (field names, motion,
placement) lands in every template at once. Run from the repo root:

    python scripts/graphics/generate-style-packs.py

Conventions (spec 6.2): colours are brand tokens; a raw hex colour appears only
on a node that says "fixed": true (a white LIVE dot, a highlight line). Fonts
are the pack's own OFL faces (fonts/; provenance in graphics-packs/SOURCE.md).
Every template stays inside the template limits (64 layers, 32 fields,
3000 ms of motion) and uses only primitives on main: text tracking, italic and
caps (P1), angled/multi-stop/radial gradients (P2), polygon and skew plates
(P3), shape shadow and glow (P4), and slice 8 motion: feathered reveals,
line/word builds and looping accents (P5-P7), with the expo-out / quint-out
pack easings, and true backdrop blur (P9: "glass" plates, compositor-blurred
Program behind a rounded rect; never imitated with a frosted fill).

Motion (#1420, pack motion style): each pack declares its choreography once, by
layer role, in pack.json `motion` (`pack_motion` below); every layer names its
`role` explicitly (the pack lint requires it), and the core turns the style into
per-layer motion per instance. Templates carry no per-layer motion of their own
except deliberate exceptions (the esports scanline glitch cut; the news name
bar's sweep is a `loop`, untouched by styles). Each template keeps a
template-level fade (ruling 12): what plays when a caller sends no motion style
or the row's Motion flattens the graphic (`layers: "whole"`).
"""
import json
import os
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
OUT = os.path.join(ROOT, 'native', 'resources', 'graphics-packs')


def tok(name):
    return {'token': 'brand.' + name}


def fld(name):
    return {'field': name}


# The closed role vocabulary (GraphicsMotionStyle.h kGraphicsLayerRoles, spec 6.1).
ROLES = ('plate', 'accent', 'primary', 'secondary', 'label', 'media', 'decoration', 'crawl')


def node(kind, ident, x, y, w, h, **props):
    # Every layer names its motion role (`role=`), so a pack style never relies on inference.
    n = {'id': ident, 'type': kind, 'x': x, 'y': y, 'width': w, 'height': h}
    n.update(props)
    return n


def group(ident, x, y, w, h, role, children, **props):
    return node('group', ident, x, y, w, h, role=role, children=children, **props)


def rect(ident, x, y, w, h, fill, **props):
    return node('rect', ident, x, y, w, h, fill=fill, **props)


def ellipse(ident, x, y, w, h, fill, **props):
    return node('ellipse', ident, x, y, w, h, fill=fill, **props)


def text(ident, x, y, w, h, value, font, size, weight, color, **props):
    n = node('text', ident, x, y, w, h, text=value, font=font, fontSize=size, fontWeight=weight,
             lineHeight=props.pop('lineHeight', 1.2), color=color, align=props.pop('align', 'left'),
             maxLines=props.pop('maxLines', 1), overflow=props.pop('overflow', 'ellipsis'))
    n.update(props)
    return n


def fixed(n):
    """Marks a node whose colours are deliberately raw hex (spec 6.2 lint)."""
    n['fixed'] = True
    return n


def motion(kind, start, duration, easing='ease-out', **extra):
    m = {'type': kind, 'startMs': start, 'durationMs': duration, 'easing': easing}
    m.update(extra)
    return m


def animate(n, i=None, o=None):
    n['animations'] = {}
    if i:
        n['animations']['in'] = i
    if o:
        n['animations']['out'] = o
    return n


def field(ident, default, required=False, max_length=256, kind='string'):
    f = {'id': ident, 'type': kind, 'default': default, 'bindable': True, 'maxLength': max_length}
    if required:
        f['required'] = True
    return f


def tokens_in(value, found):
    if isinstance(value, dict):
        if set(value) == {'token'}:
            found.add(value['token'])
        for v in value.values():
            tokens_in(v, found)
    elif isinstance(value, list):
        for v in value:
            tokens_in(v, found)


def count_layers(layers):
    return sum(1 + count_layers(n.get('children', [])) for n in layers)


def shadow_margin(layers):
    reach = 0
    for n in layers:
        s = n.get('shadow')
        if s and n['type'] != 'text':
            reach = max(reach, s.get('spread', 0) + 1.5 * s.get('blur', 0) + max(abs(s.get('dx', 0)), abs(s.get('dy', 0))) + 2)
        reach = max(reach, shadow_margin(n.get('children', [])))
    return int(-(-reach // 4) * 4)


def has_roles(layers):
    return any('role' in n or has_roles(n.get('children', [])) for n in layers)


def has_layer_motion(layers):
    return any('animations' in n or has_layer_motion(n.get('children', [])) for n in layers)


def check_roles(slug, layers):
    for n in layers:
        assert n.get('role') in ROLES, (slug, n['id'], n.get('role'))
        check_roles(slug, n.get('children', []))


def template(pack, slug, name, family, width, height, fields, layers, placement, graphic_in=None,
             graphic_out=None, tile_name=None, version=2, motion_family=None, authored=False):
    # Version 2 (#1420 Task 12): explicit roles, per-layer motion moved into the pack style. An id@version never
    # changes content (contracts/graphics-pack-template-hashes.json), so any later content change is version 3.
    # Ruling 12: the template-level transition is always a real fade or slide, never `none`.
    # authored=True (Office Hours, owner ruling 2026-12-17): a look that replicates the owner's real show keeps its own
    # per-layer motion and has no roles, so the pack style's legacy skip leaves it exactly as authored; it is exempt from
    # the role rule and ruling 12, and its pack lists it in pack.json metadata.authoredMotion (see pack()).
    if not authored:
        if graphic_in and graphic_in.get('type') == 'none':
            graphic_in = None
        if graphic_out and graphic_out.get('type') == 'none':
            graphic_out = None
        check_roles(slug, layers)
    else:
        assert not has_roles(layers), (slug, 'an authored-motion template carries no roles')
        assert has_layer_motion(layers), (slug, 'an authored-motion template carries its own layer motion')
    # Shadows and glows paint outside their shape, and the template bounds clip
    # everything: grow the bounds by the shadow's reach on every side, move the
    # layers in by the same margin, and move the placement out so the plate
    # lands where it would without one.
    margin = shadow_margin(layers)
    if margin:
        for n in layers:
            n['x'] += margin
            n['y'] += margin
        width, height = width + 2 * margin, height + 2 * margin
        placement = dict(placement)
        vertical, horizontal = placement['anchor'].split('-') if '-' in placement['anchor'] else ('center', 'center')
        if horizontal == 'left':
            placement['x'] -= margin
        elif horizontal == 'right':
            placement['x'] += margin
        if vertical == 'upper':
            placement['y'] -= margin
        elif vertical == 'lower':
            placement['y'] += margin
    found = set()
    tokens_in(layers, found)
    doc = {
        'schemaVersion': 1, 'templateId': pack + '-' + slug, 'templateVersion': version, 'name': name, 'family': family,
        'canvas': {'width': 1920, 'height': 1080}, 'bounds': {'width': width, 'height': height},
        'brandTokens': sorted(found), 'fields': fields, 'layers': layers,
        'animations': {'in': graphic_in or {'type': 'fade', 'durationMs': 200, 'easing': 'ease-out'},
                       'out': graphic_out or {'type': 'fade', 'durationMs': 200, 'easing': 'ease-in'}},
        'defaultPlacement': placement,
        'metadata': {'pack': pack, 'generator': 'scripts/graphics/generate-style-packs.py'},
    }
    if tile_name:
        # P4 smart tile names: the core finds the pair by this tag (full / compact).
        doc['metadata']['tileName'] = tile_name
        assert width <= (560 if tile_name == 'full' else 400) and height <= (96 if tile_name == 'full' else 56), (slug, width, height)
    if motion_family:
        # The pack style's family for this template (ruling 22: crawl bands play the `crawl` family).
        doc['metadata']['motionFamily'] = motion_family
    assert count_layers(layers) <= 64, (slug, count_layers(layers))
    assert len(fields) <= 32
    return slug, doc


# Tile name plates (P4) sit inside a tile, 16 px in from its lower-left corner (worship centres).
TILE_LEFT = {'anchor': 'lower-left', 'x': 16, 'y': -16, 'scale': 1}
TILE_CENTER = {'anchor': 'lower-center', 'x': 0, 'y': -16, 'scale': 1}


def tile_name_fields():
    # Zoom-fallback names have no title (plan ruling 7), so the title is optional.
    return ([field('name', 'Ada Otieno', True, 128), field('title', 'Head of Engineering', max_length=128)],
            [field('name', 'Ada Otieno', True, 128)])


LOWER_LEFT = {'anchor': 'lower-left', 'x': 96, 'y': -64, 'scale': 1}
LOWER_CENTER = {'anchor': 'lower-center', 'x': 0, 'y': -64, 'scale': 1}
CENTER = {'anchor': 'center', 'x': 0, 'y': 0, 'scale': 1}
UPPER_RIGHT = {'anchor': 'upper-right', 'x': -64, 'y': 48, 'scale': 1}
UPPER_LEFT = {'anchor': 'upper-left', 'x': 64, 'y': 48, 'scale': 1}
BOTTOM = {'anchor': 'lower-center', 'x': 0, 'y': 0, 'scale': 1}

PACKS = {}
# 1.2.0 (#1420 Task 12): motion styles, roles and every template one version up. Minimal Line already shipped revised
# tile plates at 1.2.0, so it is one step ahead.
PACK_VERSIONS = {'minimal-line': '1.3.0', 'oh2': '1.3.0', 'talk-studio': '1.3.0'}
DEFAULT_PACK_VERSION = '1.2.0'


def move(kind, duration, easing='ease-out', **extra):
    """One role's move in a pack style (an ordinary layer move; `startMs` only when the role waits inside its slot)."""
    m = {'type': kind, 'durationMs': duration, 'easing': easing}
    m.update(extra)
    return m


def pack_motion(order, gap, roles, out_speed, families=None):
    """A pack's `motion` block (graphics-packs.md): roles build in `order`, each `gap` ms after the previous present
    role; the out mirrors the in (reversed order, same gaps, eases reversed, back-out to ease-in) `out_speed` times
    faster."""
    m = {'in': {'order': order, 'gapMs': gap, 'roles': roles}, 'out': {'mirror': True, 'speed': out_speed}}
    if families:
        m['families'] = families
    return m


# Sidebar and feature treatments have editable placements on the 1080p design canvas.
def segment_opener(p, name, heading, body, weight, body_weight):
    """A short section title with a pack-specific station mark on its own field."""
    width, height = 1200, 280
    reverse = p in ('worship-grace', 'studio-hour', 'minimal-line')
    paper = tok('secondary' if reverse else 'primary')
    ink = tok('onSecondary' if reverse else 'onPrimary')
    accent = tok('accent')
    layers = [rect('plate', 0, 0, width, height, paper, role='plate')]
    # Keep the signature in the right-hand field so changing copy never obscures it. The marks are accents: they build
    # with the pack's accent move.
    if p == 'news-signal':
        layers.extend([rect('strap', 0, 0, 12, height, accent, role='accent'),
                       rect('desk', 920, 0, 280, height, tok('secondary'), role='accent')])
        for i, length in enumerate((176, 128, 196, 80, 152)):
            layers.append(rect('column-' + str(i), 958, 74 + i*32, length, 8 if i == 0 else 3,
                               accent if i == 0 else tok('onSecondary'), role='accent'))
    elif p == 'sports-kinetic':
        for i in range(5):
            layers.append(node('line', 'lane-' + str(i), 910 + i*34, 28, 96, 224,
                               diagonal='up', stroke=accent, strokeWidth=14 if i == 2 else 4, role='accent'))
    elif p == 'worship-grace':
        for i, size in enumerate((192, 142, 84)):
            layers.append(ellipse('halo-' + str(i), 1054 - size//2, 140 - size//2, size, size,
                                  paper, stroke=ink, strokeWidth=2, opacity=0.65, role='accent'))
        layers.append(rect('horizon', 912, 140, 284, 2, ink, role='accent'))
    elif p == 'corporate-clarity':
        for i, h in enumerate((48, 88, 136, 192)):
            layers.append(rect('step-' + str(i), 932 + 54*i, 224-h, 44, h, accent, opacity=0.35 + i*0.21, role='accent'))
    elif p == 'esports-neon':
        for i in range(3):
            x = 906 + i*80
            layers.extend([node('line', 'up-' + str(i), x, 62, 64, 78, diagonal='down', stroke=accent, strokeWidth=8, role='accent'),
                           node('line', 'down-' + str(i), x, 140, 64, 78, diagonal='up', stroke=accent, strokeWidth=8, role='accent')])
    elif p == 'talk-studio':
        for i, h in enumerate((50, 106, 172, 126, 76, 42)):
            layers.append(rect('voice-' + str(i), 935+i*38, (height-h)//2, 22, h,
                               accent if i % 2 == 0 else tok('secondary'), cornerRadius=11, role='accent'))
    elif p == 'studio-hour':
        layers.append(rect('studio-field', 920, 0, 280, height, tok('primary'), role='accent'))
        for i, h in enumerate((16, 42, 94, 146, 78, 32, 56, 18)):
            layers.append(rect('meter-' + str(i), 956+i*27, (height-h)//2, 12, h, accent, role='accent'))
    else:
        layers.extend([rect('division', 926, 36, 2, 208, ink, role='accent'),
                       ellipse('disc', 982, 68, 144, 144, ink, role='accent'),
                       ellipse('counter', 1014, 100, 80, 80, paper, role='accent')])
    layers.extend([
        text('show', 44, 34, 824, 36, fld('label'), body, 24, body_weight, ink,
             textTransform='uppercase', letterSpacing=0.1, collapseWhenEmpty=True, role='label'),
        text('segment', 42, 84, 834, 108, fld('name'), heading, 78, weight, ink,
             minFontSize=40, lineHeight=1.1, role='primary'),
        text('credit', 46, 208, 822, 40, fld('title'), body, 28, body_weight, ink,
             minFontSize=20, collapseWhenEmpty=True, role='secondary')])
    return template(p, 'segment-opener', name + ' segment opener', 'title', width, height,
                    [field('label', name, max_length=64), field('name', 'The opening shot', True, 128),
                     field('title', 'With Avery Morgan', max_length=128)], layers, CENTER,
                    {'type': 'fade', 'durationMs': 240, 'easing': 'ease-out'})


def broadcast_panels(p, name, heading, body, weight, body_weight):
    pad = 20
    light_card = p in ('worship-grace', 'studio-hour', 'minimal-line')
    paper = tok('secondary' if light_card else 'primary')
    ink = tok('onSecondary' if light_card else 'onPrimary')
    contrast = tok('onAccent')
    accent = tok('accent')
    centered = p == 'worship-grace'
    align = 'center' if centered else 'left'
    radius = {'talk-studio': 20, 'corporate-clarity': 8, 'studio-hour': 12}.get(p, 0)

    def masthead(width, height):
        # The panel first (the caller may wrap it with a crawl in one band group), then the masthead.
        layers = [rect('panel', 0, 0, width, height, paper, cornerRadius=radius, role='plate')]
        left, right = pad, pad
        label_ink = ink
        if p in ('news-signal', 'studio-hour'):
            header = accent if p == 'news-signal' else tok('primary')
            label_ink = contrast if p == 'news-signal' else tok('onPrimary')
            layers.extend([rect('masthead', 0, 0, width, 50, header, cornerRadius=radius, role='plate'),
                           rect('masthead-base', 0, 25, width, 25, header, role='plate')])
        elif p == 'sports-kinetic':
            layers.append(rect('score-strip', 0, 0, width, 5, accent, role='accent'))
            for i in range(3):
                layers.append(node('line', 'pace-' + str(i), width - 53 + 10*i, 16, 9, 20,
                                   diagonal='up', stroke=accent, strokeWidth=4, role='accent'))
            right = 68
        elif p == 'worship-grace':
            layers.append(rect('divider', (width - 64)//2, 50, 64, 2, tok('onSecondary'), opacity=0.52, role='accent'))
        elif p == 'corporate-clarity':
            layers.extend([rect('register', pad, 18, 12, 12, accent, role='accent'),
                           rect('divider', pad, 50, width - 2*pad, 1, ink, opacity=0.4, role='accent')])
            left += 23
        elif p == 'esports-neon':
            layers.extend([rect('signal', pad, 10, 50, 3, accent, role='accent'),
                           node('line', 'notch', width-38, 15, 16, 16, diagonal='up', stroke=accent, strokeWidth=3, role='accent')])
            right = 48
        elif p == 'talk-studio':
            layers.append(ellipse('mic-light', pad, 20, 12, 12, accent, role='accent'))
            left += 24
        else:
            layers.append(rect('hairline', pad, 49, width - 2*pad, 2, ink, role='accent'))
        layers.append(text('section', left, 14, width-left-right, 33, fld('label'), body, 22, body_weight,
                           label_ink, textTransform='uppercase', letterSpacing=0.045, align=align, minFontSize=18, role='label'))
        return layers

    question = 'How do you plan the opening shot for a live show?'
    def question_card(compact):
        width, height = (308, 234) if compact else (840, 270)
        layers = masthead(width, height)
        layers.extend([
            text('question', pad, 65, width-2*pad, height-126, fld('name'), heading,
                 32 if compact else 44, weight, ink, align=align, maxLines=3,
                 lineHeight=1.12, minFontSize=23 if compact else 32, overflow='wrap-then-ellipsis', role='primary'),
            text('attribution', pad, height-43, width-2*pad, 33, fld('title'), body, 22,
                 body_weight, ink, align=align, minFontSize=18, collapseWhenEmpty=True, role='secondary')])
        return template(p, 'question-sidebar' if compact else 'qa-question',
                        name + (' question sidebar' if compact else ' audience question'), 'lower-third', width, height,
                        [field('label', 'Audience Q&A', max_length=48), field('name', question, True, 512),
                         field('title', 'from Avery', max_length=128)], layers,
                        {'anchor': 'upper-left', 'x': 64 if compact else 96, 'y': 160 if compact else 100, 'scale': 1})

    # The bulletin is a crawl band (ruling 22): the panel and its crawl sit in one band group, so the crawl rides the
    # panel's move (the scroll itself is untouched), and the template plays the pack's `crawl` family. Nothing in the
    # masthead overlaps the crawl, so drawing it before the masthead changes no pixel.
    width, height = 308, 120
    panel, *head = masthead(width, height)
    crawl = node('crawl', 'headlines', pad, 66, width-2*pad, 42, items=fld('crawl-items'),
                 font=heading, fontSize=30, fontWeight=weight, color=ink, speed=72, gap=66, role='crawl')
    layers = [group('crawl-band', 0, 0, width, height, 'plate', [panel, crawl]), *head]
    bulletin = template(p, 'bulletin-sidebar', name + ' bulletin sidebar', 'lower-third', width, height,
                        [field('label', 'Coming up', max_length=48),
                         field('crawl-revision', '1', max_length=32),
                         field('crawl-items', '["Meet the panel","Audience questions","Closing remarks"]', True, 4096)],
                        layers, {'anchor': 'lower-right', 'x': -64, 'y': -90, 'scale': 1}, motion_family='crawl')
    return [segment_opener(p, name, heading, body, weight, body_weight), question_card(True), bulletin] + ([] if p == 'studio-hour' else [question_card(False)])


def pack(ident, name, genre, fonts, palettes, templates, panels=True, motion=None, authored_motion=()):
    # panels=False: the pack ships only its own templates, without the shared broadcast panels (oh2).
    # authored_motion: the slugs made with template(authored=True); pack.json lists them as metadata.authoredMotion, the only
    # templates the role rule (lintGraphicsPackRoles) does not ask for roles.
    heading = fonts[0]['family']
    body = fonts[-1]['family']
    heading_weight = 600 if ident in ('corporate-clarity', 'worship-grace', 'talk-studio') else 700
    body_weight = {'minimal-line': 700, 'worship-grace': 500, 'sports-kinetic': 700}.get(ident, 600)
    if panels:
        templates = [*templates, *broadcast_panels(ident, name, heading, body, heading_weight, body_weight)]
    assert motion, ident + ' declares no motion style'
    PACKS[ident] = {'name': name, 'genre': genre, 'fonts': fonts, 'palettes': palettes, 'templates': templates, 'motion': motion,
                    'authored': ['templates/' + slug + '.json' for slug in authored_motion]}


def palette(name, primary, secondary, accent, surface, on_primary, on_primary_muted, on_secondary, on_accent,
            team_a=None, team_b=None):
    colors = {'brand.primary': primary, 'brand.secondary': secondary, 'brand.accent': accent,
              'brand.surface': surface, 'brand.onPrimary': on_primary, 'brand.onPrimaryMuted': on_primary_muted,
              'brand.onSecondary': on_secondary, 'brand.onAccent': on_accent}
    if team_a:
        colors['brand.teamA'] = team_a
        colors['brand.teamB'] = team_b
    return colors


# ── News: Signal ────────────────────────────────────────────────────────────
# Stacked name bar over a secondary title bar, hard accent strip at left, red
# tag, subtle top-down gradient and a 1 px highlight line. Motion (spec 6.4,
# crisp, ~550 ms): the strip wipes down, the bars reveal left to right with a
# feathered edge (expo-out), the name and title rise; the name bar keeps its
# 8 s shine sweep (a `loop`, which no style touches).
NEWS_MOTION = pack_motion(
    ['accent', 'plate', 'primary', 'secondary', 'label', 'media'], 90, {
        'accent': move('wipe', 200, 'expo-out', direction='down'),
        'plate': move('reveal', 380, 'expo-out', direction='left', feather=24),
        'primary': move('rise', 300, 'quint-out', distance=12),
        'secondary': move('rise', 280, 'quint-out', distance=10),
        'label': move('fade', 220, 'ease-out'),
        'media': move('fade', 220, 'ease-out')},
    1.5)


def news():
    F = 'Barlow Semi Condensed'
    p = 'news-signal'
    name_f = field('name', 'Ada Otieno', True)
    title_f = field('title', 'Chief Political Correspondent', max_length=512)
    tag_f = field('tag', 'LIVE', max_length=32)

    def strip(h):
        return rect('strip', 0, 0, 10, h, tok('accent'), role='accent')

    def name_bar(w, h, y=0):
        n = rect('name-bar', 10, y, w - 10, h, {'type': 'linear', 'angle': 180, 'stops': [tok('primary'), tok('surface')]}, role='plate')
        n['loop'] = {'type': 'sweep', 'periodMs': 8000, 'durationMs': 900, 'direction': 'left'}
        return n

    def highlight(w, y=0):
        # The 1 px light on the name bar reveals with the bar (a plate), not with the strip.
        return fixed(rect('highlight', 10, y, w - 10, 2, '#FFFFFF33', role='plate'))

    def name_text(w, y, size=50):
        return text('name-text', 38, y, w - 60, int(size * 1.25), fld('name'), F, size, 600, tok('onPrimary'), role='primary')

    lt1 = template(p, 'lower-third', 'News Signal lower third', 'lower-third', 1080, 96, [name_f], [
        strip(96), name_bar(1080, 96), highlight(1080), name_text(1080, 16)], LOWER_LEFT)
    lt2 = template(p, 'lower-third-2-line', 'News Signal two-line', 'lower-third', 1080, 150, [name_f, title_f], [
        strip(150), name_bar(1080, 92), highlight(1080),
        rect('title-bar', 10, 92, 860, 58, tok('secondary'), role='plate'),
        name_text(1080, 14),
        text('title-text', 38, 100, 820, 42, fld('title'), F, 32, 400, tok('onSecondary'), role='secondary')], LOWER_LEFT)
    tag = template(p, 'name-tag', 'News Signal name with tag', 'lower-third', 1080, 150, [name_f, title_f, tag_f], [
        strip(150), name_bar(1080, 92), highlight(1080),
        rect('title-bar', 10, 92, 860, 58, tok('secondary'), role='plate'),
        rect('tag-plate', 900, 92, 180, 58, tok('accent'), role='plate'),
        name_text(1080, 14),
        text('title-text', 38, 100, 840, 42, fld('title'), F, 32, 400, tok('onSecondary'), role='secondary'),
        text('tag-text', 900, 102, 180, 40, fld('tag'), F, 30, 700, tok('onAccent'), align='center',
             textTransform='uppercase', letterSpacing=0.06, role='label')], LOWER_LEFT)
    title = template(p, 'title', 'News Signal full-width title', 'title', 1920, 180,
                     [field('heading', 'Election Night Special', True), field('subtitle', 'Results as they come in', max_length=512)], [
        rect('plate', 0, 0, 1920, 124, {'type': 'linear', 'angle': 180, 'stops': [tok('primary'), tok('surface')]}, role='plate'),
        rect('rule', 0, 124, 1920, 6, tok('accent'), role='accent'),
        rect('sub-bar', 0, 130, 1920, 50, tok('secondary'), role='plate'),
        text('heading-text', 96, 22, 1728, 84, fld('heading'), F, 68, 700, tok('onPrimary'), textTransform='uppercase',
             letterSpacing=0.02, role='primary'),
        text('subtitle-text', 96, 134, 1728, 42, fld('subtitle'), F, 32, 400, tok('onSecondary'), role='secondary')], BOTTOM)
    bug = template(p, 'bug', 'News Signal corner bug', 'bug', 300, 72, [field('channel', 'NEWS 24', True, 32), tag_f], [
        rect('plate', 0, 0, 300, 72, tok('primary'), role='plate'),
        rect('tag-plate', 0, 0, 104, 72, tok('accent'), role='plate'),
        fixed(ellipse('dot', 12, 29, 14, 14, '#FFFFFFFF', role='accent')),
        text('tag-text', 32, 16, 68, 40, fld('tag'), F, 28, 700, tok('onAccent'), textTransform='uppercase', role='label'),
        text('channel-text', 116, 14, 172, 44, fld('channel'), F, 34, 700, tok('onPrimary'), textTransform='uppercase',
             letterSpacing=0.04, role='primary')], UPPER_RIGHT)
    clock = template(p, 'clock-bug', 'News Signal clock bug', 'clock', 280, 72, [field('time', '19:42', True, 32), field('zone', 'ET', max_length=16)], [
        rect('plate', 0, 0, 280, 72, tok('primary'), role='plate'),
        rect('strip', 0, 0, 8, 72, tok('accent'), role='accent'),
        text('time-text', 24, 10, 170, 52, fld('time'), F, 44, 700, tok('onPrimary'), role='primary'),
        text('zone-text', 190, 20, 74, 34, fld('zone'), F, 26, 600, tok('onPrimaryMuted'), align='right', textTransform='uppercase',
             role='secondary')], UPPER_LEFT)
    # The ticker is a crawl band (ruling 22): the band and the crawl in one group, so the crawl rides the band's move.
    ticker = template(p, 'ticker', 'News Signal ticker', 'lower-third', 1920, 64,
                      [field('label', 'BREAKING', max_length=32), field('items', '["Polls close in the east at eight","Turnout up on last cycle","Live results all night"]', True, 4096)], [
        group('crawl-band', 0, 0, 1920, 64, 'plate', [
            rect('band', 0, 0, 1920, 64, tok('surface'), role='plate'),
            node('crawl', 'crawl', 280, 10, 1620, 44, items=fld('items'), font=F, fontSize=40, fontWeight=600, color=tok('onPrimary'),
                 speed=140, gap=96, role='crawl')]),
        rect('label-plate', 0, 0, 260, 64, tok('accent'), role='plate'),
        text('label-text', 0, 12, 260, 40, fld('label'), F, 32, 700, tok('onAccent'), align='center', textTransform='uppercase',
             letterSpacing=0.06, role='label')], BOTTOM, motion_family='crawl')
    # Tile names (P4): light by design, 16 full + 16 compact plates must fit the 64 MiB tile-plate GPU budget (at most 5
    # motion units each, no stagger).
    tn_full, tn_compact = tile_name_fields()
    bar = {'type': 'linear', 'angle': 180, 'stops': [tok('primary'), tok('surface')]}
    tn = template(p, 'tile-name', 'News Signal tile name', 'lower-third', 560, 84, tn_full, [
        rect('strip', 0, 0, 8, 84, tok('accent'), role='accent'), rect('name-bar', 8, 0, 552, 84, bar, role='plate'),
        fixed(rect('highlight', 8, 0, 552, 2, '#FFFFFF33', role='plate')),
        text('name-text', 30, 7, 514, 48, fld('name'), F, 38, 600, tok('onPrimary'), role='primary'),
        text('title-text', 30, 53, 514, 26, fld('title'), F, 22, 400, tok('onPrimaryMuted'), collapseWhenEmpty=True, role='secondary')],
        TILE_LEFT, tile_name='full')
    tnc = template(p, 'tile-name-compact', 'News Signal tile name (compact)', 'lower-third', 400, 52, tn_compact, [
        rect('strip', 0, 0, 6, 52, tok('accent'), role='accent'), rect('name-bar', 6, 0, 394, 52, bar, role='plate'),
        fixed(rect('highlight', 6, 0, 394, 2, '#FFFFFF33', role='plate')),
        text('name-text', 22, 5, 366, 42, fld('name'), F, 32, 600, tok('onPrimary'), role='primary')],
        TILE_LEFT, tile_name='compact')
    pack(p, 'News: Signal', 'news',
         [{'family': F, 'files': ['BarlowSemiCondensed-Regular.ttf', 'BarlowSemiCondensed-SemiBold.ttf', 'BarlowSemiCondensed-Bold.ttf']}],
         {'navy-red': palette('Navy / Red', '#0B1F3AFF', '#13315CFF', '#E63946FF', '#0A0F18B3', '#FFFFFFFF', '#C9D3E2FF', '#D8E2F0FF', '#FFFFFFFF'),
          'charcoal-gold': palette('Charcoal / Gold', '#26282CFF', '#F2EEE4FF', '#E2A72EFF', '#17181BFF', '#FFFFFFFF', '#D4D0C6FF', '#26282CFF', '#17181BFF'),
          'white-blue': palette('White / Blue', '#FFFFFFFF', '#1B4F9CFF', '#1B4F9CFF', '#E6EBF2FF', '#14181FFF', '#4A5363FF', '#FFFFFFFF', '#FFFFFFFF')},
         [lt1, lt2, tag, title, bug, clock, ticker, tn, tnc], motion=NEWS_MOTION)


# ── Sports: Kinetic ─────────────────────────────────────────────────────────
# 12-degree skewed plates in team colour, dark stat block, diagonal speed
# lines at 15 %. Bold italic caps, tight tracking. Motion (spec 6.4, punchy,
# ~450 ms): the plates slam in from the left with a strong overshoot, the name
# cuts in once the plate has landed, the title slides in after it.
SPORTS_MOTION = pack_motion(
    ['plate', 'primary', 'secondary', 'label', 'accent', 'media'], 80, {
        'plate': move('slide', 300, 'back-out', direction='left', distance=160, overshoot=0.9),
        # The name waits inside its slot for the plate to land (80 + 170 = 250 ms), then cuts in.
        'primary': move('cut', 0, startMs=170),
        'secondary': move('slide', 260, 'back-out', direction='left', distance=120, overshoot=0.7),
        'label': move('slide', 240, 'back-out', direction='left', distance=80, overshoot=0.7),
        'accent': move('wipe', 200, 'expo-out', direction='left'),
        'media': move('fade', 200, 'ease-out')},
    1.6)


def sports():
    F = 'Barlow Condensed'
    p = 'sports-kinetic'
    name_f = field('name', 'Marcus Reyes', True)
    title_f = field('title', 'Forward  |  #9', max_length=512)

    def speed_lines(x, y, w, h, count=5):
        # Texture: it rides the graphic (decoration), never builds on its own.
        lines = []
        step = w // count
        for i in range(count):
            lines.append(fixed(node('line', 'speed-%d' % i, x + i * step, y, h // 2, h, diagonal='up',
                                    stroke='#FFFFFFFF', strokeWidth=3, opacity=0.15, role='decoration')))
        return group('speed-lines', 0, 0, x + w, y + h, 'decoration', lines)

    def caps(ident, x, y, w, h, value, size, color, weight=700, **props):
        return text(ident, x, y, w, h, value, F, size, weight, color, fontStyle='italic', textTransform='uppercase',
                    letterSpacing=props.pop('letterSpacing', -0.01), **props)

    lt1 = template(p, 'lower-third', 'Sports Kinetic lower third', 'lower-third', 1000, 100, [name_f], [
        rect('name-plate', 0, 0, 1000, 100, tok('teamA'), skewX=12,
             shadow={'color': tok('surface'), 'dx': 8, 'dy': 8, 'blur': 0}, role='plate'),
        speed_lines(640, 0, 300, 100),
        caps('name-text', 48, 10, 860, 80, fld('name'), 66, tok('onPrimary'), role='primary')], LOWER_LEFT)
    lt2 = template(p, 'lower-third-2-line', 'Sports Kinetic two-line', 'lower-third', 1000, 160, [name_f, title_f], [
        rect('name-plate', 0, 0, 1000, 100, tok('teamA'), skewX=12,
             shadow={'color': tok('surface'), 'dx': 8, 'dy': 8, 'blur': 0}, role='plate'),
        rect('title-plate', 60, 104, 640, 56, tok('surface'), skewX=12, role='plate'),
        speed_lines(640, 0, 300, 100),
        caps('name-text', 48, 10, 860, 80, fld('name'), 66, tok('onPrimary'), role='primary'),
        caps('title-text', 100, 110, 560, 44, fld('title'), 34, tok('onSecondary'), 600, role='secondary')], LOWER_LEFT)
    tag = template(p, 'name-tag', 'Sports Kinetic name with number', 'lower-third', 1000, 120,
                   [name_f, title_f, field('number', '9', max_length=4)], [
        rect('number-block', 0, 0, 150, 120, tok('surface'), skewX=12, role='plate'),
        rect('name-plate', 130, 0, 870, 76, tok('teamA'), skewX=12, role='plate'),
        rect('title-plate', 120, 80, 600, 40, tok('secondary'), skewX=12, role='plate'),
        caps('number-text', 0, 10, 150, 100, fld('number'), 88, tok('onPrimary'), align='center', role='label'),
        caps('name-text', 180, 6, 780, 64, fld('name'), 54, tok('onPrimary'), role='primary'),
        caps('title-text', 160, 82, 540, 36, fld('title'), 28, tok('onSecondary'), 600, role='secondary')], LOWER_LEFT)
    title = template(p, 'title', 'Sports Kinetic full-width title', 'title', 1920, 200,
                     [field('heading', 'Championship Final', True), field('subtitle', 'Live from City Stadium', max_length=512)], [
        rect('plate', 0, 20, 1920, 130, tok('teamA'), role='plate'),
        rect('sub-plate', 360, 150, 1200, 50, tok('surface'), skewX=-12, role='plate'),
        speed_lines(1400, 20, 420, 130, 6),
        caps('heading-text', 96, 30, 1728, 110, fld('heading'), 96, tok('onPrimary'), align='center', letterSpacing=0.0, role='primary'),
        caps('subtitle-text', 400, 154, 1120, 42, fld('subtitle'), 32, tok('onSecondary'), 600, align='center', role='secondary')], BOTTOM)
    bug = template(p, 'bug', 'Sports Kinetic corner bug', 'bug', 240, 80, [field('channel', 'LIVE', True, 32)], [
        rect('plate', 0, 0, 240, 80, tok('teamA'), skewX=12, role='plate'),
        caps('channel-text', 50, 8, 140, 64, fld('channel'), 54, tok('onPrimary'), align='center', role='primary')], UPPER_RIGHT)
    score = template(p, 'score-bug', 'Sports Kinetic score bug', 'bug', 620, 72,
                     [field('team-a', 'CITY', True, 8), field('score-a', '2', max_length=4), field('team-b', 'ROVERS', True, 8),
                      field('score-b', '1', max_length=4), field('clock', '67:12', max_length=12), field('period', '2ND', max_length=8)], [
        rect('team-a-plate', 0, 0, 170, 72, tok('teamA'), role='plate'),
        rect('score-plate', 170, 0, 140, 72, tok('surface'), role='plate'),
        rect('team-b-plate', 310, 0, 170, 72, tok('teamB'), role='plate'),
        rect('clock-plate', 480, 0, 140, 72, tok('primary'), role='plate'),
        caps('team-a-text', 0, 8, 170, 56, fld('team-a'), 44, tok('onPrimary'), align='center', role='primary'),
        caps('score-a-text', 170, 4, 70, 64, fld('score-a'), 54, tok('onSecondary'), align='center', role='secondary'),
        caps('score-b-text', 240, 4, 70, 64, fld('score-b'), 54, tok('onSecondary'), align='center', role='secondary'),
        caps('team-b-text', 310, 8, 170, 56, fld('team-b'), 44, tok('onPrimary'), align='center', role='primary'),
        caps('clock-text', 480, 2, 140, 44, fld('clock'), 36, tok('onPrimary'), align='center', role='label'),
        caps('period-text', 480, 40, 140, 30, fld('period'), 24, tok('onPrimaryMuted'), 600, align='center', role='label')], UPPER_LEFT)
    stat = template(p, 'stat-lower-third', 'Sports Kinetic stat lower third', 'lower-third', 1100, 150,
                    [name_f, field('stat-1', '24', max_length=8), field('label-1', 'Goals', max_length=24),
                     field('stat-2', '11', max_length=8), field('label-2', 'Assists', max_length=24),
                     field('stat-3', '89%', max_length=8), field('label-3', 'Pass accuracy', max_length=24)], [
        rect('name-plate', 0, 0, 1100, 70, tok('teamA'), skewX=12, role='plate'),
        rect('stat-block', 30, 74, 1040, 76, tok('surface'), skewX=12, role='plate'),
        caps('name-text', 40, 6, 1000, 58, fld('name'), 50, tok('onPrimary'), role='primary'),
        caps('stat-1-text', 80, 78, 120, 66, fld('stat-1'), 56, tok('accent'), role='secondary'),
        caps('label-1-text', 200, 96, 160, 36, fld('label-1'), 28, tok('onSecondary'), 600, role='label'),
        caps('stat-2-text', 400, 78, 120, 66, fld('stat-2'), 56, tok('accent'), role='secondary'),
        caps('label-2-text', 520, 96, 160, 36, fld('label-2'), 28, tok('onSecondary'), 600, role='label'),
        caps('stat-3-text', 720, 78, 130, 66, fld('stat-3'), 56, tok('accent'), role='secondary'),
        caps('label-3-text', 850, 96, 200, 36, fld('label-3'), 28, tok('onSecondary'), 600, role='label')], LOWER_LEFT)
    team = lambda name, a, b, prim, sec, acc: palette(name, prim, sec, acc, '#101216F2', '#FFFFFFFF', '#D8DCE3FF', '#FFFFFFFF', '#101216FF', a, b)
    # Tile names (P4): light by design (see news). Without a style the whole plate slides in as one graphic.
    tn_full, tn_compact = tile_name_fields()
    tn_in = {'type': 'slide', 'direction': 'left', 'durationMs': 250, 'easing': 'ease-out'}
    tn_out = {'type': 'fade', 'durationMs': 180, 'easing': 'ease-in'}
    tn = template(p, 'tile-name', 'Sports Kinetic tile name', 'lower-third', 560, 84, tn_full, [
        rect('name-plate', 10, 0, 540, 84, tok('teamA'), skewX=12, role='plate'),
        caps('name-text', 48, 6, 470, 50, fld('name'), 44, tok('onPrimary'), role='primary'),
        caps('title-text', 52, 54, 450, 26, fld('title'), 22, tok('onPrimary'), 600, collapseWhenEmpty=True, role='secondary')],
        TILE_LEFT, tn_in, tn_out, tile_name='full')
    tnc = template(p, 'tile-name-compact', 'Sports Kinetic tile name (compact)', 'lower-third', 400, 52, tn_compact, [
        rect('name-plate', 8, 0, 384, 52, tok('teamA'), skewX=12, role='plate'),
        caps('name-text', 36, 4, 330, 44, fld('name'), 36, tok('onPrimary'), role='primary')],
        TILE_LEFT, tn_in, tn_out, tile_name='compact')
    pack(p, 'Sports: Kinetic', 'sports',
         [{'family': F, 'files': ['BarlowCondensed-Regular.ttf', 'BarlowCondensed-Bold.ttf', 'BarlowCondensed-SemiBoldItalic.ttf', 'BarlowCondensed-BoldItalic.ttf']}],
         {'home-red': team('Home Red', '#C8102EFF', '#1D428AFF', '#14171CFF', '#2A2F38FF', '#FFC72CFF'),
          'away-blue': team('Away Blue', '#1D428AFF', '#C8102EFF', '#0F1A2EFF', '#26324AFF', '#7FD1FFFF'),
          'night': team('Night', '#00A86BFF', '#F2A900FF', '#0B0D10FF', '#1C2026FF', '#00E08FFF')},
         [lt1, lt2, tag, title, bug, score, stat, tn, tnc], motion=SPORTS_MOTION)


# ── Worship: Grace ──────────────────────────────────────────────────────────
# No hard box: a soft dark gradient rising from the bottom, a thin gold rule.
# Motion (spec 6.4, gentle, up to ~900 ms): the wash dissolves, the rule wipes
# in, the name rises 6 px on a slow ease, the title fades after it. Full-frame
# titles (scripture) build their text line by line (the `title` family).
# The glass variant uses true backdrop blur (P9).
WORSHIP_PRIMARY = move('rise', 480, 'ease-in-out', distance=6)
WORSHIP_MOTION = pack_motion(
    ['plate', 'accent', 'label', 'primary', 'secondary', 'media'], 120, {
        'plate': move('fade', 560, 'ease-in-out'),
        'accent': move('wipe', 480, 'ease-in-out', direction='left'),
        'label': move('fade', 360, 'ease-in-out'),
        'primary': WORSHIP_PRIMARY,
        'secondary': move('fade', 400, 'ease-in-out'),
        'media': move('fade', 400, 'ease-in-out')},
    1.4,
    {'title': {'in': {'roles': {'primary': dict(WORSHIP_PRIMARY, stagger={'by': 'line', 'ms': 150})}}}})


def worship():
    SERIF, SANS = 'Cormorant Garamond', 'Montserrat'
    p = 'worship-grace'
    name_f = field('name', 'Pastor Grace Mwangi', True)
    title_f = field('title', 'Lead Pastor', max_length=512)
    soft_in = {'type': 'fade', 'durationMs': 800, 'easing': 'ease-in-out'}
    soft_out = {'type': 'fade', 'durationMs': 560, 'easing': 'ease-in-out'}

    def wash(w, h):
        return rect('wash', 0, 0, w, h, {'type': 'linear', 'angle': 180, 'stops': [
            {'color': tok('surface'), 'offset': 0}, {'color': tok('primary'), 'offset': 0.55}, {'color': tok('primary'), 'offset': 1}]},
            role='plate')

    lt1 = template(p, 'lower-third', 'Worship Grace lower third', 'lower-third', 1200, 140, [name_f], [
        wash(1200, 140),
        rect('rule', 80, 104, 360, 2, tok('accent'), role='accent'),
        text('name-text', 80, 30, 1040, 70, fld('name'), SERIF, 56, 600, tok('onPrimary'), role='primary')], LOWER_LEFT, soft_in, soft_out)
    lt2 = template(p, 'lower-third-2-line', 'Worship Grace two-line', 'lower-third', 1200, 170, [name_f, title_f], [
        wash(1200, 170),
        text('name-text', 80, 20, 1040, 70, fld('name'), SERIF, 56, 600, tok('onPrimary'), role='primary'),
        rect('rule', 80, 96, 360, 2, tok('accent'), role='accent'),
        text('title-text', 80, 110, 1040, 38, fld('title'), SANS, 26, 400, tok('onPrimaryMuted'), textTransform='uppercase',
             letterSpacing=0.12, role='secondary')], LOWER_LEFT, soft_in, soft_out)
    tag = template(p, 'name-tag', 'Worship Grace name with ministry', 'lower-third', 1200, 170,
                   [name_f, title_f, field('tag', 'Youth Ministry', max_length=48)], [
        wash(1200, 170),
        text('tag-text', 80, 12, 600, 34, fld('tag'), SANS, 22, 500, tok('accent'), textTransform='uppercase', letterSpacing=0.16,
             role='label'),
        text('name-text', 80, 44, 1040, 70, fld('name'), SERIF, 56, 600, tok('onPrimary'), role='primary'),
        rect('rule', 80, 118, 360, 2, tok('accent'), role='accent'),
        text('title-text', 80, 128, 1040, 36, fld('title'), SANS, 24, 400, tok('onPrimaryMuted'), role='secondary')],
        LOWER_LEFT, soft_in, soft_out)
    title = template(p, 'title', 'Worship Grace full-width title', 'title', 1920, 300,
                     [field('heading', 'Sunday Gathering', True), field('subtitle', 'Welcome home', max_length=512)], [
        wash(1920, 300),
        text('heading-text', 160, 70, 1600, 110, fld('heading'), SERIF, 92, 600, tok('onPrimary'), align='center', role='primary'),
        rect('rule', 860, 192, 200, 2, tok('accent'), role='accent'),
        text('subtitle-text', 160, 208, 1600, 56, fld('subtitle'), SERIF, 40, 400, tok('onPrimaryMuted'), align='center',
             fontStyle='italic', role='secondary')], BOTTOM, soft_in, soft_out)
    bug = template(p, 'bug', 'Worship Grace corner bug', 'bug', 360, 84, [field('channel', 'Grace Church', True, 48)], [
        rect('rule', 0, 70, 120, 2, tok('accent'), role='accent'),
        text('channel-text', 0, 10, 360, 56, fld('channel'), SERIF, 44, 600, tok('onPrimary'),
             shadow={'color': tok('primary'), 'x': 0, 'y': 2, 'blur': 6}, role='primary')], UPPER_RIGHT, soft_in, soft_out)
    scripture = template(p, 'scripture', 'Worship Grace scripture', 'title', 1600, 360,
                         [field('verse', 'The Lord is my shepherd; I shall not want. He makes me lie down in green pastures. He leads me beside still waters.', True, 1024),
                          field('reference', 'Psalm 23:1-2', max_length=64)], [
        rect('wash', 0, 0, 1600, 360, {'type': 'radial', 'stops': [{'color': tok('primary'), 'offset': 0},
            {'color': tok('primary'), 'offset': 0.6}, {'color': tok('surface'), 'offset': 1}]}, role='plate'),
        text('verse-text', 120, 48, 1360, 220, fld('verse'), SERIF, 52, 400, tok('onPrimary'), align='center',
             maxLines=3, overflow='wrap-then-ellipsis', lineHeight=1.3, role='primary'),
        rect('rule', 740, 286, 120, 2, tok('accent'), role='accent'),
        text('reference-text', 120, 298, 1360, 40, fld('reference'), SANS, 26, 500, tok('accent'), align='center',
             textTransform='uppercase', letterSpacing=0.16, role='secondary')], CENTER, soft_in, soft_out)
    lyrics = template(p, 'lyrics', 'Worship Grace lyrics', 'title', 1600, 200,
                      [field('line-1', 'How great is our God, sing with me', True, 256), field('line-2', 'How great is our God, all will see', max_length=256)], [
        text('line-1-text', 0, 20, 1600, 76, fld('line-1'), SERIF, 60, 600, tok('onPrimary'), align='center',
             shadow={'color': tok('primary'), 'x': 0, 'y': 3, 'blur': 8}, role='primary'),
        text('line-2-text', 0, 104, 1600, 76, fld('line-2'), SERIF, 60, 600, tok('onPrimary'), align='center',
             shadow={'color': tok('primary'), 'x': 0, 'y': 3, 'blur': 8}, collapseWhenEmpty=True, role='secondary')],
        LOWER_CENTER, soft_in, soft_out)
    glass = template(p, 'glass-lower-third', 'Worship Grace glass lower third', 'lower-third', 1100, 170, [name_f, title_f], [
        # The glass: Program blurred behind a rounded plate whose own fill is the
        # palette surface (clear in the stock palettes), then a light veil of the
        # primary for text contrast. Opacity on the plate would dim the glass too.
        rect('glass', 0, 0, 1100, 170, tok('surface'), cornerRadius=16, backdrop={'blur': 24}, role='plate'),
        rect('veil', 0, 0, 1100, 170, tok('primary'), cornerRadius=16, opacity=0.4, role='plate'),
        text('name-text', 48, 22, 1004, 70, fld('name'), SERIF, 56, 600, tok('onPrimary'), role='primary'),
        rect('rule', 48, 100, 300, 2, tok('accent'), role='accent'),
        text('title-text', 48, 114, 1004, 38, fld('title'), SANS, 26, 400, tok('onPrimaryMuted'), textTransform='uppercase',
             letterSpacing=0.12, role='secondary')], LOWER_LEFT, soft_in, soft_out)
    # Tile names (P4): centred, no hard box. Without a style the whole plate dissolves as one graphic.
    tn_full, tn_compact = tile_name_fields()
    tn = template(p, 'tile-name', 'Worship Grace tile name', 'lower-third', 560, 90, tn_full, [
        wash(560, 90),
        text('name-text', 20, 6, 520, 50, fld('name'), SERIF, 40, 600, tok('onPrimary'), align='center', role='primary'),
        rect('rule', 200, 58, 160, 2, tok('accent'), role='accent'),
        text('title-text', 20, 64, 520, 22, fld('title'), SANS, 16, 400, tok('onPrimaryMuted'), align='center',
             textTransform='uppercase', letterSpacing=0.12, collapseWhenEmpty=True, role='secondary')],
        TILE_CENTER, soft_in, soft_out, tile_name='full')
    tnc = template(p, 'tile-name-compact', 'Worship Grace tile name (compact)', 'lower-third', 400, 56, tn_compact, [
        wash(400, 56),
        text('name-text', 16, 4, 368, 42, fld('name'), SERIF, 34, 600, tok('onPrimary'), align='center', role='primary'),
        rect('rule', 140, 46, 120, 2, tok('accent'), role='accent')],
        TILE_CENTER, soft_in, soft_out, tile_name='compact')
    pack(p, 'Worship: Grace', 'worship',
         [{'family': SERIF, 'fallback': 'Georgia', 'files': ['CormorantGaramond-Regular.ttf', 'CormorantGaramond-Italic.ttf', 'CormorantGaramond-SemiBold.ttf']},
          {'family': SANS, 'files': ['Montserrat-Regular.ttf', 'Montserrat-Medium.ttf']}],
         {'warm': palette('Warm', '#2B1A12E6', '#F3E6D3FF', '#D9A94EFF', '#2B1A1200', '#FFF8EEFF', '#E8D9C3FF', '#2B1A12FF', '#2B1A12FF'),
          'midnight': palette('Midnight', '#0B1230E6', '#DCE3F5FF', '#C9B37AFF', '#0B123000', '#FFFFFFFF', '#C9D2EAFF', '#0B1230FF', '#0B1230FF'),
          'light': palette('Light', '#FBF8F2F2', '#3A3026FF', '#A5782BFF', '#FBF8F200', '#2A221BFF', '#5C5045FF', '#FBF8F2FF', '#FFFFFFFF')},
         [lt1, lt2, tag, title, bug, scripture, lyrics, glass, tn, tnc], motion=WORSHIP_MOTION)


# ── Corporate: Clarity ──────────────────────────────────────────────────────
# Rounded 8 px plate, brand-primary accent strip, soft shadow. Motion (spec
# 6.4, calm, ~600 ms): the plate pushes in from 1.04, the strip wipes down,
# the name rises with a soft overshoot and builds word by word (a wrapping
# text builds line by line), the title fades in after it.
CORPORATE_MOTION = pack_motion(
    ['plate', 'accent', 'primary', 'secondary', 'label', 'media'], 90, {
        'plate': move('push', 380, 'expo-out', **{'from': 1.04}),
        'accent': move('wipe', 260, 'quint-out', direction='down'),
        # A light word build: the in-total counts the worst case (12 words), which stays under 900 ms.
        'primary': dict(move('rise', 320, 'back-out', distance=10, overshoot=0.3), stagger={'by': 'word', 'ms': 35}),
        'secondary': move('fade', 300, 'ease-out'),
        'label': move('fade', 240, 'ease-out'),
        'media': move('fade', 240, 'ease-out')},
    1.6)


def corporate():
    F = 'Montserrat'
    p = 'corporate-clarity'
    name_f = field('name', 'Ada Otieno', True)
    title_f = field('title', 'Head of Engineering, Northwind', max_length=512)
    soft = {'color': tok('surface'), 'dx': 0, 'dy': 8, 'blur': 24, 'spread': 0}
    slide_in = {'type': 'slide', 'direction': 'left', 'durationMs': 450, 'easing': 'ease-out'}
    fade_out = {'type': 'fade', 'durationMs': 300, 'easing': 'ease-in'}

    def plate(w, h):
        return rect('plate', 0, 0, w, h, tok('primary'), cornerRadius=8, shadow=soft, role='plate')

    def strip(x, y, h):
        return rect('strip', x, y, 6, h, tok('accent'), role='accent')

    lt1 = template(p, 'lower-third', 'Corporate Clarity lower third', 'lower-third', 980, 96, [name_f], [
        plate(980, 96), strip(24, 22, 52),
        text('name-text', 52, 20, 900, 56, fld('name'), F, 42, 600, tok('onPrimary'), role='primary')], LOWER_LEFT, slide_in, fade_out)
    lt2 = template(p, 'lower-third-2-line', 'Corporate Clarity two-line', 'lower-third', 980, 130, [name_f, title_f], [
        plate(980, 130), strip(24, 22, 86),
        text('name-text', 52, 16, 900, 56, fld('name'), F, 42, 600, tok('onPrimary'), role='primary'),
        text('title-text', 52, 74, 900, 38, fld('title'), F, 26, 400, tok('onPrimaryMuted'), collapseWhenEmpty=True, role='secondary')],
        LOWER_LEFT, slide_in, fade_out)
    tag = template(p, 'name-tag', 'Corporate Clarity name with tag', 'lower-third', 980, 130,
                   [name_f, title_f, field('tag', 'Speaker', max_length=32)], [
        plate(980, 130), strip(24, 22, 86),
        rect('tag-plate', 820, 22, 136, 36, tok('accent'), cornerRadius=18, role='plate'),
        text('tag-text', 820, 25, 136, 30, fld('tag'), F, 20, 600, tok('onAccent'), align='center', textTransform='uppercase',
             letterSpacing=0.08, role='label'),
        text('name-text', 52, 16, 750, 56, fld('name'), F, 42, 600, tok('onPrimary'), role='primary'),
        text('title-text', 52, 74, 900, 38, fld('title'), F, 26, 400, tok('onPrimaryMuted'), role='secondary')], LOWER_LEFT, slide_in, fade_out)
    title = template(p, 'title', 'Corporate Clarity full-width title', 'title', 1600, 220,
                     [field('heading', 'Quarterly All-Hands', True), field('subtitle', 'Product, people and the year ahead', max_length=512)], [
        rect('plate', 0, 0, 1600, 220, tok('primary'), cornerRadius=8, shadow=soft, role='plate'),
        rect('strip', 0, 0, 1600, 8, tok('accent'), cornerRadius=4, role='accent'),
        text('heading-text', 80, 42, 1440, 84, fld('heading'), F, 64, 600, tok('onPrimary'), align='center', role='primary'),
        text('subtitle-text', 80, 134, 1440, 48, fld('subtitle'), F, 32, 400, tok('onPrimaryMuted'), align='center', role='secondary')],
        CENTER, {'type': 'fade', 'durationMs': 450, 'easing': 'ease-out'}, fade_out)
    bug = template(p, 'bug', 'Corporate Clarity corner bug', 'bug', 280, 72, [field('channel', 'Northwind', True, 32)], [
        rect('plate', 0, 0, 280, 72, tok('primary'), cornerRadius=8, shadow=soft, role='plate'),
        strip(16, 18, 36),
        text('channel-text', 36, 14, 230, 44, fld('channel'), F, 30, 600, tok('onPrimary'), role='primary')], UPPER_RIGHT,
        {'type': 'fade', 'durationMs': 450, 'easing': 'ease-out'}, fade_out)
    webinar = template(p, 'webinar-title', 'Corporate Clarity webinar title card', 'title', 1400, 420,
                       [field('kicker', 'Webinar', max_length=48), field('heading', 'Scaling Support Without Burnout', True),
                        field('presenter', 'Ada Otieno, Head of Engineering', max_length=256), field('date', 'Thursday 4 December, 16:00 GMT', max_length=96)], [
        rect('plate', 0, 0, 1400, 420, tok('primary'), cornerRadius=8, shadow=soft, role='plate'),
        # The tint shares the plate's box, so as a plate it pushes in exactly with it.
        rect('band', 0, 0, 1400, 420, {'type': 'linear', 'angle': 135, 'stops': [tok('accent'), tok('primary'), tok('primary')]}, cornerRadius=8,
             opacity=0.25, role='plate'),
        # The pill keeps a margin round the text box: a text region is judged
        # with its box grown by 0.35 x the size, which must stay on the pill.
        rect('kicker-plate', 80, 56, 180, 52, tok('accent'), cornerRadius=26, role='plate'),
        text('kicker-text', 96, 66, 148, 32, fld('kicker'), F, 20, 600, tok('onAccent'), align='center', textTransform='uppercase',
             letterSpacing=0.1, role='label'),
        text('heading-text', 80, 128, 1240, 160, fld('heading'), F, 60, 600, tok('onPrimary'), maxLines=2,
             overflow='wrap-then-ellipsis', lineHeight=1.15, role='primary'),
        text('presenter-text', 80, 304, 1240, 44, fld('presenter'), F, 30, 500, tok('onPrimary'), role='secondary'),
        text('date-text', 80, 352, 1240, 40, fld('date'), F, 26, 400, tok('onPrimaryMuted'), role='secondary')], CENTER,
        {'type': 'fade', 'durationMs': 450, 'easing': 'ease-out'}, fade_out)
    company = template(p, 'speaker-company', 'Corporate Clarity speaker with company', 'lower-third', 1100, 130,
                       [name_f, field('role', 'Head of Engineering', max_length=256), field('company', 'NORTHWIND', True, 64)], [
        plate(1100, 130),
        rect('company-plate', 0, 0, 300, 130, tok('secondary'), cornerRadius=8, role='plate'),
        text('company-text', 20, 44, 260, 42, fld('company'), F, 30, 600, tok('onSecondary'), align='center', textTransform='uppercase',
             letterSpacing=0.06, role='label'),
        strip(324, 22, 86),
        text('name-text', 352, 16, 720, 56, fld('name'), F, 42, 600, tok('onPrimary'), role='primary'),
        text('role-text', 352, 74, 720, 38, fld('role'), F, 26, 400, tok('onPrimaryMuted'), role='secondary')], LOWER_LEFT, slide_in, fade_out)
    glass = template(p, 'glass-lower-third', 'Corporate Clarity glass lower third', 'lower-third', 980, 130, [name_f, title_f], [
        rect('glass', 0, 0, 980, 130, tok('surface'), cornerRadius=8, backdrop={'blur': 32}, role='plate'),
        rect('veil', 0, 0, 980, 130, tok('primary'), cornerRadius=8, opacity=0.55, role='plate'),
        strip(24, 22, 86),
        text('name-text', 52, 16, 900, 56, fld('name'), F, 42, 600, tok('onPrimary'), role='primary'),
        text('title-text', 52, 74, 900, 38, fld('title'), F, 26, 400, tok('onPrimaryMuted'), collapseWhenEmpty=True, role='secondary')],
        LOWER_LEFT, slide_in, fade_out)
    # Tile names (P4): no soft shadow (its reach would eat the 560 x 96 bounds); the tile-name family never staggers.
    # Without a style the plate slides in as one graphic.
    tn_full, tn_compact = tile_name_fields()
    tn = template(p, 'tile-name', 'Corporate Clarity tile name', 'lower-third', 560, 84, tn_full, [
        rect('plate', 0, 0, 560, 84, tok('primary'), cornerRadius=8, role='plate'), strip(18, 14, 56),
        text('name-text', 40, 6, 504, 44, fld('name'), F, 30, 600, tok('onPrimary'), role='primary'),
        text('title-text', 40, 50, 504, 26, fld('title'), F, 19, 400, tok('onPrimaryMuted'), collapseWhenEmpty=True, role='secondary')],
        TILE_LEFT, slide_in, fade_out, tile_name='full')
    tnc = template(p, 'tile-name-compact', 'Corporate Clarity tile name (compact)', 'lower-third', 400, 52, tn_compact, [
        rect('plate', 0, 0, 400, 52, tok('primary'), cornerRadius=8, role='plate'), strip(16, 12, 28),
        text('name-text', 36, 6, 352, 40, fld('name'), F, 26, 600, tok('onPrimary'), role='primary')],
        TILE_LEFT, slide_in, fade_out, tile_name='compact')
    pack(p, 'Corporate: Clarity', 'corporate',
         [{'family': F, 'files': ['Montserrat-Regular.ttf', 'Montserrat-Medium.ttf', 'Montserrat-SemiBold.ttf']}],
         {'clarity-blue': palette('Clarity Blue', '#FFFFFFFF', '#1F4E8CFF', '#1F6FEBFF', '#0B1F3A40', '#14213DFF', '#5A6578FF', '#FFFFFFFF', '#FFFFFFFF'),
          'graphite': palette('Graphite', '#22262EFF', '#3B82F6FF', '#3B82F6FF', '#00000066', '#FFFFFFFF', '#AEB6C4FF', '#FFFFFFFF', '#FFFFFFFF'),
          'forest': palette('Forest', '#F7F8F5FF', '#1E5B3AFF', '#2E8B57FF', '#0F2A1A40', '#16241BFF', '#55635AFF', '#FFFFFFFF', '#FFFFFFFF')},
         [lt1, lt2, tag, title, bug, webinar, company, glass, tn, tnc], motion=CORPORATE_MOTION)


# ── Esports: Neon ───────────────────────────────────────────────────────────
# Angular HUD frame (polygon with cut corners) on near-black, accent glow,
# scanlines. Motion (spec 6.4, snappy, ~450 ms): the frame cuts in, the
# scanlines glitch on 80 ms later (an explicit cut, the pack's one deliberate
# exception), the accent wipes in fast and the name focus-pulls from 8 px.
# Tile names never focus-pull (spec 6.6): their name fades.
ESPORTS_MOTION = pack_motion(
    ['plate', 'accent', 'primary', 'secondary', 'label', 'media'], 80, {
        'plate': move('cut', 0),
        'accent': move('wipe', 140, 'quint-out', direction='down'),
        'primary': move('focus', 260, 'expo-out', radius=8),
        'secondary': move('fade', 200, 'ease-out'),
        'label': move('fade', 160, 'ease-out'),
        'media': move('fade', 160, 'ease-out')},
    2,
    {'tile-name': {'in': {'roles': {'primary': move('fade', 200, 'ease-out')}}}})


def esports():
    F = 'Chakra Petch'
    p = 'esports-neon'
    name_f = field('name', 'NOVA', True, 64)
    title_f = field('title', 'Team Vertex  |  Entry fragger', max_length=512)
    glow = {'color': tok('accent'), 'blur': 14, 'spread': 1}

    def hud(ident, x, y, w, h, fill, cut=0.12, shadow=None, role='plate'):
        cx, cy = cut * h / w, cut
        pts = [[cx * 2, 0], [1, 0], [1, 1 - cy * 2], [1 - cx * 2, 1], [0, 1], [0, cy * 2]]
        pts = [[round(a, 4), round(b, 4)] for a, b in pts]
        n = rect(ident, x, y, w, h, fill, shape='polygon', points=pts, role=role)
        if shadow:
            n['shadow'] = shadow
        return n

    def glitch(n, start=80):
        # The deliberate exception (spec 6.4): the scanlines cut on a beat after the frame, explicit, so no style fills it.
        return animate(n, motion('cut', start, 0))

    def scanlines(x, y, w, h, count=6):
        lines = [rect('scan-%d' % i, 0, round(i * step), w, 1, tok('onPrimary'), opacity=0.07, role='decoration')
                 for step in (h / count,) for i in range(count)]
        return group('scanlines', x, y, w, h, 'decoration', lines)

    def caps(ident, x, y, w, h, value, size, color, weight=700, **props):
        return text(ident, x, y, w, h, value, F, size, weight, color, textTransform=props.pop('textTransform', 'uppercase'),
                    letterSpacing=props.pop('letterSpacing', 0.08), **props)

    def accent_bar(x, y, w, h):
        return dict(rect('accent-bar', x, y, w, h, tok('accent'), role='accent'), loop={'type': 'pulse', 'periodMs': 1600})

    fade_in = {'type': 'fade', 'durationMs': 180, 'easing': 'ease-out'}
    fade_out = {'type': 'fade', 'durationMs': 180, 'easing': 'ease-in'}
    lt1 = template(p, 'lower-third', 'Esports Neon lower third', 'lower-third', 900, 96, [name_f], [
        hud('frame', 0, 0, 900, 96, tok('primary'), shadow=glow),
        glitch(scanlines(10, 8, 880, 80)),
        accent_bar(24, 20, 6, 56),
        caps('name-text', 50, 16, 820, 64, fld('name'), 52, tok('onPrimary'), role='primary')], LOWER_LEFT, fade_in, fade_out)
    lt2 = template(p, 'lower-third-2-line', 'Esports Neon two-line', 'lower-third', 900, 140, [name_f, title_f], [
        hud('frame', 0, 0, 900, 140, tok('primary'), shadow=glow),
        glitch(scanlines(10, 8, 880, 124, 8)),
        accent_bar(24, 20, 6, 100),
        caps('name-text', 50, 14, 820, 64, fld('name'), 52, tok('onPrimary'), role='primary'),
        caps('title-text', 50, 84, 820, 40, fld('title'), 28, tok('accent'), 600, letterSpacing=0.04, role='secondary')], LOWER_LEFT,
        fade_in, fade_out)
    tag = template(p, 'name-tag', 'Esports Neon name with role tag', 'lower-third', 900, 140,
                   [name_f, title_f, field('tag', 'MVP', max_length=16)], [
        hud('frame', 0, 0, 900, 140, tok('primary'), shadow=glow),
        glitch(scanlines(10, 8, 880, 124, 8)),
        hud('tag-plate', 740, 18, 136, 44, tok('accent'), 0.2),
        caps('tag-text', 740, 22, 136, 36, fld('tag'), 26, tok('onAccent'), align='center', role='label'),
        caps('name-text', 30, 14, 700, 64, fld('name'), 52, tok('onPrimary'), role='primary'),
        caps('title-text', 30, 84, 840, 40, fld('title'), 28, tok('accent'), 600, letterSpacing=0.04, role='secondary')], LOWER_LEFT,
        fade_in, fade_out)
    title = template(p, 'title', 'Esports Neon full-width title', 'title', 1800, 220,
                     [field('heading', 'Grand Final', True), field('subtitle', 'Vertex vs Halcyon  |  Best of five', max_length=512)], [
        hud('frame', 0, 0, 1800, 220, tok('primary'), 0.15, glow),
        glitch(scanlines(20, 14, 1760, 192, 10)),
        caps('heading-text', 60, 30, 1680, 110, fld('heading'), 92, tok('onPrimary'), align='center', letterSpacing=0.12, role='primary'),
        caps('subtitle-text', 60, 146, 1680, 48, fld('subtitle'), 32, tok('accent'), 600, align='center', role='secondary')], CENTER,
        fade_in, fade_out)
    bug = template(p, 'bug', 'Esports Neon corner bug', 'bug', 260, 76, [field('channel', 'LIVE', True, 24)], [
        hud('frame', 0, 0, 260, 76, tok('primary'), 0.2, glow),
        dict(rect('pulse', 24, 30, 16, 16, tok('accent'), role='accent'), loop={'type': 'pulse', 'periodMs': 1200}),
        caps('channel-text', 52, 12, 190, 52, fld('channel'), 40, tok('onPrimary'), role='primary')], UPPER_RIGHT)
    player = template(p, 'player-card', 'Esports Neon player card', 'lower-third', 760, 300,
                      [name_f, field('team', 'Team Vertex', max_length=64), field('role', 'Entry fragger', max_length=64),
                       field('stat-1', '1.32', max_length=8), field('label-1', 'Rating', max_length=16),
                       field('stat-2', '87.4', max_length=8), field('label-2', 'ADR', max_length=16),
                       field('stat-3', '62%', max_length=8), field('label-3', 'HS', max_length=16)], [
        hud('frame', 0, 0, 760, 300, tok('primary'), 0.08, glow),
        glitch(scanlines(12, 10, 736, 280, 10)),
        rect('header', 30, 30, 700, 2, tok('accent'), role='accent'),
        caps('team-text', 30, 40, 700, 34, fld('team'), 24, tok('accent'), 600, role='label'),
        caps('name-text', 30, 74, 700, 80, fld('name'), 64, tok('onPrimary'), letterSpacing=0.1, role='primary'),
        caps('role-text', 30, 152, 700, 34, fld('role'), 24, tok('onPrimaryMuted'), 600, letterSpacing=0.04, role='secondary'),
        caps('stat-1-text', 30, 200, 220, 56, fld('stat-1'), 46, tok('onPrimary'), role='secondary'),
        caps('label-1-text', 30, 254, 220, 30, fld('label-1'), 20, tok('accent'), 600, role='label'),
        caps('stat-2-text', 270, 200, 220, 56, fld('stat-2'), 46, tok('onPrimary'), role='secondary'),
        caps('label-2-text', 270, 254, 220, 30, fld('label-2'), 20, tok('accent'), 600, role='label'),
        caps('stat-3-text', 510, 200, 220, 56, fld('stat-3'), 46, tok('onPrimary'), role='secondary'),
        caps('label-3-text', 510, 254, 220, 30, fld('label-3'), 20, tok('accent'), 600, role='label')], LOWER_LEFT, fade_in, fade_out)
    casters = template(p, 'caster-duo', 'Esports Neon caster duo', 'lower-third', 1500, 120,
                       [field('caster-1', 'SABLE', True, 64), field('handle-1', '@sablecasts', max_length=64),
                        field('caster-2', 'RIOT GRRL', max_length=64), field('handle-2', '@riotgrrl', max_length=64)], [
        hud('frame-1', 0, 0, 720, 120, tok('primary'), 0.15, glow),
        hud('frame-2', 780, 0, 720, 120, tok('primary'), 0.15, glow),
        rect('bar-1', 24, 22, 6, 76, tok('accent'), role='accent'),
        rect('bar-2', 804, 22, 6, 76, tok('accent'), role='accent'),
        caps('caster-1-text', 50, 12, 640, 60, fld('caster-1'), 48, tok('onPrimary'), role='primary'),
        caps('handle-1-text', 50, 70, 640, 36, fld('handle-1'), 26, tok('accent'), 600, textTransform='none', letterSpacing=0.02, role='secondary'),
        caps('caster-2-text', 830, 12, 640, 60, fld('caster-2'), 48, tok('onPrimary'), role='primary'),
        caps('handle-2-text', 830, 70, 640, 36, fld('handle-2'), 26, tok('accent'), 600, textTransform='none', letterSpacing=0.02, role='secondary')],
        LOWER_CENTER, fade_in, fade_out)
    # Tile names (P4): HUD frame without the glow (its reach would eat the bounds); the scanlines ride the graphic.
    tn_full, tn_compact = tile_name_fields()
    tn = template(p, 'tile-name', 'Esports Neon tile name', 'lower-third', 560, 84, tn_full, [
        hud('frame', 0, 0, 560, 84, tok('primary')),
        rect('accent-bar', 20, 14, 5, 56, tok('accent'), role='accent'),
        scanlines(8, 6, 544, 72, 5),
        caps('name-text', 42, 6, 500, 46, fld('name'), 36, tok('onPrimary'), role='primary'),
        caps('title-text', 42, 52, 500, 26, fld('title'), 20, tok('accent'), 600, letterSpacing=0.04, collapseWhenEmpty=True, role='secondary')],
        TILE_LEFT, fade_in, fade_out, tile_name='full')
    tnc = template(p, 'tile-name-compact', 'Esports Neon tile name (compact)', 'lower-third', 400, 52, tn_compact, [
        hud('frame', 0, 0, 400, 52, tok('primary')),
        rect('accent-bar', 18, 10, 5, 32, tok('accent'), role='accent'),
        caps('name-text', 38, 4, 350, 44, fld('name'), 30, tok('onPrimary'), role='primary')],
        TILE_LEFT, fade_in, fade_out, tile_name='compact')
    pack(p, 'Esports: Neon', 'esports',
         [{'family': F, 'files': ['ChakraPetch-Regular.ttf', 'ChakraPetch-SemiBold.ttf', 'ChakraPetch-Bold.ttf']}],
         {'neon-cyan': palette('Neon Cyan', '#0A0D14F2', '#141A26FF', '#22E5FFFF', '#05070BFF', '#F2F7FFFF', '#9AA7BDFF', '#F2F7FFFF', '#05070BFF'),
          'toxic': palette('Toxic Green', '#0A0F0BF2', '#141C16FF', '#7CFF4FFF', '#050805FF', '#F3FFF0FF', '#9DB59AFF', '#F3FFF0FF', '#050805FF'),
          'magenta': palette('Magenta', '#120A14F2', '#1E1424FF', '#FF3DCBFF', '#08050AFF', '#FFF0FBFF', '#B79AB3FF', '#FFF0FBFF', '#08050AFF')},
         [lt1, lt2, tag, title, bug, player, casters, tn, tnc], motion=ESPORTS_MOTION)


# ── Talk: Studio ────────────────────────────────────────────────────────────
# Two-tone pills (name pill + role pill), handle line. Motion (spec 6.4,
# friendly, ~600 ms): the pills pop, the name pushes in from 1.08, the title
# fades in after it. Tile names (owner defect 2026-12-17: the "empty pills" in the
# reel were the moments a pill showed without its name) move plate and name as one.
TALK_MOTION = pack_motion(
    ['plate', 'primary', 'secondary', 'label', 'accent', 'media'], 130, {
        'plate': move('pop', 380),
        'primary': move('push', 340, 'expo-out', **{'from': 1.08}),
        'secondary': move('fade', 300, 'ease-out'),
        'label': move('fade', 260, 'ease-out'),
        'accent': move('pop', 300),
        'media': move('pop', 300)},
    1.6,
    # Tile names: only the plate role moves, so the name (and the full plate's title tab) ride their pill's pop as one object, in
    # and out; a name with its own push faded out ~100 ms before its pill left (the reel's empty pills).
    {'tile-name': {'in': {'order': ['plate'], 'gapMs': 0}}})

# Talk Studio's lower thirds clear the Tile names band (owner defect 2026-12-17: the lower third sat on the bottom row's
# names): the lowest plate edge is 160 px above the frame (y 920), above a full tile plate on a 2 x 2 wall and every compact
# plate, and inside title safe.
TALK_LOWER = {'anchor': 'lower-left', 'x': 96, 'y': -160, 'scale': 1}


def caps_centre_y(box_height, size, cap=0.70):
    """The text box top that centres the capitals of a `size` px line in a `box_height` px plate. The raster puts the baseline
    0.8 em below the text box top (GraphicsTextLayoutDirectWrite: uniform line spacing, baseline 0.8 x font size; CoreText
    matches it), and Poppins' capitals are 0.70 em tall, so the capitals' centre is 0.45 em below the box top."""
    return round(box_height / 2 - (0.8 - cap / 2) * size)


def hug(ident, x, y, height, fill, label, pad, min_width, max_width, role='plate', label_role='primary', collapse=False):
    """A pill that hugs its one-line text (owner defect 2026-12-17: fixed-width pills left long empty bars), `pad` px of
    plate on each side of the measured text, between `min_width` and `max_width`. Built only from layout the core has
    (GraphicsTemplate contentWidth / nodeWidth), because a plate has no trailing inset of its own:
      - the pill is a width "auto" rect, which the core sizes to its siblings' measured content (it starts at x 1, see below);
      - its sibling is a width "auto" horizontal-flow group holding the text (at x pad + 1) and a 1 x 1 transparent end mark.
        A flow puts `gap` (2 x pad) between the measured text and the mark only when the text is there, so the group is
        text + 2 x pad + 1 wide, and the pill (from x 1) is exactly text + 2 x pad;
      - collapse=True (an optional line): with no text the outer group measures 1 px (its minWidth), which clips the pill at
        x 1 away entirely, so an empty field leaves no plate. Otherwise the outer group's minWidth holds the pill at
        min_width.
    `label` is a text node whose y is set by the caller (caps_centre_y); its x and declared width are set here (the declared
    width caps the measured one, so the pill never passes max_width)."""
    label['x'] = pad + 1
    label['width'] = max_width - 2 * pad
    end = fixed(rect(ident + '-end', 0, 0, 1, 1, '#00000000', role='decoration'))
    measure = node('group', ident + '-text', 0, 0, 'auto', height, flow='horizontal', gap=2 * pad, minWidth=1,
                   maxWidth=max_width + 1, role=label_role, children=[label, end])
    pill = rect(ident, 1, 0, 'auto', height, fill, cornerRadius=height / 2, minWidth=1 if collapse else min_width,
                maxWidth=max_width, role=role)
    return group(ident + '-group', x, y, 'auto', height, role, [pill, measure], minWidth=1 if collapse else min_width + 1,
                 maxWidth=max_width + 1)


def talk():
    F = 'Poppins'
    p = 'talk-studio'
    name_f = field('name', 'Ada Otieno', True)
    title_f = field('title', 'Author, The Long Signal', max_length=512)

    def pill(ident, x, y, w, h, fill, role='plate'):
        return rect(ident, x, y, w, h, fill, cornerRadius=h / 2, role=role)

    fade_in = {'type': 'fade', 'durationMs': 200, 'easing': 'ease-out'}
    fade_out = {'type': 'fade', 'durationMs': 200, 'easing': 'ease-in'}
    # Version 3 (owner defect 2026-12-17, "looks dumb with one line; not lined up"): every pill hugs its text with even
    # padding (hug), every text is centred on its pill's capitals (caps_centre_y), an optional line's pill goes away with its
    # text, and the lower thirds sit above the Tile names band (TALK_LOWER). One spacing system: a 72 px name pill (40 px name,
    # 32 px inset), a 40 px role pill (24 px title, 20 px inset) 4 px under it and 32 px in.
    v3 = {'version': 3}

    def name_pill(max_width=960):
        return hug('name-pill', 0, 0, 72, tok('primary'),
                   text('name-text', 0, caps_centre_y(72, 40), 0, 52, fld('name'), F, 40, 600, tok('onPrimary'), minFontSize=30,
                        role='primary'), 32, 320, max_width)

    def role_pill(ident='role-pill', x=32, y=76, max_width=720, fill='secondary', on='onSecondary', field_id='title',
                  label_role='secondary', text_id='title-text', weight=500):
        return hug(ident, x, y, 40, tok(fill),
                   text(text_id, 0, caps_centre_y(40, 24), 0, 32, fld(field_id), F, 24, weight, tok(on), collapseWhenEmpty=True,
                        role=label_role), 20, 40, max_width, label_role=label_role, collapse=True)

    lt1 = template(p, 'lower-third', 'Talk Studio lower third', 'lower-third', 962, 72, [name_f], [name_pill()], TALK_LOWER,
                   fade_in, fade_out, **v3)
    lt2 = template(p, 'lower-third-2-line', 'Talk Studio two-line', 'lower-third', 962, 116, [name_f, title_f],
                   [name_pill(), role_pill()], TALK_LOWER, fade_in, fade_out, **v3)
    # The role and handle pills share one line: a horizontal flow advances by each hugging group's measured width (8 px apart).
    handle = template(p, 'name-handle', 'Talk Studio guest with handle', 'lower-third', 962, 116,
                      [name_f, title_f, field('handle', '@adaotieno', max_length=64)], [
        name_pill(),
        group('detail-row', 32, 76, 900, 40, 'plate', [
            role_pill(x=0, y=0, max_width=560),
            role_pill('handle-pill', 0, 0, 320, 'accent', 'onAccent', 'handle', 'label', 'handle-text', 600)], flow='horizontal', gap=8)],
        TALK_LOWER, fade_in, fade_out, **v3)
    title = template(p, 'title', 'Talk Studio full-width title', 'title', 1600, 240,
                     [field('heading', 'The Late Conversation', True), field('subtitle', 'Tonight: stories that stay with you', max_length=512)], [
        pill('plate', 0, 0, 1600, 150, tok('primary')),
        pill('sub-pill', 300, 160, 1000, 72, tok('secondary')),
        text('heading-text', 80, caps_centre_y(150, 68), 1440, 84, fld('heading'), F, 68, 600, tok('onPrimary'), align='center', role='primary'),
        text('subtitle-text', 320, 160 + caps_centre_y(72, 30), 960, 40, fld('subtitle'), F, 30, 500, tok('onSecondary'), align='center',
             role='secondary')], CENTER, fade_in, fade_out, **v3)
    bug = template(p, 'bug', 'Talk Studio corner bug', 'bug', 300, 72, [field('channel', 'Studio Live', True, 32)], [
        pill('plate', 0, 0, 300, 72, tok('primary')),
        pill('dot', 18, 22, 28, 28, tok('accent'), role='accent'),
        text('channel-text', 56, caps_centre_y(72, 30), 230, 40, fld('channel'), F, 30, 600, tok('onPrimary'), role='primary')],
        UPPER_RIGHT, **v3)
    next_up = template(p, 'up-next', 'Talk Studio up next', 'lower-third', 1000, 150,
                       [field('label', 'Up next', max_length=32), field('name', 'Dr. Lena Park', True),
                        field('topic', 'Why sleep is the new diet', max_length=256)], [
        pill('label-pill', 0, 0, 220, 56, tok('accent')),
        pill('name-pill', 0, 62, 1000, 88, tok('primary')),
        text('label-text', 0, caps_centre_y(56, 24), 220, 32, fld('label'), F, 24, 600, tok('onAccent'), align='center',
             textTransform='uppercase', letterSpacing=0.08, role='label'),
        text('name-text', 40, 62 + caps_centre_y(88, 38), 560, 48, fld('name'), F, 38, 600, tok('onPrimary'), role='primary'),
        text('topic-text', 600, 62 + caps_centre_y(88, 24), 370, 32, fld('topic'), F, 24, 400, tok('onPrimaryMuted'), align='right',
             role='secondary')], TALK_LOWER, fade_in, fade_out, **v3)
    # Tile names (P4). Both plates hug the name. The full plate's optional title is a small secondary tab 4 px ABOVE the name
    # pill (the up-next label's grammar), so with no title (every Zoom name) the name pill still sits on the tile's inset line
    # instead of floating over an empty second line, and the tab goes away with its text.
    tn_full, tn_compact = tile_name_fields()
    tn = template(p, 'tile-name', 'Talk Studio tile name', 'lower-third', 560, 92, tn_full, [
        hug('title-tab', 16, 0, 32, tok('secondary'),
            text('title-text', 0, caps_centre_y(32, 18), 0, 24, fld('title'), F, 18, 500, tok('onSecondary'), collapseWhenEmpty=True,
                 role='secondary'), 14, 32, 400, label_role='secondary', collapse=True),
        hug('name-pill', 0, 36, 56, tok('primary'),
            text('name-text', 0, caps_centre_y(56, 32), 0, 40, fld('name'), F, 32, 600, tok('onPrimary'), minFontSize=24, role='primary'),
            24, 112, 558)],
        TILE_LEFT, fade_in, fade_out, tile_name='full', **v3)
    tnc = template(p, 'tile-name-compact', 'Talk Studio tile name (compact)', 'lower-third', 400, 52, tn_compact, [
        hug('name-pill', 0, 0, 52, tok('primary'),
            # No minFontSize: on the owner's wall this plate is drawn at 154/256 (a 16.8 px name), at the 16 px floor already, so a long
            # name ellipsizes instead of shrinking under it.
            text('name-text', 0, caps_centre_y(52, 28), 0, 36, fld('name'), F, 28, 600, tok('onPrimary'), role='primary'),
            22, 104, 398)],
        TILE_LEFT, fade_in, fade_out, tile_name='compact', **v3)
    pack(p, 'Talk: Studio', 'talk',
         [{'family': F, 'files': ['Poppins-Regular.ttf', 'Poppins-Medium.ttf', 'Poppins-SemiBold.ttf']}],
         {'studio-coral': palette('Studio Coral', '#1E1B2EFF', '#FF6F59FF', '#FFD166FF', '#1E1B2EB3', '#FFFFFFFF', '#C9C5DAFF', '#FFFFFFFF', '#1E1B2EFF'),
          'mint': palette('Mint', '#0E2A2AFF', '#2EC4B6FF', '#CBF3F0FF', '#0E2A2AB3', '#FFFFFFFF', '#B8D6D3FF', '#0E2A2AFF', '#0E2A2AFF'),
          'mono': palette('Mono', '#111111FF', '#F2F2F2FF', '#FFFFFFFF', '#111111B3', '#FFFFFFFF', '#BDBDBDFF', '#111111FF', '#111111FF')},
         [lt1, lt2, handle, title, bug, next_up, tn, tnc], motion=TALK_MOTION)


# ── Minimal: Line ───────────────────────────────────────────────────────────
# No plate: a hairline rule and large weight contrast, wide tracking on the
# title. Motion (spec 6.4, no scale, ~650 ms): the rule wipes in, the band and
# the name reveal behind a soft feathered edge (quint-out), the title fades.
MINIMAL_MOTION = pack_motion(
    ['accent', 'plate', 'primary', 'secondary', 'label', 'media'], 120, {
        'accent': move('wipe', 320, 'quint-out', direction='left'),
        'plate': move('reveal', 400, 'quint-out', direction='left', feather=64),
        'primary': move('reveal', 500, 'quint-out', direction='left', feather=64),
        'secondary': move('fade', 350, 'ease-out'),
        'label': move('fade', 300, 'ease-out'),
        'media': move('fade', 300, 'ease-out')},
    1.75)


def minimal():
    F = 'Inter'
    p = 'minimal-line'
    name_f = field('name', 'Ada Otieno', True)
    title_f = field('title', 'Head of Engineering', max_length=512)
    shade = {'color': tok('surface'), 'x': 0, 'y': 2, 'blur': 6}
    fade_in = {'type': 'fade', 'durationMs': 200, 'easing': 'ease-out'}
    fade_out = {'type': 'fade', 'durationMs': 200, 'easing': 'ease-in'}

    def rule(x, y, w, h=2):
        return rect('rule', x, y, w, h, tok('accent'), role='accent')

    lt1 = template(p, 'lower-third', 'Minimal Line single-line name', 'lower-third', 1000, 90, [name_f], [
        rule(0, 84, 480),
        text('name-text', 0, 10, 1000, 66, fld('name'), F, 52, 700, tok('onPrimary'), letterSpacing=-0.01, shadow=shade, role='primary')],
        LOWER_LEFT, fade_in, fade_out)
    lt2 = template(p, 'lower-third-2-line', 'Minimal Line two-line', 'lower-third', 1000, 130, [name_f, title_f], [
        text('name-text', 0, 0, 1000, 66, fld('name'), F, 52, 700, tok('onPrimary'), letterSpacing=-0.01, shadow=shade, role='primary'),
        rule(0, 76, 480),
        text('title-text', 0, 88, 1000, 36, fld('title'), F, 22, 400, tok('onPrimaryMuted'), textTransform='uppercase',
             letterSpacing=0.24, shadow=shade, role='secondary')], LOWER_LEFT, fade_in, fade_out)
    tag = template(p, 'name-tag', 'Minimal Line name with tag', 'lower-third', 1000, 130,
                   [name_f, title_f, field('tag', 'Guest', max_length=24)], [
        text('tag-text', 0, 0, 400, 30, fld('tag'), F, 18, 700, tok('accent'), textTransform='uppercase', letterSpacing=0.3, shadow=shade,
             role='label'),
        text('name-text', 0, 26, 1000, 66, fld('name'), F, 52, 700, tok('onPrimary'), letterSpacing=-0.01, shadow=shade, role='primary'),
        rule(0, 98, 480),
        text('title-text', 0, 106, 1000, 24, fld('title'), F, 18, 400, tok('onPrimaryMuted'), textTransform='uppercase',
             letterSpacing=0.24, shadow=shade, role='secondary')], LOWER_LEFT, fade_in, fade_out)
    title = template(p, 'title', 'Minimal Line full-width title', 'title', 1600, 220,
                     [field('heading', 'In Conversation', True), field('subtitle', 'Season four, episode two', max_length=512)], [
        text('heading-text', 0, 20, 1600, 110, fld('heading'), F, 92, 700, tok('onPrimary'), align='center', letterSpacing=-0.02,
             shadow=shade, role='primary'),
        rule(640, 146, 320),
        text('subtitle-text', 0, 164, 1600, 40, fld('subtitle'), F, 24, 400, tok('onPrimaryMuted'), align='center',
             textTransform='uppercase', letterSpacing=0.3, shadow=shade, role='secondary')], CENTER, fade_in, fade_out)
    bug = template(p, 'bug', 'Minimal Line corner bug', 'bug', 260, 70, [field('channel', 'Line', True, 24)], [
        text('channel-text', 0, 4, 260, 52, fld('channel'), F, 40, 700, tok('onPrimary'), align='right', shadow=shade, role='primary'),
        rule(140, 62, 120)], UPPER_RIGHT)
    quote = template(p, 'quote', 'Minimal Line quote', 'title', 1400, 340,
                     [field('quote', 'Simplicity is not the absence of clutter; it is the presence of clarity.', True, 1024),
                      field('attribution', 'Ada Otieno', max_length=128)], [
        rule(0, 0, 2, 340),
        text('quote-text', 48, 10, 1340, 230, fld('quote'), F, 48, 400, tok('onPrimary'), maxLines=3,
             overflow='wrap-then-ellipsis', lineHeight=1.3, fontStyle='italic', shadow=shade, role='primary'),
        text('attribution-text', 48, 274, 1340, 40, fld('attribution'), F, 22, 700, tok('onPrimaryMuted'),
             textTransform='uppercase', letterSpacing=0.3, shadow=shade, role='secondary')], CENTER, fade_in, fade_out)
    # Tile names (P4): type and a rule on a band. Owner ruling 2026-12-03 (Task 8.1): a tile name plate always has a visible band
    # behind the name (the pack lint checks it), so Minimal's plates sit on a brand.surface band (60 % black in Ink and Gold,
    # 60 % white in Paper). The band made them version 2 (fix round 1, M2); roles and the pack style make them version 3 (#1420):
    # a playlist save pins a row's template by id, version and manifest hash, and an id@version never changes content.
    tn_full, tn_compact = tile_name_fields()
    tn = template(p, 'tile-name', 'Minimal Line tile name', 'lower-third', 560, 84, tn_full, [
        rect('band', 0, 0, 560, 84, tok('surface'), role='plate'),
        text('name-text', 16, 4, 528, 48, fld('name'), F, 40, 700, tok('onPrimary'), letterSpacing=-0.01, shadow=shade, role='primary'),
        rule(16, 54, 240),
        text('title-text', 16, 58, 528, 22, fld('title'), F, 17, 400, tok('onPrimaryMuted'), textTransform='uppercase',
             letterSpacing=0.24, shadow=shade, collapseWhenEmpty=True, role='secondary')],
        TILE_LEFT, fade_in, fade_out, tile_name='full', version=3)
    tnc = template(p, 'tile-name-compact', 'Minimal Line tile name (compact)', 'lower-third', 400, 52, tn_compact, [
        rect('band', 0, 0, 400, 52, tok('surface'), role='plate'),
        text('name-text', 14, 4, 372, 40, fld('name'), F, 32, 700, tok('onPrimary'), letterSpacing=-0.01, shadow=shade, role='primary'),
        rule(14, 46, 160)],
        TILE_LEFT, fade_in, fade_out, tile_name='compact', version=3)
    pack(p, 'Minimal: Line', 'minimal',
         [{'family': F, 'files': ['Inter-Regular.ttf', 'Inter-Italic.ttf', 'Inter-Bold.ttf']}],
         {'ink': palette('Ink', '#00000000', '#FFFFFFFF', '#FFFFFFFF', '#00000099', '#FFFFFFFF', '#D9D9D9FF', '#111111FF', '#111111FF'),
          'paper': palette('Paper', '#00000000', '#111111FF', '#111111FF', '#FFFFFF99', '#111111FF', '#4D4D4DFF', '#FFFFFFFF', '#FFFFFFFF'),
          'gold': palette('Gold', '#00000000', '#E0B44CFF', '#E0B44CFF', '#00000099', '#FFFFFFFF', '#E8DCC0FF', '#111111FF', '#111111FF')},
         [lt1, lt2, tag, title, bug, quote, tn, tnc], motion=MINIMAL_MOTION)


# ── Studio Hour ─────────────────────────────────────────────────────────────
# Task 8.2 (owner ruling 2026-12-03): the look of the approved graphics rail mockup, built as a pickable pack. Ink, blue, paper,
# sky and gold (--g-ink #0C1626, --g-blue #2F8CFF, --g-paper #F5F7FA, --g-sky #BFD9FF, --g-gold #FFC857); Barlow Condensed
# 700/600/500 for names and numbers, Barlow 600/500 for the small caps. The mockup sizes are cqw of a 1920 frame (1 cqw = 19.2 px),
# converted here and rounded to whole pixels. Its bars hug their text; template bars are fixed widths (the other packs' rule), so
# long text ellipsizes inside the bar instead of growing it.
# Motion (spec 6.4, ~700 ms): the blue edge wipes in, the bars reveal behind a feathered edge (expo-out), the name focus-pulls
# from 10 px, the title rises. Tile names never focus-pull (spec 6.6): their name rises.
STUDIO_LOWER = {'anchor': 'lower-left', 'x': 106, 'y': -182, 'scale': 1}
STUDIO_MOTION = pack_motion(
    ['accent', 'plate', 'primary', 'secondary', 'label', 'media'], 120, {
        'accent': move('wipe', 300, 'expo-out', direction='left'),
        'plate': move('reveal', 400, 'expo-out', direction='left', feather=24),
        'primary': move('focus', 360, 'expo-out', radius=10),
        'secondary': move('rise', 300, 'quint-out', distance=10),
        'label': move('fade', 240, 'ease-out'),
        'media': move('fade', 240, 'ease-out')},
    1.6,
    {'tile-name': {'in': {'roles': {'primary': move('rise', 300, 'quint-out', distance=8)}}}})


def studio():
    BC, B = 'Barlow Condensed', 'Barlow'
    p = 'studio-hour'
    name_f = field('name', 'Ada Otieno', True)
    title_f = field('title', 'Head of Engineering, Northwind', max_length=512)
    # filter: drop-shadow(0 .4cqw .8cqw rgba(0,0,0,.35)) on the stacked bars.
    drop = {'color': '#00000059', 'dx': 0, 'dy': 8, 'blur': 15}
    fade_in = {'type': 'fade', 'durationMs': 200, 'easing': 'ease-out'}
    fade_out = {'type': 'fade', 'durationMs': 200, 'easing': 'ease-in'}

    # .g-lt: the name on a paper bar with a 0.8 cqw blue left edge (3.6 cqw Barlow Condensed 700, ink), the title on an ink bar in
    # sky caps (1.75 cqw Barlow 600, 0.08 em).
    def name_plate(y, w=940):
        return [fixed(rect('name-edge', 0, y, w, 104, tok('accent'), shadow=drop, role='accent')),
                rect('name-bar', 15, y, w - 15, 104, tok('secondary'), role='plate')]

    def name_text(y, w=940):
        return text('name-text', 46, y + 24, w - 76, 84, fld('name'), BC, 69, 700, tok('onSecondary'), letterSpacing=0.01, role='primary')

    def title_bar(y, w=800):
        return fixed(rect('title-bar', 0, y, w, 62, tok('primary'), shadow=drop, role='plate'))

    def title_text(y, w=800):
        return text('title-text', 46, y + 15, w - 76, 40, fld('title'), B, 34, 600, tok('onPrimaryMuted'),
                    textTransform='uppercase', letterSpacing=0.08, role='secondary')

    lt1 = template(p, 'lower-third', 'Studio Hour lower third', 'lower-third', 1000, 104, [name_f], [
        *name_plate(0), name_text(0)], STUDIO_LOWER, fade_in, fade_out)
    lt2 = template(p, 'lower-third-2-line', 'Studio Hour two-line', 'lower-third', 1000, 166, [name_f, title_f], [
        title_bar(104), *name_plate(0), name_text(0), title_text(104)], STUDIO_LOWER, fade_in, fade_out)
    # A name with tag (a kind the launch packs ship): a blue chip above the name bar.
    tag = template(p, 'name-tag', 'Studio Hour name with tag', 'lower-third', 1000, 210,
                   [name_f, title_f, field('tag', 'Guest', max_length=32)], [
        rect('tag-plate', 0, 0, 180, 44, tok('accent'), role='plate'),
        title_bar(148), *name_plate(44), name_text(44), title_text(148),
        text('tag-text', 0, 8, 180, 34, fld('tag'), BC, 28, 700, tok('onAccent'), align='center', textTransform='uppercase',
             letterSpacing=0.06, role='label')], STUDIO_LOWER, fade_in, fade_out)
    # .g-hl: a blue tag (2.5 cqw Barlow Condensed 700 caps, 5.5 cqw in) and the headline on an ink gradient bar (3.1 cqw, 600),
    # 5.6 cqw tall, 4.5 cqw above the bottom. Full width, so no shadow: its reach would push the bounds past the frame.
    headline = template(p, 'headline', 'Studio Hour headline', 'lower-third', 1920, 108,
                        [field('label', 'Now', max_length=32), field('name', 'Why every show needs a second camera', True, 512)], [
        rect('tag-plate', 0, 0, 320, 108, tok('accent'), role='plate'),
        rect('text-bar', 320, 0, 1600, 108, {'type': 'linear', 'angle': 90, 'stops': [tok('primary'), tok('surface')]}, opacity=0.96,
             role='plate'),
        text('label-text', 106, 36, 200, 58, fld('label'), BC, 48, 700, tok('onAccent'), textTransform='uppercase',
             letterSpacing=0.06, role='label'),
        text('name-text', 358, 31, 1520, 72, fld('name'), BC, 60, 600, tok('onPrimary'), role='primary')],
        {'anchor': 'lower-center', 'x': 0, 'y': -86, 'scale': 1}, fade_in, fade_out)
    # .g-title: 8 cqw Barlow Condensed 700 white with a soft shadow, a 10 x 0.5 cqw blue rule, a 2 cqw Barlow 600 sky caps line.
    title = template(p, 'title', 'Studio Hour centered title', 'title', 1600, 250,
                     [field('heading', 'The Studio Hour', True), field('subtitle', 'Live conversation, every Thursday', max_length=512)], [
        fixed(text('heading-text', 0, 0, 1600, 185, fld('heading'), BC, 154, 700, tok('onPrimary'), align='center',
                   letterSpacing=-0.005, shadow={'color': '#00000066', 'x': 0, 'y': 6, 'blur': 16}, role='primary')),
        rect('rule', 704, 172, 192, 10, tok('accent'), role='accent'),
        text('subtitle-text', 0, 200, 1600, 46, fld('subtitle'), B, 38, 600, tok('onPrimaryMuted'), align='center',
             textTransform='uppercase', letterSpacing=0.16, collapseWhenEmpty=True, role='secondary')], CENTER,
        {'type': 'fade', 'durationMs': 300, 'easing': 'ease-out'}, fade_out)
    # .g-logo: a 5.4 cqw rounded blue square (140 degree light-to-deep gradient) with the mark, and a two-line wordmark over a
    # small sky caps line. The square is the accent under a fixed light/shade wash, so a palette still recolours it.
    bug = template(p, 'bug', 'Studio Hour logo', 'bug', 230, 104,
                   [field('mark', 'SH', True, 4), field('line-1', 'Studio', max_length=24), field('line-2', 'Hour', max_length=24),
                    field('tag', 'Live', max_length=24)], [
        fixed(rect('square', 0, 0, 104, 104, tok('accent'), cornerRadius=21, shadow={'color': '#00000066', 'dx': 0, 'dy': 6, 'blur': 12},
                   role='plate')),
        fixed(rect('square-wash', 0, 0, 104, 104, {'type': 'linear', 'angle': 140, 'stops': ['#FFFFFF2E', '#00000038']}, cornerRadius=21,
                   role='plate')),
        text('mark-text', 0, 28, 104, 60, fld('mark'), BC, 50, 700, tok('onAccent'), align='center', letterSpacing=-0.02, role='label'),
        fixed(text('line-1-text', 123, 4, 107, 42, fld('line-1'), BC, 42, 600, tok('onPrimary'), lineHeight=0.95,
                   shadow={'color': '#00000080', 'x': 0, 'y': 4, 'blur': 10}, role='primary')),
        fixed(text('line-2-text', 123, 44, 107, 42, fld('line-2'), BC, 42, 600, tok('onPrimary'), lineHeight=0.95,
                   shadow={'color': '#00000080', 'x': 0, 'y': 4, 'blur': 10}, role='primary')),
        fixed(text('tag-text', 123, 83, 107, 24, fld('tag'), B, 20, 600, tok('onPrimaryMuted'), textTransform='uppercase',
                   letterSpacing=0.12, shadow={'color': '#00000080', 'x': 0, 'y': 2, 'blur': 6}, role='secondary'))],
        {'anchor': 'upper-right', 'x': -69, 'y': 69, 'scale': 1})
    # .g-live: a white pill (0.6 cqw corners), a red dot with a 25 % red ring, LIVE in 2.1 cqw Barlow Condensed 700 at 0.1 em.
    live = template(p, 'live-bug', 'Studio Hour LIVE bug', 'bug', 172, 66, [field('label', 'LIVE', True, 16)], [
        rect('pill', 0, 0, 172, 66, tok('secondary'), cornerRadius=12, role='plate'),
        fixed(ellipse('dot-ring', 19, 14, 38, 38, '#FF2D2D40', role='accent')),
        fixed(ellipse('dot', 25, 20, 26, 26, '#FF2D2DFF', role='accent')),
        text('label-text', 66, 17, 96, 48, fld('label'), BC, 40, 700, tok('onSecondary'), textTransform='uppercase', letterSpacing=0.1,
             role='label')],
        {'anchor': 'upper-left', 'x': 73, 'y': 73, 'scale': 1})
    # .g-sp: a paper card (0.8 cqw corners) with the ink-and-blue wave mark, "Brought to you by" in small caps and the sponsor in
    # 2.7 cqw Barlow Condensed 700. The wave is the mockup's SVG path drawn as line segments (no round caps).
    k = 76.8 / 40

    def wave_segment(ident, x0, y0, x1, y1):
        if y0 == y1:
            # An integer-pixel end cap has the same coverage on D2D and Core Graphics.
            left, right = round(34 + x0 * k), round(34 + x1 * k)
            return rect(ident, left, round(21 + y0 * k - 2.5), right - left, 5, tok('accent'), role='accent')
        return node('line', ident, 34 + x0 * k, 21 + min(y0, y1) * k, (x1 - x0) * k, abs(y1 - y0) * k,
                    diagonal='up' if y1 < y0 else 'down', stroke=tok('accent'), strokeWidth=5, role='accent')

    wave = [(7, 20, 10, 20), (10, 20, 13, 12), (13, 12, 17, 28), (17, 28, 21, 16), (21, 16, 24, 24), (24, 24, 27, 20), (27, 20, 33, 20)]
    sponsor = template(p, 'sponsor', 'Studio Hour sponsor card', 'lower-third', 540, 119,
                       [field('label', 'Brought to you by', max_length=64), field('sponsor', 'Northwind Audio', True, 64)], [
        fixed(rect('card', 0, 0, 540, 119, tok('secondary'), cornerRadius=15, opacity=0.96, shadow=drop, role='plate')),
        rect('mark', 34, 21, 77, 77, tok('primary'), cornerRadius=17, role='accent'),
        *[wave_segment('wave-%d' % i, *s) for i, s in enumerate(wave)],
        text('label-text', 136, 17, 370, 32, fld('label'), BC, 32, 700, tok('onSecondary'), opacity=0.68, textTransform='uppercase',
             letterSpacing=0.1, role='label'),
        text('sponsor-text', 136, 48, 370, 54, fld('sponsor'), BC, 52, 700, tok('onSecondary'), lineHeight=1.0, role='primary')],
        {'anchor': 'lower-right', 'x': -69, 'y': -182, 'scale': 1},
        {'type': 'slide', 'direction': 'right', 'durationMs': 400, 'easing': 'ease-out'}, fade_out)
    # .g-cd: an ink card (1.4 cqw corners, a 0.5 cqw blue top edge), a sky caps label, the time in Barlow Condensed 700 and a
    # caption at 75 %. The core's countdown writes HH:MM:SS (the mockup shows MM:SS at 11 cqw), so the time is 180 px to fit.
    countdown = template(p, 'countdown', 'Studio Hour countdown', 'clock', 860, 352,
                         [field('label', 'Starting in', max_length=64), field('time', '00:05:00', True, 32),
                          field('caption', 'The Studio Hour', max_length=128)], [
        # The blue top edge follows the rounded corners, as a CSS border-top does: a rounded accent plate under an opaque
        # ink card set 10 px lower (the mockup's card is 88 % ink; opaque here, so the edge never shows through it).
        rect('edge', 0, 0, 860, 60, tok('accent'), cornerRadius=27, role='accent'),
        rect('card', 0, 10, 860, 342, tok('primary'), cornerRadius=27, role='plate'),
        text('label-text', 40, 40, 780, 42, fld('label'), B, 35, 600, tok('onPrimaryMuted'), align='center', textTransform='uppercase',
             letterSpacing=0.16, role='label'),
        text('time-text', 40, 84, 780, 189, fld('time'), BC, 180, 700, tok('onPrimary'), align='center', lineHeight=1.05, role='primary'),
        text('caption-text', 40, 266, 780, 46, fld('caption'), BC, 38, 500, tok('onPrimary'), align='center', opacity=0.75,
             collapseWhenEmpty=True, role='secondary')], CENTER,
        {'type': 'fade', 'durationMs': 250, 'easing': 'ease-out'}, fade_out)
    # .g-qa: a paper card (1 cqw corners, 46 cqw wide) under an ink header with "Your questions" and the asker in sky caps
    # (1.5 cqw Barlow 600, 0.12 em); the question in 3 cqw Barlow Condensed 600, up to two lines. The Q&A feed writes the question
    # as name and the asker line as title.
    qa = template(p, 'qa-question', 'Studio Hour Q&A question', 'lower-third', 883, 251,
                  [field('label', 'Your questions', max_length=48), field('name', 'What would you tell someone starting their first live show?', True, 512),
                   field('title', 'from Maya, Lagos', max_length=128)], [
        fixed(rect('card', 0, 0, 883, 251, tok('secondary'), cornerRadius=19, opacity=0.97,
                   shadow={'color': '#00000059', 'dx': 0, 'dy': 10, 'blur': 19}, role='plate')),
        rect('header', 0, 0, 883, 64, tok('primary'), cornerRadius=19, role='plate'),
        rect('header-base', 0, 32, 883, 32, tok('primary'), role='plate'),
        text('label-text', 35, 22, 480, 38, fld('label'), B, 29, 600, tok('onPrimaryMuted'), textTransform='uppercase', letterSpacing=0.12,
             role='label'),
        text('title-text', 420, 22, 428, 38, fld('title'), B, 29, 600, tok('onPrimaryMuted'), align='right', textTransform='uppercase',
             letterSpacing=0.12, collapseWhenEmpty=True, role='secondary'),
        text('name-text', 35, 101, 813, 126, fld('name'), BC, 58, 600, tok('onSecondary'), lineHeight=1.08, maxLines=2,
             overflow='wrap-then-ellipsis', role='primary')],
        {'anchor': 'upper-left', 'x': 106, 'y': 134, 'scale': 1},
        {'type': 'fade', 'durationMs': 250, 'easing': 'ease-out'}, fade_out)
    # .g-crawl: a 4.6 cqw ink bar with a 0.25 cqw blue top rule, a gold tag (2.1 cqw Barlow Condensed 700 ink caps) and the items in
    # 2.4 cqw Barlow Condensed 500 white. The gold tag and its ink text are fixed (the mockup's highlight colour in every palette).
    # A crawl band (ruling 22): the bar and the crawl in one group, so the crawl rides the bar's move; the rule, drawn after
    # it now, never overlaps the crawl, so no pixel changes.
    crawl = template(p, 'crawl', 'Studio Hour crawl', 'lower-third', 1920, 88,
                     [field('label', 'Coming up', max_length=32),
                      field('items', '["Next: Dr. Lena Park on sleep","Send questions with #StudioHour","Live every Thursday at 8"]', True, 4096)], [
        group('crawl-band', 0, 0, 1920, 88, 'plate', [
            rect('band', 0, 0, 1920, 88, tok('primary'), opacity=0.97, role='plate'),
            node('crawl', 'crawl', 358, 21, 1562, 56, items=fld('items'), font=BC, fontSize=46, fontWeight=500, color=tok('onPrimary'),
                 speed=140, gap=96, role='crawl')]),
        rect('rule', 0, 0, 1920, 5, tok('accent'), role='accent'),
        fixed(rect('tag-plate', 0, 5, 320, 83, '#FFC857FF', role='plate')),
        fixed(text('label-text', 106, 27, 200, 48, fld('label'), BC, 40, 700, '#0C1626FF', textTransform='uppercase', letterSpacing=0.08,
                   role='label'))],
        BOTTOM, motion_family='crawl')
    # Tile names (P4). .g-tn: the name in Barlow Condensed 700 white on an 88 % ink band with a blue rule under it, the title in sky
    # caps. The mockup's title sits on a sky bar; a bar cannot collapse with an empty title (Zoom names have none), so here the
    # title is sky caps on the ink band. .g-tnc: Barlow Condensed 600 on an 88 % ink band with a 0.4 cqw blue left edge, 240 px wide
    # so it fits the owner's 273.8 px wall tiles (16 px insets) at its designed size, a 34 px name. Light by design (see news).
    tn_full, tn_compact = tile_name_fields()
    tn = template(p, 'tile-name', 'Studio Hour tile name', 'lower-third', 560, 92, tn_full, [
        rect('band', 0, 0, 560, 92, tok('surface'), role='plate'),
        rect('rule', 0, 58, 560, 4, tok('accent'), role='accent'),
        text('name-text', 24, 6, 520, 55, fld('name'), BC, 46, 700, tok('onPrimary'), role='primary'),
        text('title-text', 24, 64, 520, 24, fld('title'), B, 19, 600, tok('onPrimaryMuted'), textTransform='uppercase', letterSpacing=0.1,
             collapseWhenEmpty=True, role='secondary')],
        TILE_LEFT, fade_in, fade_out, tile_name='full')
    tnc = template(p, 'tile-name-compact', 'Studio Hour tile name (compact)', 'lower-third', 240, 50, tn_compact, [
        rect('edge', 0, 0, 7, 50, tok('accent'), role='accent'),
        rect('band', 7, 0, 233, 50, tok('surface'), role='plate'),
        text('name-text', 19, 7, 213, 41, fld('name'), BC, 34, 600, tok('onPrimary'), role='primary')],
        TILE_LEFT, fade_in, fade_out, tile_name='compact')
    shared = dict(primary='#0C1626FF', secondary='#F5F7FAFF', surface='#0C1626E0', on_primary='#FFFFFFFF', on_secondary='#0C1626FF')
    pack(p, 'Studio Hour', 'studio',
         [{'family': BC, 'files': ['BarlowCondensed-Medium.ttf', 'BarlowCondensed-SemiBold.ttf', 'BarlowCondensed-Bold.ttf']},
          {'family': B, 'files': ['Barlow-Medium.ttf', 'Barlow-SemiBold.ttf']}],
         {'studio-blue': palette('Studio Blue', accent='#2F8CFFFF', on_primary_muted='#BFD9FFFF', on_accent='#FFFFFFFF', **shared),
          'studio-gold': palette('Studio Gold', accent='#FFC857FF', on_primary_muted='#FFE3A3FF', on_accent='#0C1626FF', **shared),
          'studio-red': palette('Studio Red', accent='#E5433FFF', on_primary_muted='#FFC9C7FF', on_accent='#FFFFFFFF', **shared)},
         [lt1, lt2, tag, headline, title, bug, live, sponsor, countdown, qa, crawl, tn, tnc], motion=STUDIO_MOTION)
    STATUS[p] = 'Task 8.2 (owner ruling 2026-12-03): the approved graphics rail mockup look.'


# ── Office Hours (OH2) ──────────────────────────────────────────────────────
# The Office Hours OH2 SPX graphics (oh2-templates-src: css/variables.css, css/question.css,
# css/spx_ssNames.css, question.html, SS_names.html), so small OH shows run without SPX. Design:
# docs/superpowers/specs/2026-12-08-oh2-graphics-pack-design.md, sections 5 and 6. 1920 x 1080: 1 vw = 19.2 px,
# 1 vh = 10.8 px; OH2's font size (--nameFontSize / --contentFontSize) is 2 vw = 38 px. Barlow 400 (REGU) and 700 (BOLD).
# No title, bug or shared broadcast panels (pack(panels=False)): the catalog summary has a byte budget.
# Motion: the shipped templates play their own authored OH2 motion (oh2() below; the style skips them). OH2_MOTION is only
# what a design made in the Designer on the Office Hours pack, with no motion of its own, plays (spec 6.4, ~750 ms): the
# panel and its glow push in from 1.05, the topic bar wipes in, its label fades, the asker and the question focus-pull, the
# location and the flag fade in last. Tile names never focus-pull (spec 6.6): their name fades.
OH2_MOTION = pack_motion(
    ['plate', 'accent', 'label', 'primary', 'secondary', 'media'], 100, {
        'plate': move('push', 420, 'expo-out', **{'from': 1.05}),
        'accent': move('wipe', 300, 'quint-out', direction='left'),
        'label': move('fade', 250, 'ease-out'),
        'primary': move('focus', 380, 'expo-out', radius=10),
        'secondary': move('fade', 300, 'ease-out'),
        'media': move('fade', 250, 'ease-out')},
    1.6,
    {'tile-name': {'in': {'roles': {'primary': move('fade', 250, 'ease-out')}}}})


def oh2():
    # Owner ruling 2026-12-17 (#1420 follow-up): the Office Hours look replicates the owner's real show, so its three templates
    # are exactly the version 1 documents v1.4.0 shipped, with their own per-layer motion and no roles. The pack style's legacy
    # skip (GraphicsMotionStyle rule 1) leaves them as authored, the catalog's newest version stays 1, so the pack motion
    # upgrade (GraphicsPackMotionMigration) never re-pins a show's v1 row, and contracts/graphics-pack-template-hashes.json pins
    # them byte for byte to their v1 rows. Their version 2 (roles, the generic pack motion) is withdrawn. Do not give these
    # templates roles or move their motion into OH2_MOTION.
    AUTHORED = {'version': 1, 'authored': True}
    B = 'Barlow'
    p = 'oh2'
    # Every layer has its own out motion, so this whole-graphic fade drives nothing in the layered raster (a layer with
    # its own motion never follows the graphic); it is only the fallback for a raster without layer motion.
    out = {'type': 'fade', 'durationMs': 250, 'easing': 'ease-in'}

    # OH2 animates with an 800 ms ease-in-out cubic: the engine's ease-in-out. The out reverses the in (spec 6.2): the
    # texts fade first (0-250 ms), then the panel closes downward and the bar rides back down with it (150-850 ms).
    # An out motion runs its in curve backwards (GraphicsMotion sampleUnit: q = 1 - eased), so the same type and
    # direction close what they opened.
    def reveal_up(n):
        # #thick: clip-path inset(100% 0 0 0) opened over 800 ms, from the bottom up. A reveal's direction names the side
        # it enters from (GraphicsMotion), so bottom-up is 'down'; its top edge then tracks the bar's 248 px rise exactly.
        return animate(n, motion('reveal', 0, 800, 'ease-in-out', direction='down', feather=0),
                       motion('reveal', 150, 700, 'ease-in-out', direction='down', feather=0))

    def ride(n):
        # #slim: from bottom 0 to the top of the panel as #thick grows to 23 vh (248 px), 800 ms; back down on the way out.
        # A slide entering from below (direction 'down'), not a rise: #slim stays opaque while it moves, and a rise fades.
        return animate(n, motion('slide', 0, 800, 'ease-in-out', direction='down', distance=248),
                       motion('slide', 150, 700, 'ease-in-out', direction='down', distance=248))

    # question.html / question.css. #slim (rgba(0,0,0,.9)) is the topic bar riding on #thick (rgba(0,0,0,.6), 23 vh,
    # inset teal top shadow rgba(6,114,133,.3), about 20 px deep); .accent / .accentShaded are --accentColor edges font/3
    # wide (13 px). #personZone (31.5 %, right-aligned): #questionName in BOLD caps. #questionZone: the question in REGU at
    # --contentFontSize, normal line height (not uppercase in OH2). #divider2: the accent pill right of the question
    # (0.3 font wide, centred). Every font is 2 vw (38 px at 1920). Positions are measured from the settled frames of
    # screenshots/question.gif scaled to 1920 px: bar 44 px, label cap top 11, asker and question first line 49 px into
    # the panel, question left edge 588, divider 1846-1857 x 33-218 in the panel.
    # The Q&A feed writes the question as name and every question field the shell sends (GraphicsPlayoutService.QuestionFields,
    # Plan 2): asker, location, flag (a flag-xx asset id from GraphicsQuestionFlags, "" for none) and topic. title ("from <asker>")
    # stays declared so older rows validate, but is no longer drawn: #personZone shows the asker and, under it, the location
    # and its flag (OH2 #questionName, #questionLocation, #flag).
    # maxLines is 3, the engine's limit (GraphicsTemplate maxLines 1..3), where OH2 flows freely; a real 300-character
    # question fits three 1240 px lines above the 24 px floor (Oh2QuestionFitsTheLongestMukanaQuestion).
    qa = template(p, 'qa-question', 'OH2 Q&A question', 'lower-third', 1872, 292,
                  [field('label', 'Office Hours', max_length=48),
                   field('name', 'What would you tell someone starting their first live show?', True, 512),
                   field('title', 'from Maya, Lagos', max_length=128),
                   field('asker', 'Maya Okafor', max_length=128),
                   field('location', 'Lagos NG', max_length=128),
                   field('flag', 'flag-ng', max_length=16, kind='image'),
                   field('topic', '', max_length=64)], [
        reveal_up(rect('panel', 0, 44, 1872, 248, tok('surface'))),
        reveal_up(fixed(rect('panel-glow', 0, 44, 1872, 20,
                             {'type': 'linear', 'angle': 180, 'stops': ['#0672854D', '#06728500']}))),
        reveal_up(rect('panel-edge', 0, 44, 13, 248, tok('accent'))),
        ride(rect('bar', 0, 0, 1872, 44, tok('primary'))),
        ride(rect('bar-edge', 0, 0, 13, 44, tok('accent'))),
        # The box ends at the bar's bottom edge (8 + 36 = 44); the caps (no descenders) sit on a baseline about 38 px down.
        # The topic follows the label as "·  TOPIC" (OH2's topic bar). A horizontal flow advances by each child's declared
        # width, so the label and the topic each sit in a width "auto" group, which measures its text (GraphicsTemplate
        # contentWidth): the topic starts where the label's ink ends. The dot is an auto-width rect, sized from the topic group's
        # content like a plate: with no topic the group shrinks to its 1 px minimum and clips the dot (at x 12) away, so an empty
        # topic leaves no stray dot. The template has no fallback or switch from feed strings, so the topic is appended to the
        # label, not swapped in for it.
        ride(node('group', 'bar-content', 30, 8, 1830, 36, flow='horizontal', children=[
            node('group', 'label-group', 0, 0, 'auto', 36, minWidth=1, maxWidth=1300, children=[
                text('label-text', 0, 0, 1300, 36, fld('label'), B, 38, 700, tok('onPrimary'), textTransform='uppercase')]),
            node('group', 'topic-group', 0, 0, 'auto', 36, minWidth=1, maxWidth=500, children=[
                rect('topic-dot', 12, 15, 'auto', 7, tok('onPrimary'), minWidth=1, maxWidth=7, cornerRadius=3.5),
                text('topic-text', 32, 0, 466, 36, fld('topic'), B, 38, 400, tok('onPrimary'), textTransform='uppercase',
                     collapseWhenEmpty=True)])])),
        # Everything inside #thick sits in a group with the panel's geometry that carries the panel's reveal: a child's
        # own motion composes under its parent's (GraphicsMotion sampleRun walks the unit chain; the parent's clip is taken
        # before the child's transform), so the texts and the pill are clipped by the opening and closing panel and never
        # draw over the bar or outside the panel, whatever their own fade or rise does. Children are panel-relative.
        reveal_up(node('group', 'panel-content', 0, 44, 1872, 248, children=[
            # #personZone: the asker (BOLD caps, the question's first line) over the location (REGU caps, 0.8 em, 70 % of the
            # text colour) and its flag (0.7 em tall, right of the location). The asker is one line now that it is a name, not
            # "from <name>, <place>": a long name shrinks to 24 px before it ellipsizes, so the location always has its line.
            # The location box ends 8 px before the flag box; the flag hugs the location's end (align left) and collapses when
            # the shell sends "" (no location or an unshipped country). The flag declarations are optional and the layer hides
            # a missing PNG, so one lost file costs one flag, never the whole pack (a pack with any problem installs nothing).
            animate(text('asker-text', 24, 51, 526, 46, fld('asker'), B, 38, 700, tok('onPrimary'), align='right',
                         minFontSize=24, textTransform='uppercase', collapseWhenEmpty=True),
                    motion('fade', 800, 500, 'ease-out'), motion('fade', 0, 250, 'ease-in')),
            animate(text('location-text', 24, 97, 464, 36, fld('location'), B, 30, 400, tok('onPrimary'), align='right',
                         opacity=0.7, textTransform='uppercase', collapseWhenEmpty=True),
                    motion('fade', 800, 500, 'ease-out'), motion('fade', 0, 250, 'ease-in')),
            # OH2 changeFlag fades the flag over 400 ms. It starts at 800 ms with the asker and location, so the flag never shows
            # before the location it belongs to.
            animate(node('image', 'flag-image', 496, 97, 54, 27, asset=fld('flag'), fit='contain', align='left',
                         verticalAlign='center', collapseWhenEmpty=True, missing='hide'),
                    motion('fade', 800, 400, 'ease-out'), motion('fade', 0, 250, 'ease-in')),
            # #divider2 moves in from Y -400 over 800 ms in OH2 (question.html:205). Here it is not moved: it rides the panel's
            # reveal, which clips it as the panel opens (a deliberate simplification, see docs/reference/graphics-packs.md).
            rect('divider', 1846, 33, 11, 185, tok('accent'), cornerRadius=5.5),
            animate(text('question-text', 586, 46, 1240, 140, fld('name'), B, 38, 400, tok('onPrimary'), maxLines=3,
                         lineHeight=1.2, minFontSize=24, overflow='wrap-then-ellipsis'),
                    motion('rise', 200, 600, 'quint-out', distance=40), motion('fade', 0, 250, 'ease-in'))]))],
        {'anchor': 'lower-center', 'x': 0, 'y': -24, 'scale': 1}, {'type': 'none'}, out, **AUTHORED)
    # One optional PNG per shipped country, in GraphicsQuestionFlags.ShippedCodes order (scripts/graphics/fetch-oh2-flags.py wrote
    # assets/<sha256>.png and oh2-flags.json; 125 of the engine's 127 declarations per template).
    with open(os.path.join(ROOT, 'scripts', 'graphics', 'oh2-flags.json'), encoding='utf-8') as f:
        flags = json.load(f)
    qa[1]['assets'] = [{'id': 'flag-' + code, 'sha256': digest, 'file': 'assets/' + digest + '.png', 'optional': True}
                       for code, digest in flags.items()]
    # SS_names.html / spx_ssNames.css. .backBar: rgba(0,0,0,.5) with a 0.6 em --accentColor left border; .text1 (BOLD caps),
    # .dottie (a 6 x 16 accent pill) and .text2 (REGU caps) on one line. A horizontal-flow group cannot draw that line: a
    # text child advances the flow by its declared box width, not its measured width (GraphicsTemplate visit / nodeWidth;
    # only a rect or group may be width "auto"), so the pill and title would sit past a name box wide enough for a long
    # name and be clipped away. The design's fallback instead: the title on a second line under the name inside the same
    # 64 px (name 34 px at y 2, title 22 px at y 40), without the pill. The edge keeps .backBar's proportion: the border is
    # 0.6 of the name's font size (20 px beside a 34 px name, 18 px beside the compact's 30 px), the name 0.2 em past it.
    tn_full, tn_compact = tile_name_fields()

    def edge_wipe(n):
        return animate(n, motion('wipe', 0, 200, 'expo-out', direction='down'), motion('wipe', 0, 140, 'ease-in', direction='down'))

    tn_in = {'type': 'fade', 'durationMs': 200, 'easing': 'ease-out'}
    tn_out = {'type': 'fade', 'durationMs': 200, 'easing': 'ease-in'}
    tn = template(p, 'tile-name', 'OH2 tile name', 'lower-third', 560, 64, tn_full, [
        rect('band', 0, 0, 560, 64, tok('surface')),
        edge_wipe(rect('edge', 0, 0, 20, 64, tok('accent'))),
        text('name-text', 28, 2, 520, 40, fld('name'), B, 34, 700, tok('onPrimary'), textTransform='uppercase'),
        text('title-text', 28, 40, 520, 24, fld('title'), B, 22, 400, tok('onPrimary'), textTransform='uppercase',
             collapseWhenEmpty=True)],
        TILE_LEFT, tn_in, tn_out, tile_name='full', **AUTHORED)
    # The compact plate: the same edge and band, 240 px wide so it fits the owner's 273.8 px wall tiles (16 px insets). A long
    # name (name-only Zoom names, Plan 2) shrinks to 20 px before it ellipsizes.
    tnc = template(p, 'tile-name-compact', 'OH2 tile name (compact)', 'lower-third', 240, 50, tn_compact, [
        edge_wipe(rect('edge', 0, 0, 18, 50, tok('accent'))),
        rect('band', 18, 0, 222, 50, tok('surface')),
        text('name-text', 24, 7, 210, 40, fld('name'), B, 30, 700, tok('onPrimary'), textTransform='uppercase', minFontSize=20)],
        TILE_LEFT, tn_in, tn_out, tile_name='compact', **AUTHORED)
    # variables.css: --accentColor rgb(5,165,175), --leaderColor rgb(167,249,255), --white rgb(170,170,170) (a light grey, kept).
    teal = dict(primary='#000000E6', secondary='#05A5AFFF', accent='#05A5AFFF', surface='#00000099',
                on_primary_muted='#A7F9FFFF', on_secondary='#000000FF', on_accent='#000000FF')
    pack(p, 'Office Hours', 'office-hours', [{'family': B, 'files': ['Barlow-Regular.ttf', 'Barlow-Bold.ttf']}],
         {'oh2-teal': palette('OH2 Teal', on_primary='#AAAAAAFF', **teal),
          'oh2-blue': palette('OH2 Blue', primary='#000000E6', secondary='#2F6BFFFF', accent='#2F6BFFFF', surface='#00000099',
                              on_primary='#AAAAAAFF', on_primary_muted='#BFD3FFFF', on_secondary='#FFFFFFFF', on_accent='#FFFFFFFF'),
          'oh2-white-text': palette('OH2 White Text', on_primary='#FFFFFFFF', **teal)},
         [qa, tn, tnc], panels=False, motion=OH2_MOTION, authored_motion=('qa-question', 'tile-name', 'tile-name-compact'))

    STATUS[p] = 'OH2 SPX look (design 2026-12-08-oh2-graphics-pack-design.md): question lower third and SS_names plates.'


FACES = {'Regular': (400, 'normal'), 'Italic': (400, 'italic'), 'Medium': (500, 'normal'), 'SemiBold': (600, 'normal'),
         'SemiBoldItalic': (600, 'italic'), 'Bold': (700, 'normal'), 'BoldItalic': (700, 'italic')}

# Files slice 7 shipped by hand in news-signal: kept as they are, listed first.
HAND_WRITTEN = {'news-signal': ['templates/anchor.json']}

STATUS = {}


def font_entries(groups):
    out = []
    for g in groups:
        for name in g['files']:
            weight, style = FACES[name.rsplit('-', 1)[1].rsplit('.', 1)[0]]
            out.append({'family': g['family'], 'file': 'fonts/' + name, 'weight': weight, 'style': style,
                        'fallback': g.get('fallback', 'Segoe UI')})
    return out


def write(path, value):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        f.write(json.dumps(value, indent=1, ensure_ascii=False) + '\n')


def main():
    for build in (news, sports, worship, corporate, esports, talk, minimal, studio, oh2):
        build()
    for ident, p in PACKS.items():
        base = os.path.join(OUT, ident)
        keep = set(HAND_WRITTEN.get(ident, []))
        for folder in ('palettes', 'templates'):
            directory = os.path.join(base, folder)
            if os.path.isdir(directory):
                for name in os.listdir(directory):
                    if folder + '/' + name not in keep:
                        os.remove(os.path.join(directory, name))
        for name, value in p['palettes'].items():
            write(os.path.join(base, 'palettes', name + '.json'), value)
        for slug, doc in p['templates']:
            write(os.path.join(base, 'templates', slug + '.json'), doc)
        write(os.path.join(base, 'pack.json'), {
            'id': ident, 'name': p['name'], 'genre': p['genre'], 'version': PACK_VERSIONS.get(ident, DEFAULT_PACK_VERSION),
            'palettes': ['palettes/' + n + '.json' for n in p['palettes']],
            'fonts': font_entries(p['fonts']),
            'templates': HAND_WRITTEN.get(ident, []) + ['templates/' + slug + '.json' for slug, _ in p['templates']],
            'motion': p['motion'],
            'metadata': {'status': STATUS.get(ident, 'Wave 1 (graphics styles slice 10).'),
                         'defaultPalette': 'palettes/' + next(iter(p['palettes'])) + '.json',
                         'generator': 'scripts/graphics/generate-style-packs.py',
                         **({'authoredMotion': p['authored']} if p['authored'] else {})},
        })
        print(ident, len(p['templates']), 'templates', len(p['palettes']), 'palettes')


if __name__ == '__main__':
    sys.exit(main())

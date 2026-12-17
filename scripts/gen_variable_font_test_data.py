#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as published
# by the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
#
"""Makes the variable fonts of the font tests: tests/data/webfonts/variable*.ttf and .otf, and layout.ttf.

They are drawn here from scratch (boxes, wedges and rounds), small, and use everything the font system reads of variable fonts: fvar with five axes,
avar, gvar with shared and private points, intermediate regions, deltas for some points only and composite glyphs, HVAR with and without a map,
MVAR, kerning whose values vary (GDEF, GPOS), a glyph that takes the place of another in heavy weights (GSUB feature variations), and CFF2 with blends. layout.ttf
does not vary; it has every kind of GSUB and GPOS lookup.
tests/FontShapingReferenceTest.cpp compares what is read of them with HarfBuzz."""
import os
import random
import struct

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tests', 'data', 'webfonts')
AXES = [('wght', 100, 400, 900), ('wdth', 50, 100, 150), ('opsz', 8, 14, 144), ('slnt', -15, 0, 0), ('GRAD', -1, 0, 1)]
rng = random.Random(20261217)


def u8(*v): return struct.pack('>%dB' % len(v), *v)
def u16(*v): return struct.pack('>%dH' % len(v), *v)
def s16(*v): return struct.pack('>%dh' % len(v), *v)
def u32(*v): return struct.pack('>%dI' % len(v), *v)
def f2(*v): return s16(*[round(x * 16384) for x in v])
def fixed(v): return struct.pack('>i', round(v * 65536))


# A region of the design space: {axis: (start, peak, end)}.
REGIONS = [{0: (0, 1, 1)}, {0: (-1, -1, 0)}, {1: (0, 1, 1)}, {1: (-1, -1, 0)}, {0: (0, 1, 1), 1: (0, 1, 1)}, {2: (0, 1, 1)}, {3: (-1, -1, 0)},
           {0: (0.2, 0.5, 0.9)}, {4: (0, 1, 1)}, {4: (-1, -1, 0)}]


def store(rows_by_data):
    """An item variation store; each data is (regions, rows of deltas)."""
    regions = u16(len(AXES), len(REGIONS)) + b''.join(b''.join(f2(*r.get(a, (0, 0, 0))) for a in range(len(AXES))) for r in REGIONS)
    parts = []
    for used, rows in rows_by_data:
        words = len(used) if any(not -128 <= d < 128 for row in rows for d in row) else 0
        parts.append(u16(len(rows), words, len(used)) + u16(*used) + b''.join((s16(*row) if words else struct.pack('>%db' % len(row), *row)) for row in rows))
    at = 8 + 4 * len(parts) + len(regions)
    offsets = []
    for p in parts:
        offsets.append(at)
        at += len(p)
    return u16(1) + u32(8 + 4 * len(parts)) + u16(len(parts)) + u32(*offsets) + regions + b''.join(parts)


def pack_points(points):
    if points is None: return b'\0'
    out, last = u8(len(points)), 0
    i = 0
    while i < len(points):
        run = points[i:i + 60]
        steps = [p - q for p, q in zip(run, [last] + run)]
        out += u8(len(run) - 1) + u8(*steps) if max(steps) < 256 else u8(0x80 | len(run) - 1) + u16(*steps)
        last = run[-1]
        i += 60
    return out


def pack_deltas(deltas):
    out, i = b'', 0
    while i < len(deltas):
        if deltas[i] == 0:
            n = 1
            while i + n < len(deltas) and deltas[i + n] == 0 and n < 64: n += 1
            out += u8(0x80 | n - 1)
        else:
            small = -128 <= deltas[i] < 128
            n = 1
            while i + n < len(deltas) and deltas[i + n] != 0 and (-128 <= deltas[i + n] < 128) == small and n < 64: n += 1
            run = deltas[i:i + n]
            out += u8(n - 1) + struct.pack('>%db' % n, *run) if small else u8(0x40 | n - 1) + s16(*run)
        i += n
    return out


def glyph_bytes(contours):
    points = [p for c in contours for p in c]
    xs, ys = [p[0] for p in points], [p[1] for p in points]
    ends, n = [], 0
    for c in contours:
        n += len(c)
        ends.append(n - 1)
    out = s16(len(contours), min(xs), min(ys), max(xs), max(ys)) + u16(*ends) + u16(0) + u8(*[p[2] for p in points])
    for axis in (xs, ys): out += s16(*[b - a for a, b in zip([0] + axis, axis)])
    return out + b'\0' * (-len(out) % 4), (min(xs), len(points), ends)


def box(x0, y0, x1, y1): return [(x0, y0, 1), (x0, y1, 1), (x1, y1, 1), (x1, y0, 1)]
def round_(cx, cy, r): return [(cx + r, cy, 1), (cx + r, cy - r, 0), (cx, cy - r, 1), (cx - r, cy - r, 0), (cx - r, cy, 1), (cx - r, cy + r, 0), (cx, cy + r, 0), (cx + r, cy + r, 0)]


SHAPES = [  # (advance, contours) or (advance, [(glyph, x, y, flags)])
    (600, [box(50, 0, 550, 700), box(100, 50, 500, 650)]),
    (250, []),
    (700, [[(20, 0, 1), (300, 700, 1), (400, 700, 1), (680, 0, 1), (580, 0, 1), (350, 560, 1), (120, 0, 1)], box(200, 200, 500, 260)]),   # A
    (640, [round_(320, 350, 300), round_(320, 350, 200)]),                                                                                 # O
    (660, [[(10, 700, 1), (110, 700, 1), (330, 140, 1), (550, 700, 1), (650, 700, 1), (380, 0, 1), (280, 0, 1)]]),                         # V
    (700, [(2, 0, 0, 0), (6, 250, 180, 0)]),                                                                                               # A with a dot, composite
    (200, [round_(100, 620, 80)]),                                                                                                         # dot
    (760, [box(40, 0, 720, 700)]),                                                                                                         # what A is when it is heavy
]
CMAP = {0x20: 1, 0x41: 2, 0x4F: 3, 0x56: 4, 0xC4: 5, 0x2E: 6}
HEAVY = 7


def deltas_for(count, spread):
    return [rng.randrange(-spread, spread + 1) for _ in range(count)]


def gvar(infos):
    """Every glyph: some of the regions, some of them for a part of the points only."""
    shared = [REGIONS[0], REGIONS[1], REGIONS[2]]
    peaks = lambda r: f2(*[r.get(a, (0, 0, 0))[1] for a in range(len(AXES))])
    datas, advances = [], []
    for index, (count, ends) in enumerate(infos):
        chosen = list(range(len(REGIONS))) if index in (2, 3, 5) else rng.sample(range(len(REGIONS)), 4)
        common = sorted(rng.sample(range(count), count // 2)) + list(range(count, count + 4)) if count else list(range(4))
        headers, body = b'', pack_points(common)
        moves = []
        for k, r in enumerate(chosen):
            region = REGIONS[r]
            own = [None, sorted(rng.sample(range(count), count - 2)) + [count, count + 1] if count > 3 else None, common][k % 3]
            points = list(range(count + 4)) if own is None else own
            xs, ys = deltas_for(len(points), 150 if k == 0 else 60), deltas_for(len(points), 40)
            # (the advance is not left to the interpolation of other points)
            left, right = rng.randrange(-20, 21), rng.randrange(-60, 160)
            ys = [0 if p >= count else y for p, y in zip(points, ys)]
            xs = [left if p == count else right if p == count + 1 else 0 if p > count + 1 else x for p, x in zip(points, xs)]
            moves.append((r, right - left))
            serialized = (b'' if own is common else pack_points(own)) + pack_deltas(xs) + pack_deltas(ys)
            flags = 0 if own is common else 0x2000
            middle = any(not (s == 0 and e == p or e == 0 and s == p) for s, p, e in region.values())
            if region in shared and not middle: header = u16(len(serialized), flags | shared.index(region))
            else: header = u16(len(serialized), flags | 0x8000 | (0x4000 if middle else 0)) + peaks(region)
            if middle:
                header += f2(*[region.get(a, (0, 0, 0))[0] for a in range(len(AXES))]) + f2(*[region.get(a, (0, 0, 0))[2] for a in range(len(AXES))])
            headers += header
            body += serialized
        data = u16(0x8000 | len(chosen), 4 + len(headers)) + headers + body
        datas.append(data + b'\0' * (-len(data) % 4))
        advances.append(dict(moves))
    offsets = [0]
    for d in datas: offsets.append(offsets[-1] + len(d))
    tuples = b''.join(peaks(r) for r in shared)
    array = 20 + 4 * len(offsets)
    return u16(1, 0, len(AXES), len(shared)) + u32(array) + u16(len(datas), 1) + u32(array + len(tuples)) + u32(*offsets) + tuples + b''.join(datas), advances


def index2(items):
    """An INDEX of CFF2."""
    if not items: return u32(0)
    offsets = [1]
    for i in items: offsets.append(offsets[-1] + len(i))
    return u32(len(items)) + u8(4) + u32(*offsets) + b''.join(items)


def number(v):
    if -107 <= v <= 107: return u8(v + 139)
    return b'\x1c' + s16(v)


def cff2(shapes):
    used = [0, 1, 2, 7]
    def blended(values):
        rows = [[rng.randrange(-40, 41) for _ in used] for _ in values]
        return b''.join(number(v) for v in values) + b''.join(number(d) for row in rows for d in row) + number(len(values)) + b'\x10'
    strings = []
    for _, contours in shapes:
        s = b''
        x = y = 0
        for c in contours if not contours or isinstance(contours[0], list) else []:
            s += blended([c[0][0] - x, c[0][1] - y]) + b'\x15'
            x, y = c[0][:2]
            if all(p[2] for p in c):
                for px, py, _ in c[1:]:
                    s += blended([px - x, py - y]) + b'\x05'
                    x, y = px, py
            else:   # rounds: four cubic curves
                cx, r = c[2][0], c[0][0] - c[2][0]
                cy = c[0][1]
                k = round(r * 0.5523)
                for pts in ([(cx + r, cy - k), (cx + k, cy - r), (cx, cy - r)], [(cx - k, cy - r), (cx - r, cy - k), (cx - r, cy)],
                            [(cx - r, cy + k), (cx - k, cy + r), (cx, cy + r)], [(cx + k, cy + r), (cx + r, cy + k), (cx + r, cy)]):
                    steps = []
                    for px, py in pts:
                        steps += [px - x, py - y]
                        x, y = px, py
                    s += blended(steps) + b'\x08'
        strings.append(s)
    long = lambda v: b'\x1d' + struct.pack('>i', v)
    vstore = store([(used, [])])
    chars = index2(strings)
    top_size = 6 + 7 + 6
    start = 5 + top_size + 4   # header, top DICT, global subroutines
    variations_at = start
    chars_at = variations_at + 2 + len(vstore)
    fonts_at = chars_at + len(chars)
    private = number(50) + b'\x0a'   # (one operator: StdHW)
    font_dict = lambda at: long(len(private)) + long(at) + b'\x12'
    private_at = fonts_at + len(index2([font_dict(0)]))
    top = long(chars_at) + b'\x11' + long(fonts_at) + b'\x0c\x24' + long(variations_at) + b'\x18'
    assert len(top) == top_size
    return u8(2, 0, 5) + u16(top_size) + top + u32(0) + u16(len(vstore)) + vstore + chars + index2([font_dict(private_at)]) + private


def sfnt(version, tables):
    tables = dict(sorted(tables.items()))
    at = 12 + 16 * len(tables)
    directory, body = b'', b''
    for tag, data in tables.items():
        padded = data + b'\0' * (-len(data) % 4)
        checksum = sum(struct.unpack('>%dI' % (len(padded) // 4), padded)) & 0xFFFFFFFF
        directory += tag.encode() + u32(checksum, at + len(body), len(data))
        body += padded
    n = len(tables)
    power = 1 << (n.bit_length() - 1)
    return version + u16(n, power * 16, power.bit_length() - 1, (n - power) * 16) + directory + body


def layout():
    """GPOS: kerning of A V and V A with values that vary. GSUB: heavy As are another glyph."""
    kern_rows = [[-40, 20, 10], [15, -25, 5]]
    gdef = u16(1, 3, 0, 0, 0, 0, 0) + u32(18) + store([([0, 1, 2], kern_rows)])
    device = lambda item: u16(0, item, 0x8000)
    # PairPos 1: XAdvance and its device
    pair_head = 10 + 4
    coverage = u16(1, 2, 2, 4)
    set_size = 2 + 2 + 2 + 2
    first_set = pair_head + len(coverage)
    devices = first_set + 2 * set_size
    # (the offset of a device is from the start of the pair set's subtable)
    sets = u16(1, 4) + s16(-80) + u16(devices) + u16(1, 2) + s16(-60) + u16(devices + 6)
    pair = u16(1, pair_head) + u16(0x0044, 0, 2, first_set, first_set + set_size) + coverage + sets + device(0) + device(1)
    lookup = lambda kind, sub: u16(1, 4) + u16(kind, 0, 1, 8) + sub
    scripts = u16(1) + b'DFLT' + u16(8) + u16(4, 0) + u16(0, 0xFFFF, 1, 0)
    features = lambda tag, lookups: u16(1) + tag + u16(8) + u16(0, len(lookups)) + u16(*lookups)
    def table(tag, lookups, body, variations=b''):
        feature_list = features(tag, lookups)
        head = 14 if variations else 10
        at = head + len(scripts)
        lookups_at = at + len(feature_list)
        out = u16(1, 1 if variations else 0, head, at, lookups_at)
        if variations: out += u32(lookups_at + len(body))
        return out + scripts + feature_list + body + variations
    single = u16(1, 6) + s16(HEAVY - 2) + u16(1, 1, 2)
    conditions = u16(1) + u32(6) + u16(1, 0) + f2(0.6, 1)
    swap = u16(1, 0, 1, 0) + u32(12) + u16(0, 1, 0)
    record_at = 16
    variations = u16(1, 0) + u32(1) + u32(record_at, record_at + len(conditions)) + conditions + swap
    return gdef, table(b'kern', [0], lookup(2, pair)), table(b'rvrn', [], lookup(1, single), variations)


def common_tables(infos, advances_min, moves, with_hvar, mapped):
    codes = sorted(CMAP)
    n = len(codes) + 1
    power = 1 << (n.bit_length() - 1)
    sub = u16(n * 2, power * 2, power.bit_length() - 1, (n - power) * 2) + u16(*codes, 0xFFFF) + u16(0) + u16(*codes, 0xFFFF) + u16(*[(CMAP[c] - c) & 0xFFFF for c in codes], 1) + u16(*[0] * n)
    sub = u16(4, 6 + len(sub), 0) + sub
    gdef, gpos, gsub = layout()
    names = [(1, 'TCOS Variable Test'), (2, 'Regular'), (256, 'Axis')]
    text = b''.join(t.encode('utf-16-be') for _, t in names)
    records, at = b'', 0
    for i, t in names:
        records += u16(3, 1, 0x409, i, len(t) * 2, at)
        at += len(t) * 2
    avar_maps = [[(-1, -1), (-0.5, -0.7), (0, 0), (0.4, 0.2), (0.8, 0.9), (1, 1)], [(-1, -1), (0, 0), (1, 1)], [], [], []]
    tables = {
        'head': u16(1, 0) + u32(0x10000, 0, 0x5F0F3CF5) + u16(0, 1000) + bytes(16) + s16(0, -200, 800, 800) + u16(0, 8) + s16(2, 1, 0),
        'hhea': u16(1, 0) + s16(800, -200, 90) + u16(800) + s16(0, 0, 800, 1, 0, 0, 0, 0, 0, 0, 0) + u16(len(SHAPES)),
        'maxp': u32(0x10000) + u16(len(SHAPES), 64, 4, 64, 4, 1, 0, 0, 0, 0, 0, 0, 2, 2),
        'hmtx': b''.join(u16(a) + s16(m) for (a, _), m in zip(SHAPES, advances_min)),
        'OS/2': u16(4) + s16(600) + u16(400, 5, 0) + s16(*[0] * 10) + s16(0) + bytes(10) + u32(0, 0, 0, 0) + b'TCOS' + u16(0x40, 0x20, 0xC4) + s16(800, -200, 90) + u16(800, 200) + u32(1, 0)
                + s16(500, 700) + u16(0, 0x20, 2),
        'post': u32(0x30000) + bytes(28),
        'cmap': u16(0, 1, 3, 1) + u32(12) + sub,
        'name': u16(0, len(names), 6 + len(records)) + records + text,
        'fvar': u16(1, 0, 16, 2, len(AXES), 20, 0, 4 + 4 * len(AXES)) + b''.join(t.encode() + fixed(lo) + fixed(d) + fixed(hi) + u16(0, 256) for t, lo, d, hi in AXES),
        'avar': u16(1, 0, 0, len(AXES)) + b''.join(u16(len(m)) + b''.join(f2(a, b) for a, b in m) for m in avar_maps),
        'GDEF': gdef, 'GPOS': gpos, 'GSUB': gsub,
    }
    records = sorted([(b'hasc', 0), (b'hdsc', 1), (b'xhgt', 2), (b'hlgp', 3)])
    tables['MVAR'] = u16(1, 0, 0, 8, len(records), 12 + 8 * len(records)) + b''.join(t + u16(0, i) for t, i in records) + store([([0, 2], [[50, -10], [-30, 5], [40, 0], [20, 7]])])
    if with_hvar:
        used = list(range(len(REGIONS)))
        rows = [[m.get(r, 0) for r in used] for m in moves]
        if mapped:   # (in the opposite order, through a map; what stands at the end of the map serves all others)
            s = store([(used, rows[::-1])])
            tables['HVAR'] = u16(1, 0) + u32(20, 20 + len(s), 0, 0) + s + u8(0, 0x03) + u16(len(rows)) + b''.join(u8(len(rows) - 1 - i) for i in range(len(rows)))
        else:
            tables['HVAR'] = u16(1, 0) + u32(20, 0, 0, 0) + store([(used, rows)])
    return tables


def main():
    glyphs, infos, mins = [], [], []
    for _, contours in SHAPES:
        if not contours:
            data, info = b'', (0, 0, [])
        elif isinstance(contours[0], list):
            data, info = glyph_bytes(contours)
        else:
            data = s16(-1, 20, 0, 680, 880) + b''.join(u16((0x20 if i + 1 < len(contours) else 0) | 0x3, g) + s16(x, y) for i, (g, x, y, _) in enumerate(contours))
            data += b'\0' * (-len(data) % 4)
            info = (20, len(contours), [])
        glyphs.append(data)
        infos.append((info[1], info[2]))
        mins.append(info[0])
    loca = [0]
    for g in glyphs: loca.append(loca[-1] + len(g))
    variations, moves = gvar(infos)
    for name, hvar in (('variable.ttf', True), ('variable-no-hvar.ttf', False)):
        tables = common_tables(infos, mins, moves, hvar, False)
        tables.update({'glyf': b''.join(glyphs), 'loca': u32(*loca), 'gvar': variations})
        write(name, sfnt(b'\0\1\0\0', tables))
    tables = common_tables(infos, mins, moves, True, True)
    tables['CFF2'] = cff2(SHAPES)
    write('variable-cff2.otf', sfnt(b'OTTO', tables))


# ---- a font with every kind of GSUB and GPOS lookup ----

def layout_font():
    a = lambda c: ord(c) - 96                     # 1..26, then 27..52 other forms, two marks, and a ligature of three
    other = lambda c: a(c) + 26
    ACUTE, DOT, FFI = 53, 54, 55
    cover = lambda *g: u16(1, len(g), *sorted(g))
    ranges = lambda *r: u16(2, len(r)) + b''.join(u16(lo, hi, i) for lo, hi, i in r)

    def block(head, *parts):
        """`head` gets the offsets of the parts, in their order, where it has None."""
        size = sum(2 if h is None or isinstance(h, int) else len(h) for h in head)
        offsets, at = [], size
        for p in parts:
            offsets.append(at)
            at += len(p)
        it = iter(offsets)
        return b''.join(u16(next(it)) if h is None else u16(h & 0xFFFF) if isinstance(h, int) else h for h in head) + b''.join(parts)

    def classes(of, fmt):
        if fmt == 1:
            lo, hi = min(of), max(of)
            return u16(1, lo, hi - lo + 1) + u16(*[of.get(g, 0) for g in range(lo, hi + 1)])
        return u16(2, len(of)) + b''.join(u16(g, g, c) for g, c in sorted(of.items()))

    def lookup(kind, flags, *subs, mark_set=None):
        return block([kind, flags, len(subs)] + [None] * len(subs) + ([mark_set] if mark_set is not None else []), *subs)

    def extension(table_kind, kind, sub): return u16(1, kind) + u32(8) + sub

    def rule(glyphs, records): return u16(len(glyphs), len(records)) + u16(*glyphs[1:]) + b''.join(u16(*r) for r in records)
    def chain_rule(before, glyphs, after, records):
        return u16(len(before), *before[::-1]) + u16(len(glyphs), *glyphs[1:]) + u16(len(after), *after) + u16(len(records)) + b''.join(u16(*r) for r in records)
    one = lambda delta, *g: block([1, None, delta], cover(*g))
    def ligatures(sets):
        firsts = sorted(sets)
        parts = [block([len(sets[f])] + [None] * len(sets[f]), *[u16(to, len(rest) + 1, *rest) for rest, to in sets[f]]) for f in firsts]
        return block([1, None, len(firsts)] + [None] * len(firsts), cover(*firsts), *parts)

    kinds = {a('p'): 1, a('q'): 2, a('r'): 3}
    gsub = [
        lookup(1, 0, block([2, None, 26, u16(*range(27, 53))], ranges((1, 26, 0)))),                                                            # 0 smcp
        lookup(2, 0, block([1, None, 2, None, None], cover(a('m'), a('w')), u16(2, a('n'), a('n')), u16(3, a('v'), a('v'), other('v')))),           # 1 ccmp
        lookup(3, 0, block([1, None, 1, None], cover(a('a')), u16(3, 27, 28, 29))),                                                             # 2 salt
        lookup(4, 8, ligatures({a('f'): [((a('f'), a('i')), FFI), ((a('i'),), other('f')), ((a('f'),), other('i'))]})),                          # 3 liga, over marks
        lookup(1, 0, one(26, a('y'), a('e'), a('q'), a('u'))),                                                                                 # 4 used by the rules
        lookup(5, 0, block([1, None, 1, None], cover(a('x')), block([2, None, None], rule([a('x'), a('y'), a('z')], [(1, 4)]), rule([a('x'), a('e')], [(1, 4), (0, 10)])))),   # 5
        lookup(5, 8, block([2, None, None, 4, 0, None, 0, 0], cover(a('p')), classes(kinds, 1), block([1, None], rule([1, 2, 3], [(1, 4)])))),     # 6
        lookup(5, 0, block([3, 3, 1, None, None, None, 1, 4], cover(a('s')), cover(a('t'), a('u')), cover(a('u')))),                                # 7
        lookup(6, 0, block([1, None, 1, None], cover(a('e')), block([1, None], chain_rule([a('b'), a('c')], [a('e')], [a('d')], [(0, 4)])))),       # 8
        lookup(6, 0, block([2, None, None, None, None, 3, 0, 0, None], cover(a('q')), classes(kinds, 2), classes(kinds, 1), classes(kinds, 2),
                           block([1, None], chain_rule([3], [2], [1, 3], [(0, 4)])))),                                                           # 9
        lookup(6, 0, block([3, 1, None, 2, None, None, 1, None, 2, 1, 4, 0, 11], cover(a('g'), a('h')), cover(a('y'), a('x')), cover(a('y'), a('u')), cover(a('j')))),   # 10
        lookup(7, 0, extension(b'GSUB', 1, one(26, a('x'), a('o')))),                                                                           # 11
        lookup(8, 0, block([1, None, 1, None, 1, None, 2, other('k'), other('l')], cover(a('k'), a('l')), cover(a('j'), a('k'), a('l')), cover(a('k'), a('l'), other('k'), other('l')))),  # 12
    ]
    anchor = lambda x, y: u16(1) + s16(x, y)
    def marks(list_): return block([len(list_)] + [x for cls, _ in list_ for x in (cls, None)], *[p for _, p in list_])
    def matrix(rows): return block([len(rows)] + [None if p else 0 for row in rows for p in row], *[p for row in rows for p in row if p])
    mark_array = marks([(0, anchor(100, 500)), (1, anchor(120, -20))])
    letters = list(range(1, 27))
    ligature = block([2, None, None], *[block([2, None, None, None, None], anchor(100, 720), anchor(90, -30), anchor(400, 730), anchor(390, -35)),
                                        block([3, None, None, None, None, 0, None], anchor(80, 720), anchor(70, -30), anchor(250, 730), anchor(260, -35), anchor(500, -40))])
    class_one, class_two = {a('a'): 1, a('v'): 2, a('w'): 2, a('t'): 3}, {a('a'): 1, a('o'): 2, a('e'): 2, a('v'): 3}
    pairs = b''.join(s16(-(10 * i + 3 * j) if i and j else 0, 4 * i * j) for i in range(4) for j in range(4))   # (XAdvance, XPlacement of the second)
    gpos = [
        lookup(1, 0, block([1, None, 0x0007, u16(10, 20, 30)], cover(a('b'))), block([2, None, 0x0005, 2, u16(5, 15, 0xFFF6, 25)], cover(a('c'), a('d')))),   # 0 dist
        lookup(2, 8, block([2, None, 4, 1, None, None, 4, 4, pairs], cover(a('a'), a('v'), a('w'), a('t')), classes(class_one, 2), classes(class_two, 1))),  # 1 kern
        lookup(3, 8, block([1, None, 3, None, None, None, None, 0, None], cover(a('k'), a('l'), a('m')), anchor(20, 100), anchor(480, 160), anchor(30, 60), anchor(470, 20), anchor(500, 0))),  # 2 curs
        lookup(4, 0, block([1, None, None, 2, None, None], cover(ACUTE, DOT), cover(*letters), mark_array, matrix([[anchor(250 + g, 700 + g), anchor(260 - g, -20)] for g in letters]))),  # 3 mark
        lookup(5, 0, block([1, None, None, 2, None, None], cover(ACUTE, DOT), cover(other('f'), FFI), mark_array, ligature)),                        # 4 mark
        lookup(6, 0, block([1, None, None, 2, None, None], cover(ACUTE, DOT), cover(ACUTE, DOT), mark_array, matrix([[anchor(110, 760), None], [None, anchor(130, -260)]]))),  # 5 mkmk
        lookup(1, 0, block([1, None, 0x0004, u16(77)], cover(a('g'), a('h')))),                                                                    # 6 used by the rules
        lookup(7, 0, block([1, None, 1, None], cover(a('g')), block([1, None], rule([a('g'), a('h')], [(1, 6), (0, 6)])))),                          # 7
        lookup(8, 0, block([3, 1, None, 1, None, 0, 1, 0, 6], cover(a('s')), cover(a('h')))),                                                        # 8
        lookup(9, 0, extension(b'GPOS', 2, block([1, None, 4, 0, 1, None], cover(a('r')), u16(2, a('r'), 0xFFCE, a('s'), 0xFFE2)))),                 # 9
    ]
    def table(features, lookups):
        names = sorted(features)
        scripts = block([1, b'DFLT', None], block([None, 0], u16(0, 0xFFFF, len(names), *range(len(names)))))
        feature_list = block([len(names)] + [x for n in names for x in (n, None)], *[u16(0, len(features[n]), *features[n]) for n in names])
        return block([1, 0, None, None, None], scripts, feature_list, block([len(lookups)] + [None] * len(lookups), *lookups))
    gdef = block([1, 0, None, 0, 0, None], classes({**{g: 1 for g in range(1, 53)}, other('f'): 2, FFI: 2, ACUTE: 3, DOT: 3}, 2), classes({ACUTE: 1, DOT: 2}, 1))
    count = 56
    codes = sorted([(96 + g, g) for g in range(1, 27)] + [(0x301, ACUTE), (0x323, DOT)])
    n = len(codes) + 1
    power = 1 << (n.bit_length() - 1)
    sub = u16(n * 2, power * 2, power.bit_length() - 1, (n - power) * 2) + u16(*[c for c, _ in codes], 0xFFFF) + u16(0) + u16(*[c for c, _ in codes], 0xFFFF)
    sub += u16(*[(g - c) & 0xFFFF for c, g in codes], 1) + u16(*[0] * n)
    shape, _ = glyph_bytes([box(40, 0, 440, 500)])
    tables = common_tables([], [], [], False, False)
    for t in ('fvar', 'avar', 'MVAR'): del tables[t]
    tables.update({'hmtx': b''.join(u16(400 + 7 * g) + s16(40) for g in range(count)), 'glyf': shape, 'loca': u32(*[0] * count, len(shape)), 'cmap': u16(0, 1, 3, 1) + u32(12) + u16(4, 6 + len(sub), 0) + sub,
                   'maxp': u32(0x10000) + u16(count, 64, 4, 64, 4, 1, 0, 0, 0, 0, 0, 0, 2, 2), 'GDEF': gdef,
                   'GSUB': table({b'smcp': [0], b'ccmp': [1], b'salt': [2], b'liga': [3], b'calt': [5, 6, 7, 8, 9, 10, 12]}, gsub),
                   'GPOS': table({b'dist': [0, 7, 8], b'kern': [1, 9], b'curs': [2], b'mark': [3, 4], b'mkmk': [5]}, gpos)})
    hhea = bytearray(tables['hhea'])
    hhea[-2:] = u16(count)
    tables['hhea'] = bytes(hhea)
    write('layout.ttf', sfnt(b'\0\1\0\0', tables))


def write(name, data):
    path = os.path.join(OUT, name)
    with open(path, 'wb') as f: f.write(data)
    print(os.path.normpath(path), len(data))


main()
layout_font()

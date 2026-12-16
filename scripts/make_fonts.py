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
"""Builds the bundled font data (src/Font/FontData*.cpp) from OFL TrueType fonts.

Host-only developer tool, not part of the OS build; needs no packages. It subsets each source font to the
code points the browser needs, strips the TrueType hinting programs (the rasteriser does not run them), keeps
the 'kern' pairs between the kept glyphs, writes a fresh 'name' table (the Liberation fonts reserve the name
"Liberation", so the subsets are renamed "TCOS ...") and wraps the result as WOFF 1.0 to keep the binary small.

Usage: scripts/make_fonts.py [--liberation DIR] [--noto DIR] [--out DIR]
"""
import argparse
import struct
import zlib
import os

BASIC = [(0x20, 0x7E), (0xA0, 0xFF)]
LATIN_EXT = [(0x100, 0x17F), (0x192, 0x192), (0x1A0, 0x1A1), (0x1AF, 0x1B0), (0x2C6, 0x2C7), (0x2D8, 0x2DD)]
GREEK_CYR = [(0x370, 0x3FF), (0x400, 0x4FF)]
PUNCT = [(0x2010, 0x2027), (0x2030, 0x205E), (0x20A0, 0x20BF), (0x2100, 0x2122), (0x2126, 0x2126), (0x2153, 0x215E),
         (0x2190, 0x21FF), (0x2200, 0x22FF), (0x2300, 0x2311), (0x2500, 0x257F), (0x2580, 0x259F), (0x25A0, 0x25FF),
         (0x2600, 0x2603), (0x2605, 0x2606), (0x2660, 0x2667), (0x2713, 0x2714), (0xFB01, 0xFB02), (0xFFFD, 0xFFFD)]
FALLBACK = [(0x20, 0x7E), (0xA0, 0x24F), (0x250, 0x2FF), (0x300, 0x36F), (0x370, 0x52F), (0x1E00, 0x1EFF),
            (0x2000, 0x206F), (0x2070, 0x209F), (0x20A0, 0x20CF), (0x2100, 0x214F), (0x2150, 0x218F), (0x2190, 0x23FF),
            (0x2400, 0x2426), (0x2460, 0x24FF), (0x2500, 0x25FF), (0x2600, 0x2605), (0x2660, 0x2667), (0x2700, 0x27BF),
            (0xFB00, 0xFB06), (0xFFFD, 0xFFFD)]

# The languages the Bible was written in: Hebrew with its points and accents, and Greek with breathings and accents.
SCRIPTURE = [(0x20, 0x7E), (0xA0, 0xA0), (0x300, 0x36F), (0x370, 0x3FF), (0x590, 0x5FF), (0x1F00, 0x1FFF), (0xFB1D, 0xFB4F)]


# The Arabic script as Arabic, Persian, Urdu, Kurdish, Pashto and Sindhi write it, with the presentation forms.
ARABIC = [(0x600, 0x6FF), (0x750, 0x77F), (0xFB50, 0xFDFF), (0xFE70, 0xFEFC)]

# Dingbats (the set of ITC Zapf Dingbats, a standard font of PDF), and the pieces of tall brackets that the Symbol font has.
SYMBOLS = [(0x239B, 0x23AE), (0x2460, 0x2469), (0x25A0, 0x25A0), (0x25B2, 0x25B2), (0x25BC, 0x25BC), (0x25C6, 0x25C6), (0x25CF, 0x25CF),
           (0x25D7, 0x25D7), (0x2605, 0x2605), (0x2610, 0x2612), (0x260E, 0x260E), (0x261B, 0x261B), (0x261E, 0x261E), (0x2660, 0x2667),
           (0x2701, 0x27BE)]


def u16(d, o): return struct.unpack_from(">H", d, o)[0]
def i16(d, o): return struct.unpack_from(">h", d, o)[0]
def u32(d, o): return struct.unpack_from(">I", d, o)[0]


def parse_sfnt(d):
    n = u16(d, 4)
    tables = {}
    for i in range(n):
        tag = d[12 + 16 * i:16 + 16 * i].decode("latin1")
        off, ln = u32(d, 20 + 16 * i), u32(d, 24 + 16 * i)
        tables[tag] = d[off:off + ln]
    return tables


def cmap_map(cm):
    """code point -> glyph id, from the best Unicode subtable."""
    best = None
    for i in range(u16(cm, 2)):
        plat, enc, off = u16(cm, 4 + 8 * i), u16(cm, 6 + 8 * i), u32(cm, 8 + 8 * i)
        fmt = u16(cm, off)
        rank = 3 if (plat, enc, fmt) == (3, 10, 12) else 2 if (plat, enc, fmt) == (3, 1, 4) else 1 if fmt in (4, 12) and plat == 0 else 0
        if rank and (best is None or rank > best[0]): best = (rank, off, fmt)
    _, off, fmt = best
    m = {}
    if fmt == 12:
        for g in range(u32(cm, off + 12)):
            s, e, gl = struct.unpack_from(">III", cm, off + 16 + 12 * g)
            for c in range(s, e + 1): m[c] = gl + c - s
    else:
        segx2 = u16(cm, off + 6)
        seg = segx2 // 2
        ends, starts = off + 14, off + 16 + segx2
        deltas, ros = starts + segx2, starts + 2 * segx2
        for k in range(seg):
            e, s, dl, ro = u16(cm, ends + 2 * k), u16(cm, starts + 2 * k), u16(cm, deltas + 2 * k), u16(cm, ros + 2 * k)
            for c in range(s, e + 1):
                if c == 0xFFFF: continue
                if ro == 0: g = (c + dl) & 0xFFFF
                else:
                    g = u16(cm, ros + 2 * k + ro + 2 * (c - s))
                    if g: g = (g + dl) & 0xFFFF
                if g: m[c] = g
    return m


def glyph_slices(t):
    loca, glyf = t["loca"], t["glyf"]
    n = u16(t["maxp"], 4)
    long = i16(t["head"], 50)
    offs = [u32(loca, 4 * i) if long else 2 * u16(loca, 2 * i) for i in range(n + 1)]
    return [glyf[offs[i]:offs[i + 1]] for i in range(n)]


def components(g):
    """(offset of the glyph-index field, glyph index) for each component of a composite glyph."""
    out, p = [], 10
    while True:
        flags, gi = u16(g, p), u16(g, p + 2)
        out.append((p + 2, gi, flags, p))
        p += 4 + (4 if flags & 1 else 2)
        if flags & 8: p += 2
        elif flags & 0x40: p += 4
        elif flags & 0x80: p += 8
        if not flags & 0x20: return out, p


def rewrite_glyph(g, remap):
    if not g: return b""
    nc = i16(g, 0)
    if nc >= 0:
        ilen = u16(g, 10 + 2 * nc)
        new = g[:10 + 2 * nc] + b"\0\0" + g[12 + 2 * nc + ilen:]
    else:
        comps, end = components(g)
        new = bytearray(g[:10])
        for k, (gp, gi, flags, p) in enumerate(comps):
            nxt = comps[k + 1][3] if k + 1 < len(comps) else end
            piece = bytearray(g[p:nxt])
            struct.pack_into(">H", piece, 0, flags & ~0x100)
            struct.pack_into(">H", piece, 2, remap[gi])
            new += piece
    while len(new) % 4: new += b"\0"
    return bytes(new)


def kern_pairs(t):
    k = t.get("kern")
    pairs = {}
    if not k or u16(k, 0) != 0: return pairs
    p = 4
    for _ in range(u16(k, 2)):
        ln, cov = u16(k, p + 2), u16(k, p + 4)
        if cov >> 8 == 0 and cov & 1 and not cov & 6:
            for j in range(u16(k, p + 6)):
                l, r, v = struct.unpack_from(">HHh", k, p + 14 + 6 * j)
                pairs[(l, r)] = v
        p += ln
    return pairs


def build_kern(pairs):
    items = sorted(pairs.items())
    if not items: return None
    out = struct.pack(">HH", 0, 0)
    count = 0
    for s in range(0, len(items), 8000):
        chunk = items[s:s + 8000]
        n = len(chunk)
        sr = 1
        while sr * 2 <= n: sr *= 2
        es = sr.bit_length() - 1
        out += struct.pack(">HHHHHHH", 0, 14 + 6 * n, 1, n, sr * 6, es, n * 6 - sr * 6)
        for (l, r), v in chunk: out += struct.pack(">HHh", l, r, v)
        count += 1
    return struct.pack(">HH", 0, count) + out[4:]


def build_cmap(m):
    """A format 4 (BMP) and a format 12 subtable."""
    bmp = sorted((c, g) for c, g in m.items() if c < 0xFFFF)
    segs = []
    for c, g in bmp:
        if segs and segs[-1][1] + 1 == c and segs[-1][2] + (c - segs[-1][0]) == g:
            segs[-1][1] = c
        else:
            segs.append([c, c, g])
    segs.append([0xFFFF, 0xFFFF, 0])
    n = len(segs)
    sr = 1
    while sr * 2 <= n: sr *= 2
    f4 = struct.pack(">HHHHHHH", 4, 16 + 8 * n, 0, n * 2, sr * 2, sr.bit_length() - 1, n * 2 - sr * 2)
    f4 += b"".join(struct.pack(">H", s[1]) for s in segs) + b"\0\0"
    f4 += b"".join(struct.pack(">H", s[0]) for s in segs)
    f4 += b"".join(struct.pack(">H", (s[2] - s[0]) & 0xFFFF) if s[0] != 0xFFFF else struct.pack(">H", 1) for s in segs)
    f4 += b"\0\0" * n
    groups = []
    for c, g in sorted(m.items()):
        if groups and groups[-1][1] + 1 == c and groups[-1][2] + (c - groups[-1][0]) == g:
            groups[-1][1] = c
        else:
            groups.append([c, c, g])
    f12 = struct.pack(">HHIII", 12, 0, 16 + 12 * len(groups), 0, len(groups))
    f12 += b"".join(struct.pack(">III", *g) for g in groups)
    head = struct.pack(">HH", 0, 2) + struct.pack(">HHI", 3, 1, 20) + struct.pack(">HHI", 3, 10, 20 + len(f4))
    return head + f4 + f12


def build_name(family, style, copyright_text, license_text, license_url):
    full = family + (" " + style if style != "Regular" else "")
    ps = full.replace(" ", "-")
    recs = [(0, copyright_text), (1, family if style in ("Regular", "Bold", "Italic", "Bold Italic") else family), (2, style),
            (3, ps + ";subset"), (4, full), (5, "Version 1.0"), (6, ps), (13, license_text), (14, license_url)]
    strs, body = [], b""
    for nid, text in recs:
        enc = text.encode("utf-16-be")
        strs.append((nid, len(enc), len(body)))
        body += enc
    out = struct.pack(">HHH", 0, len(recs), 6 + 12 * len(recs))
    for nid, ln, off in strs: out += struct.pack(">HHHHHH", 3, 1, 0x409, nid, ln, off)
    return out + body


def checksum(b):
    b = b + b"\0" * (-len(b) % 4)
    return sum(struct.unpack(">%dI" % (len(b) // 4), b)) & 0xFFFFFFFF


def coverage(t, o):
    """The glyphs of an OpenType coverage table, in its order."""
    if u16(t, o) == 1: return [u16(t, o + 4 + 2 * i) for i in range(u16(t, o + 2))]
    return [g for i in range(u16(t, o + 2)) for g in range(u16(t, o + 4 + 6 * i), u16(t, o + 6 + 6 * i) + 1)]


def arabic_forms(t):
    """The joining forms of an Arabic font: {"fina" | "init" | "medi": {glyph: glyph}}, and {"rlig": {(lam, alef): ligature}}, from its GSUB table."""
    g = t["GSUB"]
    scripts, features, lookups = u16(g, 4), u16(g, 6), u16(g, 8)
    out = {"fina": {}, "init": {}, "medi": {}, "rlig": {}}
    for i in range(u16(g, scripts)):
        if g[scripts + 2 + 6 * i:scripts + 6 + 6 * i] != b"arab": continue
        script = scripts + u16(g, scripts + 6 + 6 * i)
        lang = script + u16(g, script)
        for k in (u16(g, lang + 6 + 2 * j) for j in range(u16(g, lang + 4))):
            tag = g[features + 2 + 6 * k:features + 6 + 6 * k].decode("latin1")
            into = "rlig" if tag == "liga" else tag   # (this font has some of lam with alef there)
            if into not in out: continue
            feature = features + u16(g, features + 6 + 6 * k)
            for q in range(u16(g, feature + 2)):
                lookup = lookups + u16(g, lookups + 2 + 2 * u16(g, feature + 4 + 2 * q))
                for sub in (lookup + u16(g, lookup + 6 + 2 * x) for x in range(u16(g, lookup + 4))):
                    cov = coverage(g, sub + u16(g, sub + 2))
                    if u16(g, lookup) == 1 and into != "rlig":
                        for n, gl in enumerate(cov): out[into][gl] = (gl + u16(g, sub + 4)) & 0xFFFF if u16(g, sub) == 1 else u16(g, sub + 6 + 2 * n)
                    elif u16(g, lookup) == 4 and into == "rlig":
                        for n, gl in enumerate(cov):
                            ls = sub + u16(g, sub + 6 + 2 * n)
                            for l in (ls + u16(g, ls + 2 + 2 * x) for x in range(u16(g, ls))):
                                if u16(g, l + 2) == 2: out["rlig"][(gl, u16(g, l + 4))] = u16(g, l)
    return out


def build_gsub(forms):
    """A GSUB table with the features of arabic_forms() for the script "arab"."""
    def cov(glyphs): return struct.pack(">HH", 1, len(glyphs)) + b"".join(struct.pack(">H", g) for g in glyphs)
    tags = sorted(k for k in forms if forms[k])
    lookups = []
    for tag in tags:
        m = forms[tag]
        if tag == "rlig":
            firsts = sorted({a for a, _ in m})
            sets, at = [], 6 + 2 * len(firsts)
            for f in firsts:
                pairs = sorted((b, lig) for (a, b), lig in m.items() if a == f)
                sets.append(struct.pack(">H", len(pairs)) + b"".join(struct.pack(">H", 2 + 2 * len(pairs) + 6 * i) for i in range(len(pairs))) +
                            b"".join(struct.pack(">HHH", lig, 2, b) for b, lig in pairs))
            offs = []
            for x in sets: offs.append(at); at += len(x)
            sub = struct.pack(">HHH", 1, at, len(firsts)) + b"".join(struct.pack(">H", o) for o in offs) + b"".join(sets) + cov(firsts)
            lookups.append(struct.pack(">HHHH", 4, 9, 1, 8) + sub)   # (9: right to left, marks between the two are passed over)
        else:
            glyphs = sorted(m)
            sub = struct.pack(">HHH", 2, 6 + 2 * len(glyphs), len(glyphs)) + b"".join(struct.pack(">H", m[g]) for g in glyphs) + cov(glyphs)
            lookups.append(struct.pack(">HHHH", 1, 9, 1, 8) + sub)
    n = len(tags)
    lang = struct.pack(">HHH", 0, 0xFFFF, n) + b"".join(struct.pack(">H", i) for i in range(n))
    script_list = struct.pack(">H4sH", 1, b"arab", 8) + struct.pack(">HH", 4, 0) + lang
    feature_list = struct.pack(">H", n) + b"".join(struct.pack(">4sH", tag.encode(), 2 + 6 * n + 6 * i) for i, tag in enumerate(tags)) + \
        b"".join(struct.pack(">HHH", 0, 1, i) for i in range(n))
    at, offs = 2 + 2 * n, []
    for x in lookups: offs.append(at); at += len(x)
    lookup_list = struct.pack(">H", n) + b"".join(struct.pack(">H", o) for o in offs) + b"".join(lookups)
    return struct.pack(">HHHHH", 1, 0, 10, 10 + len(script_list), 10 + len(script_list) + len(feature_list)) + script_list + feature_list + lookup_list


def stroke_glyph(pieces, width):
    """A glyph drawn as one stroke `width` wide along quadratic pieces ((x0, y0), (x1, y1), (x2, y2)), each starting where the one before ends."""
    left, right = [], []
    for n, (a, b, c) in enumerate(pieces):
        steps = 12 if (b[0] - a[0]) * (c[1] - a[1]) != (b[1] - a[1]) * (c[0] - a[0]) else 1
        for i in range(0 if n == 0 else 1, steps + 1):
            s = i / steps
            x, y = ((1 - s) ** 2 * a[k] + 2 * s * (1 - s) * b[k] + s * s * c[k] for k in (0, 1))
            dx, dy = (2 * (1 - s) * (b[k] - a[k]) + 2 * s * (c[k] - b[k]) for k in (0, 1))
            l = (dx * dx + dy * dy) ** 0.5
            ox, oy = -dy / l * width / 2, dx / l * width / 2
            left.append((round(x + ox), round(y + oy)))
            right.append((round(x - ox), round(y - oy)))
    points = left + right[::-1]
    if sum(points[i - 1][0] * p[1] - p[0] * points[i - 1][1] for i, p in enumerate(points)) > 0: points.reverse()   # (clockwise: filled)
    xs, ys = [p[0] for p in points], [p[1] for p in points]
    out = struct.pack(">hhhhh", 1, min(xs), min(ys), max(xs), max(ys)) + struct.pack(">HH", len(points) - 1, 0) + b"\x01" * len(points)
    for k in (0, 1): out += b"".join(struct.pack(">h", p[k] - (points[i - 1][k] if i else 0)) for i, p in enumerate(points))
    return out


def composite_glyph(glyphs, parts):
    """A glyph of others: (glyph id, dx, dy) each."""
    boxes = [tuple(v + (dx if k % 2 == 0 else dy) for k, v in enumerate(struct.unpack_from(">hhhh", glyphs[g], 2))) for g, dx, dy in parts]
    out = struct.pack(">hhhhh", -1, min(b[0] for b in boxes), min(b[1] for b in boxes), max(b[2] for b in boxes), max(b[3] for b in boxes))
    for i, (g, dx, dy) in enumerate(parts): out += struct.pack(">HHhh", 0x0003 | (0x20 if i + 1 < len(parts) else 0), g, dx, dy)   # (words, offsets)
    return out


def add_urdu(t, cm, glyphs, metrics, forms):
    """DejaVu Sans lacks a few letters that every page of Urdu has. Heh goal borrows the shapes of heh, teh marbuta goal those of teh marbuta, and heh
    with yeh above is a heh with a hamza; yeh barree and the full stop are drawn here, as plain strokes as thick as the rest of the font."""
    def advance(g):
        nh = u16(t["hhea"], 34)
        return u16(t["hmtx"], 4 * min(g, nh - 1))
    def add(glyph, adv):
        glyphs.append(glyph)
        metrics[len(glyphs) - 1] = (adv, i16(glyph, 2))
        return len(glyphs) - 1
    def letter(cp, isolated, final, presentation=()):
        cm[cp] = isolated
        if final: forms["fina"][isolated] = final
        for p, g in zip(presentation, (isolated, final)): cm[p] = g
    def copy(g): return add(composite_glyph(glyphs, [(g, 0, 0)]), advance(g))   # (a glyph of its own: the forms are looked up by glyph)
    thick = struct.unpack_from(">h", glyphs[cm[0x640]], 8)[0]   # (how tall a tatweel is)
    heh, heh_final, hamza = cm[0xFEE9], cm[0xFEEA], cm[0x654]
    goal = copy(heh)
    letter(0x6C1, goal, copy(heh_final), (0xFBA6, 0xFBA7))
    for tag, p, g in (("init", 0xFBA8, 0xFEEB), ("medi", 0xFBA9, 0xFEEC)):
        forms[tag][goal] = copy(cm[g])
        cm[p] = forms[tag][goal]
    def with_hamza(g, lift):
        x0, y0, x1, y1 = struct.unpack_from(">hhhh", glyphs[g], 2)
        hx0, hy0, hx1, hy1 = struct.unpack_from(">hhhh", glyphs[hamza], 2)
        return add(composite_glyph(glyphs, [(g, 0, 0), (hamza, (x0 + x1 - hx0 - hx1) // 2, y1 + lift - hy0)]), metrics[g][0] if g in metrics else advance(g))
    letter(0x6C0, with_hamza(heh, 120), with_hamza(heh_final, 120), (0xFBA4, 0xFBA5))
    letter(0x6C2, with_hamza(heh, 120), with_hamza(heh_final, 120))
    letter(0x6C3, copy(cm[0xFE93]), copy(cm[0xFE94]))
    barree = add(stroke_glyph([((1010, 600), (700, 640), (440, 480)), ((440, 480), (180, 320), (190, 130)), ((190, 130), (205, -80), (560, -80)),
                               ((560, -80), (1140, -80), (1720, -80))], thick), 1800)
    barree_final = add(stroke_glyph([((1480, 92), (1000, 92), (520, 92)), ((520, 92), (190, 92), (190, -110)), ((190, -110), (190, -310), (520, -310)),
                                     ((520, -310), (960, -310), (1400, -310))], thick), 1460)
    letter(0x6D2, barree, barree_final, (0xFBAE, 0xFBAF))
    letter(0x6D3, with_hamza(barree, 120), with_hamza(barree_final, 160), (0xFBB0, 0xFBB1))
    cm[0x6D4] = add(stroke_glyph([((90, 92), (330, 92), (570, 92))], thick), 660)


def subset(path, ranges, family, style, copyright_text, license_text, license_url, want_kern=True, arabic=False):
    d = open(path, "rb").read()
    t = parse_sfnt(d)
    cm = cmap_map(t["cmap"])
    glyphs = glyph_slices(t)
    metrics, forms = {}, {}   # glyphs made here: (advance, left side bearing)
    if arabic:
        forms = arabic_forms(t)
        add_urdu(t, cm, glyphs, metrics, forms)
    keep = {c: g for c, g in cm.items() if any(a <= c <= b for a, b in ranges)}
    need = {0} | set(keep.values())
    for tag in ("fina", "init", "medi"):
        if forms: forms[tag] = {a: b for a, b in forms[tag].items() if a in need}
    for tag in ("fina", "init", "medi"): need |= set(forms.get(tag, {}).values())
    if forms: forms["rlig"] = {(a, b): l for (a, b), l in forms["rlig"].items() if a in need and b in need and l in need}
    todo = list(need)
    while todo:
        g = glyphs[todo.pop()]
        if g and i16(g, 0) < 0:
            for _, gi, _, _ in components(g)[0]:
                if gi not in need: need.add(gi); todo.append(gi)
    order = sorted(need)
    remap = {g: i for i, g in enumerate(order)}
    n = len(order)
    glyf, offs = b"", []
    for g in order:
        offs.append(len(glyf))
        glyf += rewrite_glyph(glyphs[g], remap)
    offs.append(len(glyf))
    long = len(glyf) >= 0x20000
    loca = b"".join(struct.pack(">I" if long else ">H", o if long else o // 2) for o in offs)
    hhea = bytearray(t["hhea"])
    struct.pack_into(">H", hhea, 34, n)
    hmtx = b""
    nh = u16(t["hhea"], 34)
    for g in order:
        if g in metrics:
            hmtx += struct.pack(">Hh", *metrics[g])
            continue
        adv = u16(t["hmtx"], 4 * min(g, nh - 1))
        lsb = i16(t["hmtx"], 4 * g + 2) if g < nh else i16(t["hmtx"], 4 * nh + 2 * (g - nh))
        hmtx += struct.pack(">Hh", adv, lsb)
    head = bytearray(t["head"])
    struct.pack_into(">I", head, 8, 0)
    struct.pack_into(">h", head, 50, 1 if long else 0)
    maxp = bytearray(t["maxp"][:32])
    struct.pack_into(">H", maxp, 4, n)
    out = {"head": bytes(head), "hhea": bytes(hhea), "maxp": bytes(maxp), "hmtx": hmtx, "cmap": build_cmap({c: remap[g] for c, g in keep.items()}),
           "loca": loca, "glyf": glyf, "OS/2": t["OS/2"], "name": build_name(family, style, copyright_text, license_text, license_url)}
    if forms:
        out["GSUB"] = build_gsub({tag: {tuple(remap[x] for x in k) if tag == "rlig" else remap[k]: remap[v] for k, v in m.items()} for tag, m in forms.items()})
    if want_kern:
        kp = {(remap[l], remap[r]): v for (l, r), v in kern_pairs(t).items() if l in remap and r in remap}
        k = build_kern(kp)
        if k: out["kern"] = k
    return out, n, len(keep)


def to_woff(tables, flavor=0x00010000):
    tags = sorted(tables)
    data = []
    for tag in tags:
        raw = tables[tag]
        comp = zlib.compress(raw, 9)
        data.append((tag, raw, comp if len(comp) < len(raw) else raw))
    off = 44 + 20 * len(tags)
    entries, body = b"", b""
    total = 12 + 16 * len(tags)
    for tag, raw, c in data:
        entries += struct.pack(">4sIIII", tag.encode("latin1"), off + len(body), len(c), len(raw), checksum(raw))
        body += c + b"\0" * (-len(c) % 4)
        total += len(raw) + (-len(raw) % 4)
    length = off + len(body)
    hdr = struct.pack(">4sIIHHIHHIIIII", b"wOFF", flavor, length, len(tags), 0, total, 1, 0, 0, 0, 0, 0, 0)
    return hdr + entries + body


def emit(path, header_comment, fn_name, faces):
    with open(path, "w") as f:
        f.write("""/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

""")
        f.write(header_comment + "\n// GENERATED by scripts/make_fonts.py - do not edit. Subsets of the fonts named above, stored as WOFF 1.0.\n")
        f.write('#include "Font/BundledFonts.hpp"\n\nnamespace font {\n\nnamespace {\n')
        for name, blob, _, _, _ in faces:
            f.write("constexpr uint8_t %s[%d] = {\n" % (name, len(blob)))
            for i in range(0, len(blob), 24):
                f.write("  " + ",".join("0x%02x" % b for b in blob[i:i + 24]) + ",\n")
            f.write("};\n")
        f.write("}  // namespace\n\nArrayView<const BundledFontInfo> %s() {\n  static const BundledFontInfo kFaces[] = {\n" % fn_name)
        for name, _, family, weight, italic in faces:
            f.write('      {"%s", %d, %s, ConstByteView(%s)},\n' % (family, weight, "true" if italic else "false", name))
        f.write("  };\n  return ArrayView<const BundledFontInfo>(kFaces);\n}\n\n}  // namespace font\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--liberation", default="/usr/share/fonts/liberation")
    ap.add_argument("--noto", default="/usr/share/fonts/noto")
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "src", "Font"))
    ap.add_argument("--only", choices=["scripture", "symbols", "arabic"],
                    help="make only src/Font/FontDataScripture.cpp, FontDataSymbols.cpp or FontDataArabic.cpp (needs no Noto fonts)")
    ap.add_argument("--dejavu", default="/usr/share/fonts/truetype/dejavu")
    a = ap.parse_args()
    lib_copy = "Digitized data copyright (c) 2010 Google Corporation. Copyright (c) 2012 Red Hat, Inc. Liberation is a trademark of Red Hat, Inc."
    noto_copy = "Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic). Noto is a trademark of Google LLC."
    ofl = "This Font Software is licensed under the SIL Open Font License, Version 1.1."
    url = "https://openfontlicense.org"
    styles = [("Regular", 400, False, "Regular"), ("Bold", 700, False, "Bold"), ("Italic", 400, True, "Italic"), ("BoldItalic", 700, True, "Bold Italic")]
    families = [("Sans", "TCOS Sans", "LiberationSans", BASIC + LATIN_EXT + GREEK_CYR + PUNCT, "Liberation Sans 2.1"),
                ("Serif", "TCOS Serif", "LiberationSerif", BASIC + LATIN_EXT + GREEK_CYR + PUNCT, "Liberation Serif 2.1"),
                ("Mono", "TCOS Mono", "LiberationMono", BASIC + LATIN_EXT + GREEK_CYR + PUNCT, "Liberation Mono 2.1")]
    total = 0
    copy = "Copyright (c) 2003 by Bitstream, Inc. All Rights Reserved. Copyright (c) 2006 by Tavmjong Bah. DejaVu changes are in public domain."
    free, dejavu_url = "Fonts are (c) Bitstream. DejaVu changes are in public domain.", "https://dejavu-fonts.github.io/License.html"
    if a.only in (None, "symbols"):
        tabs, n, nc = subset("%s/DejaVuSans.ttf" % a.dejavu, SYMBOLS, "TCOS Symbols", "Regular", copy, free, dejavu_url, want_kern=False)
        woff = to_woff(tabs)
        print("TCOS Symbols glyphs", n, "codepoints", nc, "woff bytes", len(woff))
        emit(os.path.join(a.out, "FontDataSymbols.cpp"), "// DejaVu Sans 2.37, Copyright (c) 2003 Bitstream, Inc. (see LICENSE-DejaVu.txt), renamed \"TCOS Symbols\" as its licence requires: dingbats.",
             "bundled_symbols_faces", [("kSymbolsRegular", woff, "TCOS Symbols", 400, False)])
        if a.only: return
    if a.only in (None, "arabic"):
        faces = []
        for fname, weight, sname in [("", 400, "Regular"), ("-Bold", 700, "Bold")]:
            tabs, n, nc = subset("%s/DejaVuSans%s.ttf" % (a.dejavu, fname), ARABIC, "TCOS Arabic", sname, copy, free, dejavu_url, want_kern=False, arabic=True)
            woff = to_woff(tabs)
            print("TCOS Arabic", sname, "glyphs", n, "codepoints", nc, "woff bytes", len(woff))
            faces.append(("kArabic%s" % sname, woff, "TCOS Arabic", weight, False))
        emit(os.path.join(a.out, "FontDataArabic.cpp"), "// DejaVu Sans 2.37, Copyright (c) 2003 Bitstream, Inc. (see LICENSE-DejaVu.txt), renamed \"TCOS Arabic\" as its licence requires: the Arabic script.\n"
             "// Yeh barree, heh goal, teh marbuta goal, heh with yeh above and the Urdu full stop are not in that font: scripts/make_fonts.py makes them.",
             "bundled_arabic_faces", faces)
        if a.only: return
    tabs, n, nc = subset("%s/LiberationSerif-Regular.ttf" % a.liberation, SCRIPTURE, "TCOS Scripture", "Regular", lib_copy, ofl, url, want_kern=False)
    woff = to_woff(tabs)
    print("TCOS Scripture glyphs", n, "codepoints", nc, "woff bytes", len(woff))
    emit(os.path.join(a.out, "FontDataScripture.cpp"), "// Liberation Serif 2.1 Regular, Copyright (c) 2010 Google Corporation and (c) 2012 Red Hat, Inc.,\n// SIL Open Font License 1.1 (see LICENSE-Liberation.txt): Hebrew and polytonic Greek.",
         "bundled_scripture_faces", [("kScriptureRegular", woff, "TCOS Scripture", 400, False)])
    if a.only: return
    for key, fam, src, ranges, srcname in families:
        faces = []
        for fname, weight, italic, sname in styles:
            tabs, n, nc = subset("%s/%s-%s.ttf" % (a.liberation, src, fname), ranges, fam, sname, lib_copy, ofl, url)
            woff = to_woff(tabs)
            total += len(woff)
            print(fam, sname, "glyphs", n, "codepoints", nc, "woff bytes", len(woff))
            faces.append(("k%s%s" % (key, fname), woff, fam, weight, italic))
        emit(os.path.join(a.out, "FontData%s.cpp" % key), "// %s (Regular, Bold, Italic, Bold Italic), Copyright (c) 2010 Google Corporation and (c) 2012 Red Hat, Inc.,\n// SIL Open Font License 1.1 (see LICENSE-Liberation.txt), renamed \"%s\" as the OFL reserved font name requires." % (srcname, fam),
             "bundled_%s_faces" % key.lower(), faces)
    faces = []
    for fname, weight, italic, sname in [("Regular", 400, False, "Regular")]:
        tabs, n, nc = subset("%s/NotoSans-%s.ttf" % (a.noto, fname), FALLBACK, "TCOS Fallback", sname, noto_copy, ofl, url, want_kern=False)
        woff = to_woff(tabs)
        total += len(woff)
        print("TCOS Fallback", sname, "glyphs", n, "codepoints", nc, "woff bytes", len(woff))
        faces.append(("kFallback%s" % fname, woff, "TCOS Fallback", weight, italic))
    emit(os.path.join(a.out, "FontDataFallback.cpp"), "// Noto Sans Regular 2.015, Copyright 2022 The Noto Project Authors, SIL Open Font License 1.1 (see LICENSE-Noto.txt).",
         "bundled_fallback_faces", faces)
    print("total woff bytes", total)


if __name__ == "__main__":
    main()

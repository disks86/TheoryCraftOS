#!/usr/bin/env python3
"""Writes tests/data/webfonts: small fonts made here from nothing (so under no one's licence) in every format the web font reader takes: TrueType, OpenType with CFF, CID-keyed
CFF and CFF2 outlines, and WOFF2 files of them with the table transforms. Needs libbrotlienc. All of them load in Chrome, which is how this writer was checked:
gen_web_font_test_data.py --page writes a page that shows them side by side."""
import ctypes
import pathlib
import struct
import sys

FOLDER = pathlib.Path(__file__).resolve().parent.parent / "tests/data/webfonts"
u16 = lambda v: struct.pack(">H", v & 0xFFFF)
u32 = lambda v: struct.pack(">I", v & 0xFFFFFFFF)
UPEM = 1000

# Characters, advances and contours; a point is (x, y, on the curve). Lines and quadratic curves.
SPACE, A, B, C_, D, E_ = " ", "A", "B", "C", "D", "E"
box = lambda l, b, r, t: [(l, b, 1), (l, t, 1), (r, t, 1), (r, b, 1)]
RING = [(500, 0, 1), (0, 0, 0), (0, 350, 1), (0, 700, 0), (500, 700, 1), (1000, 700, 0), (1000, 350, 1), (1000, 0, 0)]
GLYPHS = [
    (None, 600, [box(50, 0, 550, 700), list(reversed(box(100, 50, 500, 650)))]),
    (" ", 300, []),
    ("A", 700, [box(100, 0, 600, 700)]),
    ("B", 900, [box(30, 0, 80, 60), box(96, 13, 97, 700), [(200, 0, 1), (200, 640, 0), (264, 700, 1), (800, 699, 1), (800, 0, 1)]]),
    ("C", 1000, [RING]),
    ("D", 1200, [[(0, 0, 1), (3, 700, 1), (1100, 700, 1), (1100, -3, 1)]]),
    ("E", 1400, [box(-5000, -10, 5200, 5), box(100, 5, 1300, 5900)]),          # (far apart: the widest ways of writing a point)
]
CODE = bytes([0xB0, 0x00, 0x21])   # a glyph program: push a number, drop it
COMPOSITE = ("F", 700, [(2, 0, 0, None), (3, 100, -50, 0x2000)])   # A, and B at half its size


def table_directory(flavor, tables, base=0):
    """(tag, data) pairs to an sfnt."""
    tables = sorted(tables)
    n = len(tables)
    power = 1 << (n.bit_length() - 1)
    out = flavor + struct.pack(">4H", n, power * 16, n.bit_length() - 1, n * 16 - power * 16)
    at, body = 12 + 16 * n, b""
    for tag, data in tables:
        padded = data + b"\0" * (-len(data) % 4)
        total = sum(struct.unpack(">%dI" % (len(padded) // 4), padded)) & 0xFFFFFFFF
        out += tag + u32(total) + u32(at) + u32(len(data))
        at += len(padded)
        body += padded
    return out + body


def bounds(contours):
    points = [p for c in contours for p in c]
    return (min(p[0] for p in points), min(p[1] for p in points), max(p[0] for p in points), max(p[1] for p in points)) if points else (0, 0, 0, 0)


def simple_glyph(contours, code=b""):
    if not contours:
        return b""
    out = struct.pack(">h4h", len(contours), *bounds(contours))
    total = 0
    for c in contours:
        total += len(c)
        out += u16(total - 1)
    out += u16(len(code)) + code
    points = [p for c in contours for p in c]
    out += bytes(p[2] for p in points)   # (all deltas in two bytes)
    for axis in (0, 1):
        last = 0
        for p in points:
            out += u16(p[axis] - last)
            last = p[axis]
    return out + b"\0" * (-len(out) % 4)


def composite_glyph(parts, box_, code):
    out = struct.pack(">h4h", -1, *box_)
    for i, (glyph, dx, dy, scale) in enumerate(parts):
        out += u16(1 | 2 | (0x20 if i + 1 < len(parts) else 0x100) | (8 if scale else 0)) + u16(glyph) + u16(dx) + u16(dy) + (u16(scale) if scale else b"")
    out += u16(len(code)) + code
    return out + b"\0" * (-len(out) % 4)


COMPOSITE_BOX = (100, -50, 600, 700)


def common_tables(name, glyph_count, advances, lefts, metrics, cff=False, long_loca=True):
    head = struct.pack(">IIIIHHQQhhhhHHhhh", 0x00010000, 0x00010000, 0, 0x5F0F3CF5, 0x000B, UPEM, 0, 0, -5000, -60, 5200, 5900, 0, 8, 2, int(long_loca), 0)
    hhea = struct.pack(">IhhhHhhhhhhhhhhhH", 0x00010000, 800, -200, 100, 1400, -5000, 0, 5200, 1, 0, 0, 0, 0, 0, 0, 0, metrics)
    maxp = struct.pack(">IH", 0x00005000, glyph_count) if cff else struct.pack(">I14H", 0x00010000, glyph_count, 64, 8, 64, 8, 2, 0, 4, 4, 0, 0, 64, 4, 2)
    hmtx = b"".join((u16(advances[g]) if g < metrics else b"") + u16(lefts[g]) for g in range(glyph_count))
    segments = [(0x20, 0x20, 1), (0x41, 0x41 + glyph_count - 3, 2), (0xFFFF, 0xFFFF, 0)]
    n = len(segments)
    cmap4 = struct.pack(">7H", 4, 16 + 8 * n, 0, n * 2, 4, 1, 2) + b"".join(u16(s[1]) for s in segments) + u16(0) + b"".join(u16(s[0]) for s in segments) + \
        b"".join(u16(s[2] - s[0]) for s in segments) + b"\0\0" * n
    cmap = struct.pack(">HHHHI", 0, 1, 3, 1, 12) + cmap4
    os2 = struct.pack(">HhHHHhhhhhhhhhhh", 4, 700, 400, 5, 0, 650, 600, 0, 75, 650, 600, 0, 350, 50, 300, 0) + bytes(10) + struct.pack(">IIII", 1, 0, 0, 0) + b"TCOS" + \
        struct.pack(">HHHhhhHHIIhhHHH", 0x40, 0x20, 0x46, 800, -200, 100, 800, 200, 1, 0, 500, 700, 0, 0x20, 1)
    texts = {1: name, 2: "Regular", 3: name + " 1", 4: name, 5: "Version 1.0", 6: name.replace(" ", "")}
    if cff == 2:
        texts[256] = "Weight"
    records, strings = b"", b""
    for number, text in sorted(texts.items()):
        raw = text.encode("utf-16-be")
        records += struct.pack(">6H", 3, 1, 0x409, number, len(raw), len(strings))
        strings += raw
    names = struct.pack(">3H", 0, len(texts), 6 + len(records)) + records + strings
    post = struct.pack(">IIhhIIIII", 0x00030000, 0, -100, 50, 0, 0, 0, 0, 0)
    return [(b"head", head), (b"hhea", hhea), (b"maxp", maxp), (b"hmtx", hmtx), (b"cmap", cmap), (b"OS/2", os2), (b"name", names), (b"post", post)]


def truetype(long_loca=True):
    glyphs = [simple_glyph(contours, CODE if ch == "B" else b"") for ch, _, contours in GLYPHS] + [composite_glyph(COMPOSITE[2], COMPOSITE_BOX, CODE)]
    loca, glyf = b"", b""
    for g in glyphs + [b""]:
        loca += u32(len(glyf)) if long_loca else u16(len(glyf) // 2)
        glyf += g
    advances = [g[1] for g in GLYPHS] + [COMPOSITE[1]]
    lefts = [bounds(g[2])[0] for g in GLYPHS] + [COMPOSITE_BOX[0]]
    return common_tables("Web Shapes", len(glyphs), advances, lefts, len(glyphs) - 0, long_loca=long_loca) + [(b"glyf", glyf), (b"loca", loca)]


# --- CFF ---------------------------------------------------------------------------------------------------------------------------------------------------------

def number(v, dict_=False):
    if v != int(v):
        if dict_:
            text = ("%.7g" % v).replace("e-", "c").replace("-", "e").replace(".", "a").replace("0a", "a", 1)
            text += "f" if len(text) % 2 else "ff"
            return b"\x1e" + bytes.fromhex(text)
        return b"\xff" + struct.pack(">i", round(v * 65536))
    v = int(v)
    if -107 <= v <= 107:
        return bytes([v + 139])
    if 108 <= v <= 1131:
        return bytes([((v - 108) >> 8) + 247, (v - 108) & 0xFF])
    if -1131 <= v <= -108:
        return bytes([((-v - 108) >> 8) + 251, (-v - 108) & 0xFF])
    if -32768 <= v <= 32767:
        return b"\x1c" + struct.pack(">h", v)
    return b"\x1d" + struct.pack(">i", v)


OPS = {"hstem": b"\1", "vstem": b"\3", "vmoveto": b"\4", "rlineto": b"\5", "hlineto": b"\6", "vlineto": b"\7", "rrcurveto": b"\x08", "callsubr": b"\x0a", "return": b"\x0b", "endchar": b"\x0e",
       "vsindex": b"\x0f", "blend": b"\x10", "hstemhm": b"\x12", "hintmask": b"\x13", "rmoveto": b"\x15", "hmoveto": b"\x16", "vstemhm": b"\x17", "rcurveline": b"\x18", "rlinecurve": b"\x19",
       "vvcurveto": b"\x1a", "hhcurveto": b"\x1b", "callgsubr": b"\x1d", "vhcurveto": b"\x1e", "hvcurveto": b"\x1f", "flex": b"\x0c\x23", "hflex": b"\x0c\x22", "hflex1": b"\x0c\x24",
       "flex1": b"\x0c\x25", "mask": b"\xc0"}


def program(text):
    return b"".join(OPS[w] if w in OPS else number(float(w)) for w in text.split())


def index(items, wide=False):
    out = (u32 if wide else u16)(len(items))
    if not items:
        return out
    out += b"\2"
    at = 1
    for i in items:
        out += u16(at)
        at += len(i)
    return out + u16(at) + b"".join(items)


def dict_(entries):
    return b"".join(b"".join(number(v, True) if not isinstance(v, bytes) else v for v in values) + operator for values, operator in entries)


far = lambda v: b"\x1d" + struct.pack(">i", v)   # (an offset always in five bytes, so that its size is known before it is)

# The same shapes as programs. The local subroutine draws a ring of four curves, the global one a box 500 by 700.
LOCAL = "0 193 224 157 276 0 rrcurveto 276 0 224 -157 0 -193 rrcurveto 0 -193 -224 -157 -276 0 rrcurveto -276 -224 157 193 hvcurveto return"
GLOBAL = "700 500 -700 vlineto return"
GLYPH_PROGRAMS = {
    "notdef": ("50 0 rmoveto 700 500 -700 vlineto -50 50 rmoveto -400 600 400 hlineto", 600),
    "space": ("", 300),
    "A": ("0 700 hstemhm 100 500 hintmask mask 100 hmoveto -107 callgsubr", 700),
    "B": ("30 hmoveto 60 50 -60 vlineto 16 13 rmoveto 687 1 -687 vlineto 103 -13 rmoveto 0 640 0 33 31 27 33 0 rlinecurve 536 0 0 -700 rlineto", 900),
    "C": ("350 vmoveto -107 callsubr", 1000),
    "D": ("700 vmoveto 100 10 200 10 200 0 200 0 200 -10 200 -10 50 flex -700 vlineto -300 -200 -20 -100 -100 -200 -200 hflex", 1200),
    "E": ("100 5 rmoveto 5895 1200 -5895 vlineto", 1400),
}
NAMES = {"space": 1, "A": 34, "B": 35, "C": 36, "D": 37, "E": 38}   # standard strings


def cff_tables():
    programs = []
    for name, (text, width) in GLYPH_PROGRAMS.items():   # widths against nominalWidthX 600; that of 1000 is the default
        programs.append((b"" if width == 1000 else number(width - 600)) + program(text) + b"\x0e")
    programs.append(number(100) + program("300 0 65 66 endchar"))   # F: an accented letter, A with B on it 300 further right
    charset = b"\0" + b"".join(u16(s) for s in NAMES.values()) + u16(39)
    private = dict_([([1000], b"\x14"), ([600], b"\x15")])
    private += dict_([([far(len(private) + 6)], b"\x13")])
    local = index([program(LOCAL)])
    head = b"\1\0\4\2" + index([b"WebShapesCFF"])
    top_size = len(dict_([([far(0)], b"\x0f"), ([far(0)], b"\x11"), ([far(0), far(0)], b"\x12")]))
    start = len(head) + len(index([bytes(top_size)])) + len(index([])) + len(index([program(GLOBAL)]))
    at_strings = start + len(charset)
    at_private = at_strings + len(index(programs))
    top = dict_([([far(start)], b"\x0f"), ([far(at_strings)], b"\x11"), ([far(len(private)), far(at_private)], b"\x12")])
    return head + index([top]) + index([]) + index([program(GLOBAL)]) + charset + index(programs) + private + local


def cid_tables():
    """Two font dictionaries; the second (glyphs from C on) has its own subroutine, and a matrix that makes up for shapes twice as large."""
    texts = list(GLYPH_PROGRAMS.values())
    programs = [(b"" if width == 1000 else number(width - 600)) + program(text) + b"\x0e" for text, width in texts[:4]]
    double = lambda t: " ".join(w if w in OPS else str(2 * int(w)) for w in t.split())
    programs += [number(2000 - 600) + program("700 vmoveto -107 callsubr endchar")]
    charset = b"\2" + u16(10) + u16(len(programs) - 2)   # CIDs 10, 11, ...
    select = b"\3" + u16(2) + u16(0) + b"\0" + u16(4) + b"\1" + u16(len(programs))
    strings = index([b"Adobe", b"Identity"])
    ros = dict_([([391, 392, 0], b"\x0c\x1e")])
    privates = []
    for subr in (None, double(LOCAL)):
        p = dict_([([1000], b"\x14"), ([600], b"\x15")])
        if subr:
            p += dict_([([far(len(p) + 6)], b"\x13")])
        privates.append((p, index([program(subr)]) if subr else b""))
    head = b"\1\0\4\2" + index([b"WebShapesCID"])
    top_size = len(ros) + 4 * 6 + 2   # (two of the four operators have two bytes)
    at = len(head) + len(index([bytes(top_size)])) + len(strings) + len(index([program(GLOBAL)]))
    offsets = {}
    body = b""
    for key, data in (("charset", charset), ("select", select), ("strings", index(programs))):
        offsets[key] = at + len(body)
        body += data
    dicts = []
    for i, (p, subrs) in enumerate(privates):
        where = at + len(body)
        body += p + subrs
        dicts.append(dict_(([([0.0005, 0, 0, 0.0005, 0, 0], b"\x0c\x07")] if i else []) + [([far(len(p)), far(where)], b"\x12")]))
    offsets["dicts"] = at + len(body)
    body += index(dicts)
    top = ros + dict_([([far(offsets["charset"])], b"\x0f"), ([far(offsets["strings"])], b"\x11"), ([far(offsets["dicts"])], b"\x0c\x24"), ([far(offsets["select"])], b"\x0c\x25")])
    assert len(top) == top_size
    return head + index([top]) + strings + index([program(GLOBAL)]) + body


def cff2_tables():
    """Variable in weight: A grows 100 wider. At the default instance it is the A of the others."""
    texts = [t for t, _ in GLYPH_PROGRAMS.values()]
    texts[2] = "100 hmoveto 700 500 100 1 blend -700 vlineto"
    texts.append("0 vsindex 100 0 1 blend hmoveto -107 callgsubr")
    programs = [program(t) for t in texts]
    regions = u16(1) + u16(1) + struct.pack(">3h", 0, 0x4000, 0x4000)
    data = u16(0) + u16(0) + u16(1) + u16(0)
    store = u16(1) + u32(12) + u16(1) + u32(12 + len(regions)) + regions + data
    store = u16(len(store)) + store
    local = index([program(LOCAL.replace(" return", ""))], True)
    private = dict_([([far(6)], b"\x13")])
    top_size = 6 + 7 + 6
    glob = index([program(GLOBAL.replace(" return", ""))], True)
    at = 5 + top_size + len(glob)
    at_store, at_strings = at, at + len(store)
    at_private = at_strings + len(index(programs, True))
    at_dicts = at_private + len(private) + len(local)
    dicts = index([dict_([([far(len(private)), far(at_private)], b"\x12")])], True)
    top = dict_([([far(at_strings)], b"\x11"), ([far(at_dicts)], b"\x0c\x24"), ([far(at_store)], b"\x18")])
    assert len(top) == top_size
    return b"\2\0\5" + u16(len(top)) + top + glob + store + index(programs, True) + private + local + dicts


def opentype(kind):
    count = 8
    advances = [w for _, w in GLYPH_PROGRAMS.values()] + [700]
    lefts = [50, 0, 100, 30, 0, 0, 100, 100]
    if kind == "cid":
        count, advances, lefts = 5, advances[:5], lefts[:5]
    if kind == "cff":
        return common_tables("Web Shapes CFF", count, advances, lefts, count, cff=1) + [(b"CFF ", cff_tables())]
    if kind == "cid":
        return common_tables("Web Shapes CID", count, advances, lefts, count, cff=1) + [(b"CFF ", cid_tables())]
    fvar = struct.pack(">HHHHHHHH", 1, 0, 16, 2, 1, 20, 0, 4 + 4) + b"wght" + struct.pack(">iiiHH", 400 << 16, 400 << 16, 900 << 16, 0, 256)
    region = u16(1) + u16(1) + struct.pack(">3h", 0, 0x4000, 0x4000)
    store = u16(1) + u32(12) + u16(1) + u32(12 + len(region)) + region + u16(1) + u16(0) + u16(1) + u16(0) + b"\0"
    hvar = struct.pack(">HHIIII", 1, 0, 20, 20 + len(store) + (-len(store) % 4), 0, 0) + store + b"\0" * (-len(store) % 4) + u16(0) + u16(count) + b"\0" * count
    return common_tables("Web Shapes CFF2", count, advances, lefts, count, cff=2) + [(b"CFF2", cff2_tables()), (b"fvar", fvar), (b"HVAR", hvar)]


# --- WOFF2 -------------------------------------------------------------------------------------------------------------------------------------------------------

KNOWN = ("cmap head hhea hmtx maxp name OS/2 post cvt. fpgm glyf loca prep CFF. VORG EBDT EBLC gasp hdmx kern LTSH PCLT VDMX vhea vmtx BASE GDEF GPOS GSUB EBSC JSTF MATH CBDT CBLC COLR CPAL SVG. "
         "sbix acnt avar bdat bloc bsln cvar fdsc feat fmtx fvar gvar hsty just lcar mort morx opbd prop trak Zapf Silf Glat Gloc Feat Sill").replace(".", " ")
KNOWN = [KNOWN[i:i + 4].encode() for i in range(0, len(KNOWN), 5)]


def base128(v):
    out = [v & 0x7F]
    while v > 0x7F:
        v >>= 7
        out.insert(0, 0x80 | v & 0x7F)
    return bytes(out)


def short255(v):
    if v < 253:
        return bytes([v])
    if v < 253 + 256:
        return bytes([255, v - 253])
    if v < 506 + 256:
        return bytes([254, v - 506])
    return b"\xfd" + u16(v)


def triplet(dx, dy, on):
    """The flag and the bytes of a point, as short as it goes."""
    ax, ay = abs(dx), abs(dy)
    sx, sy = int(dx >= 0), int(dy >= 0)
    top = 0 if on else 128
    both = sx + 2 * sy
    if dx == 0 and ay < 1280:
        return top + ((ay & 0xF00) >> 7) + sy, bytes([ay & 0xFF])
    if dy == 0 and ax < 1280:
        return top + 10 + ((ax & 0xF00) >> 7) + sx, bytes([ax & 0xFF])
    if 0 < ax < 65 and 0 < ay < 65:
        return top + 20 + ((ax - 1) & 0x30) + (((ay - 1) & 0x30) >> 2) + both, bytes([((ax - 1) & 0xF) << 4 | (ay - 1) & 0xF])
    if 0 < ax < 769 and 0 < ay < 769:
        return top + 84 + 12 * (((ax - 1) & 0x300) >> 8) + (((ay - 1) & 0x300) >> 6) + both, bytes([(ax - 1) & 0xFF, (ay - 1) & 0xFF])
    if ax < 4096 and ay < 4096:
        return top + 120 + both, bytes([ax >> 4, (ax & 0xF) << 4 | ay >> 8, ay & 0xFF])
    return top + 124 + both, u16(ax) + u16(ay)


def transformed_glyf(long_loca, overlap, all_boxes):
    contours, counts, flags, glyphs, composites, boxes, code = (b"",) * 7
    total = len(GLYPHS) + 1
    box_bits, overlap_bits = bytearray((total + 31) // 32 * 4), bytearray((total + 7) // 8)
    for g, (ch, _, shape) in enumerate(GLYPHS):
        contours += u16(len(shape))
        if not shape:
            continue
        x = y = 0
        for c in shape:
            counts += short255(len(c))
            for p in c:
                flag, data = triplet(p[0] - x, p[1] - y, p[2])
                x, y = p[0], p[1]
                flags += bytes([flag])
                glyphs += data
        own = CODE if ch == "B" else b""
        glyphs += short255(len(own))
        code += own
        if all_boxes:
            box_bits[g >> 3] |= 0x80 >> (g & 7)
            boxes += struct.pack(">4h", *bounds(shape))
        if overlap and ch == "B":
            overlap_bits[g >> 3] |= 0x80 >> (g & 7)
    g = total - 1
    contours += u16(-1)
    record = composite_glyph(COMPOSITE[2], COMPOSITE_BOX, b"")[10:]
    size = sum(8 + (2 if part[3] else 0) for part in COMPOSITE[2])
    composites += record[:size]
    glyphs += short255(len(CODE))
    code += CODE
    box_bits[g >> 3] |= 0x80 >> (g & 7)
    boxes += struct.pack(">4h", *COMPOSITE_BOX)
    streams = [contours, counts, flags, glyphs, composites, bytes(box_bits) + boxes, code]
    return struct.pack(">4H", 0, int(overlap), total, int(long_loca)) + b"".join(u32(len(s)) for s in streams) + b"".join(streams) + (bytes(overlap_bits) if overlap else b"")


def woff2(fonts, flavor, transform=True, hmtx=0, long_loca=True, overlap=False, all_boxes=False):
    """`fonts`: lists of (tag, data). More than one: a collection, whose equal tables are there once."""
    encoder = ctypes.CDLL("libbrotlienc.so.1")
    tables, members = [], []
    for font in fonts:
        own = []
        for tag, data in sorted(font, key=lambda t: b"glyf " if t[0] == b"loca" else t[0]):   # (loca comes right after glyf)
            if (tag, data) not in tables:
                tables.append((tag, data))
            own.append((tag, data))
        members.append(own)
    directory, stream = b"", b""
    for tag, data in tables:
        stored, version = data, 0
        if tag in (b"glyf", b"loca"):
            version = 0 if transform else 3
            if transform:
                stored = transformed_glyf(long_loca, overlap, all_boxes) if tag == b"glyf" else b""
        elif tag == b"hmtx" and hmtx:
            version = 1
            metrics = struct.unpack(">%dH" % (len(data) // 2), data)
            stored = bytes([hmtx]) + b"".join(u16(v) for v in metrics[0::2]) + (b"" if hmtx & 1 else b"".join(u16(v) for v in metrics[1::2]))
        code = KNOWN.index(tag) if tag in KNOWN else 63
        directory += bytes([version << 6 | code]) + (tag if code == 63 else b"") + base128(len(data))
        if (tag in (b"glyf", b"loca") and version == 0) or (tag == b"hmtx" and version):
            directory += base128(len(stored))
        stream += stored
    if len(fonts) > 1:
        directory += u32(0x00010000) + short255(len(fonts))
        for own in members:
            directory += short255(len(own)) + flavor + b"".join(short255(tables.index(t)) for t in own)
    room = ctypes.c_size_t(len(stream) + 1000)
    packed = ctypes.create_string_buffer(room.value)
    assert encoder.BrotliEncoderCompress(11, 22, 2, ctypes.c_size_t(len(stream)), stream, ctypes.byref(room), packed)
    packed = packed.raw[:room.value]
    size = 48 + len(directory) + len(packed)
    padding = -size % 4
    size += padding
    original = 12 + sum(16 + len(d) + -len(d) % 4 for _, d in tables)
    return b"wOF2" + (b"ttcf" if len(fonts) > 1 else flavor) + u32(size) + u16(len(tables)) + u16(0) + u32(original) + u32(len(packed)) + u16(1) + u16(0) + bytes(20) + directory + packed + bytes(padding)


def main():
    true_type, plain = b"\0\1\0\0", truetype()
    short = truetype(False)
    second = [(t, d) if t != b"cmap" else (t, d.replace(struct.pack(">HH", 0x20, 0x41), struct.pack(">HH", 0x20, 0x40), 1).replace(u16(2 - 0x41), u16(2 - 0x40))) for t, d in plain]
    files = {
        "shapes.ttf": table_directory(true_type, plain),
        "shapes.otf": table_directory(b"OTTO", opentype("cff")),
        "shapes-cid.otf": table_directory(b"OTTO", opentype("cid")),
        "shapes-cff2.otf": table_directory(b"OTTO", opentype("cff2")),
        "shapes.woff2": woff2([plain], true_type, hmtx=3),
        "shapes-boxes.woff2": woff2([short], true_type, long_loca=False, overlap=True, all_boxes=True),
        "shapes-plain.woff2": woff2([plain], true_type, transform=False),
        "shapes-cff.woff2": woff2([opentype("cff")], b"OTTO"),
        "shapes-collection.woff2": woff2([plain, second], true_type, hmtx=1),
    }
    FOLDER.mkdir(exist_ok=True)
    for name, data in files.items():
        (FOLDER / name).write_bytes(data)
    if "--page" in sys.argv:
        css = "".join("@font-face { font-family: 'f%d'; src: url(%s); }\n" % (i, name) for i, name in enumerate(files))
        rows = "".join("<p>%s <span style=\"font: 40px 'f%d', monospace\">ABCD F</span></p>\n" % (name, i) for i, name in enumerate(files))
        print("<!DOCTYPE html><style>%s p { margin: 4px; font: 12px sans-serif }</style>\n%s" % (css, rows))


main()

#!/usr/bin/env python3
# Writes Vc4DisplayRegisters.hpp and Vc4DisplayTables.hpp from the companion tables of docs/Hardware/Broadcom/Vc4Display.md:
#   Vc4Display.Registers.md  every register offset, field, bit and named value, and the HDMI register placement per variant
#   Vc4Display.Tables.md     the format table, the filter kernels, the colour matrices and the HDMI PHY lane settings
#   Vc4Display.Rp1.md        section 9: the D-PHY timing table and the RP1 VEC mode and rate tables
# Run from anywhere:   python3 -I src/Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/generate_registers.py
# Do not edit the generated headers: change the document and generate again.
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'Broadcom')

LICENSE = '''/*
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
 */'''


def fail(message):
    sys.stderr.write('generate_registers.py: %s\n' % message)
    sys.exit(1)


def read(name):
    with open(os.path.join(DOCS, name)) as handle:
        return handle.read()


def pascal(name):
    return ''.join(part[:1].upper() + part[1:].lower() for part in name.split('_') if part)


def snake(name):
    return name.lower()


# --------------------------------------------------------------------------------------------------------------------------------------------------------
# Registers.md
# --------------------------------------------------------------------------------------------------------------------------------------------------------
ROW = re.compile(r'^\| (Reg/const|Field|Bit|Value|Value expr|Expr|Shift) \| \*?\*?`([A-Za-z0-9_]+)(\(x\))?`\*?\*? \| `(.*?)`( \(.*\))? \|$')
BITS = re.compile(r'^\[(\d+)(?::(\d+))?\]$')
NUMBER = re.compile(r'^(0x[0-9a-fA-F]+|\d+)$')


class Symbol:
    def __init__(self, kind, name, cname, text, section):
        self.kind, self.name, self.cname, self.text, self.section = kind, name, cname, text, section


def parse_registers(text):
    symbols = []         # in document order
    by_name = {}
    section = None
    placement = None
    placement_rows = []
    for line in text.splitlines():
        if line.startswith('## '):
            section = line[3:].strip()
            placement = section.startswith('HDMI register placement')
            continue
        if placement:
            m = re.match(r'^\| `(HDMI_[A-Z0-9_]+)` \|(.*)\|$', line)
            if m:
                cells = [c.strip() for c in m.group(2).split('|')]
                if len(cells) != 5:
                    fail('placement row %s has %d cells' % (m.group(1), len(cells)))
                placement_rows.append((m.group(1), cells))
            continue
        m = ROW.match(line)
        if not m:
            if line.startswith('| ') and not line.startswith('| Kind') and not line.startswith('|---'):
                if section and not section.startswith('HDMI register placement'):
                    fail('unparsed row: %s' % line)
            continue
        kind, name, param, value, note = m.groups()
        value = value.replace('\\|', '|')
        if kind in ('Value expr', 'Expr') and param:
            kind = 'Function'
        key = name + '()' if kind == 'Function' else name
        if key in by_name:
            old = by_name[key]
            if old.text == value and old.kind == kind:
                continue   # the same row repeated under another register: one definition is enough
            if name == 'SCALER6_VERSION' and kind == 'Field':
                name_c = 'kScaler6VersionField'   # the register and its only field share a name in the document
                sym = Symbol(kind, name + '_FIELD', name_c, value, section)
                symbols.append(sym)
                by_name[sym.name] = sym
                continue
            fail('%s is defined twice with different values (%s, %s)' % (name, old.text, value))
        cname = snake(name) if kind == 'Function' else 'k' + pascal(name)
        sym = Symbol(kind, name, cname, value, section)
        symbols.append(sym)
        by_name[key] = sym
    if not placement_rows:
        fail('no HDMI placement table')
    return symbols, by_name, placement_rows


IDENT = re.compile(r'\b([A-Z][A-Z0-9_]*[A-Z0-9])\b')


def translate(expr, by_name, param):
    """A C expression of the document (BIT(), VC4_MASK(), names, (x)) as C++. None if it names something the tables do not define."""
    expr = expr.replace('BIT(', 'bit(').replace('VC4_MASK(', 'mask(')
    missing = []

    def name(match):
        word = match.group(1)
        if word in ('ULL', 'U', 'UL'):
            return word
        sym = by_name.get(word)
        if sym is None or sym.kind == 'Function' or sym.kind == 'Skipped':
            missing.append(word)
            return word
        if sym.kind == 'Field':
            missing.append(word)   # a field used as a number: not in these tables
            return word
        return sym.cname

    out = IDENT.sub(name, expr)
    if missing:
        return None, missing
    return out, []


def number_of(sym):
    text = sym.text
    if sym.name == 'SCALER_DISPSLAVE1':
        return '0x000000c8'   # the Linux headers' 0x0c9 is a typo; Vc4Display.md section 5 and section 16 give 0x0c8
    if not NUMBER.match(text):
        fail('%s: %s is not a number' % (sym.name, text))
    return text


def emit_registers(symbols, by_name, placement_rows):
    out = [LICENSE, '',
           '// Every register offset, field, bit and named value of the Broadcom VC4/VC5/VC6 display blocks (HVS, pixel valves, display-list words, HDMI and its',
           '// PHY, DSI, DPI, VEC, TXP/MOP/MOPLET) and the placement of each HDMI register on the five HDMI variants: docs/Hardware/Broadcom/Vc4Display.Registers.md,',
           '// generated by generate_registers.py beside this file so that the two cannot drift. Do not edit: change the document and generate again.',
           '//',
           '// Names are the document\'s in PascalCase with a k (SCALER_DISPCTRL_ENABLE -> kScalerDispctrlEnable). A "Field" is a driver::RegisterField {shift, bits};',
           '// a "Bit" is the mask of its bit; a parameterised expression of the document (SCALER_DISPSTAT_EUFLOW(x)) is a constexpr function of the same name in',
           '// lower case. SCALER_DISPSLAVE1 is 0x0c8 (the Linux headers\' 0x0c9 is a typo, Vc4Display.md section 5).',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::vc4_display::reg {', '',
           'using Field = driver::RegisterField;',
           'constexpr uint32_t bit(uint32_t n) { return uint32_t{1} << n; }',
           '// The mask of bits high..low (VC4_MASK of the document).',
           'constexpr uint32_t mask(uint32_t high, uint32_t low) { return ((high >= 31 ? ~uint32_t{0} : ((uint32_t{1} << (high + 1)) - 1))) & ~((uint32_t{1} << low) - 1); }',
           '']
    skipped = []
    defined = set()
    # Plain values first, then the expressions and functions (which may name a register defined further down the document).
    late = []
    main_out = out
    last_section = {}
    for sym in symbols:
        out = late if sym.kind in ('Value expr', 'Expr', 'Function') else main_out
        if last_section.get(id(out)) != sym.section:
            last_section[id(out)] = sym.section
            out.append('')
            out.append('// --- ' + sym.section)
        if sym.kind == 'Reg/const' or sym.kind == 'Value' or sym.kind == 'Shift':
            value = number_of(sym)
            ctype = 'uint64_t' if int(value, 0) > 0xffffffff else 'uint32_t'
            out.append('inline constexpr %s %s = %s;' % (ctype, sym.cname, value))
        elif sym.kind == 'Field':
            m = BITS.match(sym.text)
            if not m:
                fail('%s: bad bit range %s' % (sym.name, sym.text))
            high = int(m.group(1))
            low = int(m.group(2)) if m.group(2) is not None else high
            out.append('inline constexpr Field %s{%d, %d};' % (sym.cname, low, high - low + 1))
        elif sym.kind == 'Bit':
            m = BITS.match(sym.text)
            if not m or m.group(2) is not None:
                fail('%s: a bit with a range %s' % (sym.name, sym.text))
            out.append('inline constexpr uint32_t %s = uint32_t{1} << %s;' % (sym.cname, m.group(1)))
        elif sym.kind in ('Value expr', 'Expr'):
            expr, missing = translate(sym.text, by_name, False)
            if expr is None:
                skipped.append((sym.name, missing))
                sym.kind = 'Skipped'
                continue
            ctype = 'uint64_t' if 'ULL' in expr else 'uint32_t'
            out.append('inline constexpr %s %s = %s;' % (ctype, sym.cname, expr))
        elif sym.kind == 'Function':
            if sym.text.startswith('C0:'):
                parts = re.match(r'^C0: (.*); D0: (.*)$', sym.text)
                if not parts:
                    fail('%s: bad stepping expression' % sym.name)
                c0, missing0 = translate(parts.group(1), by_name, True)
                d0, missing1 = translate(parts.group(2), by_name, True)
                if c0 is None or d0 is None:
                    skipped.append((sym.name, missing0 + missing1))
                    sym.kind = 'Skipped'
                    continue
                out.append('constexpr uint32_t %s(bool d0, uint32_t x) { return d0 ? (%s) : (%s); }' % (sym.cname, d0, c0))
            else:
                expr, missing = translate(sym.text, by_name, True)
                if expr is None:
                    skipped.append((sym.name, missing))
                    sym.kind = 'Skipped'
                    continue
                out.append('constexpr uint32_t %s(uint32_t x) { return %s; }' % (sym.cname, expr))
        if sym.cname in defined:
            fail('%s: the C++ name %s is taken twice' % (sym.name, sym.cname))
        defined.add(sym.cname)
    out = main_out
    out.append('')
    out.append('// ===== Expressions and per-channel offsets')
    out += late
    if skipped:
        out.append('')
        out.append('// Expressions of the document that name something the tables do not define; the unit writes them out from the main document instead:')
        for name, missing in skipped:
            out.append('//   %s (uses %s)' % (name, ', '.join(sorted(set(missing)))))

    # HDMI placement
    blocks = ['None', 'Hdmi', 'Hd', 'Cec', 'Csc', 'Dvp', 'Phy', 'Ram', 'Rm']
    out += ['', '// --- HDMI register placement per variant (Vc4Display.Registers.md, "HDMI register placement per variant")',
            '// The block (register range of the device tree) and the byte offset inside it, for BCM2835, BCM2711 HDMI0/1 and BCM2712 HDMI0/1.',
            'enum class HdmiBlock : uint8_t { %s };' % ', '.join(blocks),
            'inline constexpr uint32_t kHdmiBlockCount = %d;' % len(blocks),
            'enum class HdmiVariant : uint8_t { Bcm2835, Bcm2711Hdmi0, Bcm2711Hdmi1, Bcm2712Hdmi0, Bcm2712Hdmi1 };',
            'inline constexpr uint32_t kHdmiVariantCount = 5;',
            'enum class HdmiRegister : uint16_t {']
    names = []
    for name, cells in placement_rows:
        names.append(pascal(name[5:]))
    for n in names:
        out.append('  %s,' % n)
    out += ['};', 'inline constexpr uint32_t kHdmiRegisterCount = %d;' % len(names),
            'struct HdmiPlace {', '  HdmiBlock block;', '  uint16_t offset;', '};',
            'inline constexpr HdmiPlace kHdmiPlacement[kHdmiVariantCount][kHdmiRegisterCount] = {']
    block_names = {'hdmi': 'Hdmi', 'hd': 'Hd', 'cec': 'Cec', 'csc': 'Csc', 'dvp': 'Dvp', 'phy': 'Phy', 'ram': 'Ram', 'rm': 'Rm'}
    for variant in range(5):
        out.append('    {')
        for name, cells in placement_rows:
            cell = cells[variant]
            if not cell:
                out.append('        {HdmiBlock::None, 0},   // %s' % name)
                continue
            m = re.match(r'^([a-z]+)\+(0x[0-9a-f]+)$', cell)
            if not m or m.group(1) not in block_names:
                fail('placement cell %s of %s' % (cell, name))
            out.append('        {HdmiBlock::%s, %s},   // %s' % (block_names[m.group(1)], m.group(2), name))
        out.append('    },')
    out += ['};', '', '}  // namespace hardware::vc4_display::reg', '']
    return out


# --------------------------------------------------------------------------------------------------------------------------------------------------------
# Tables.md and Rp1.md
# --------------------------------------------------------------------------------------------------------------------------------------------------------
# The HVS pixel-format codes (HVS_PIXEL_FORMAT_*) that the format table names. Vc4Display.Tables.md calls them "enum in the register tables", but
# Vc4Display.Registers.md does not list them: a fact the document leaves open, taken from the enum hvs_pixel_format of Linux vc4_regs.h and recorded as a
# gap in docs/Hardware/Status/Broadcom/Vc4Display.md. Codes 24..31 are in Vc4Display.Downstream.md section 1.
HVS_FORMATS = [('RGB332', 0), ('RGBA4444', 1), ('RGB555', 2), ('RGBA5551', 3), ('RGB565', 4), ('RGB888', 5), ('RGBA6666', 6), ('RGBA8888', 7),
               ('YCBCR_YUV420_3PLANE', 8), ('YCBCR_YUV420_2PLANE', 9), ('YCBCR_YUV422_3PLANE', 10), ('YCBCR_YUV422_2PLANE', 11), ('H264', 12),
               ('PALETTE', 13), ('YUV444_RGB', 14), ('AYUV444_RGB', 15), ('RGBA1010102', 16), ('YCBCR_10BIT', 17)]


def table_rows(text, heading):
    """The rows of the first table under a heading that starts with `heading`, as lists of cells (header row excluded)."""
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if line.startswith('#') and line.lstrip('#').strip().startswith(heading):
            rows = []
            started = False
            for row in lines[i + 1:]:
                if row.startswith('|'):
                    started = True
                    cells = [c.strip() for c in row.strip().strip('|').split('|')]
                    rows.append(cells)
                elif started:
                    break
                elif row.startswith('#'):
                    break
            if len(rows) < 3:
                fail('table under "%s" is empty' % heading)
            return rows[2:]
    fail('no heading "%s"' % heading)


def hexint(cell):
    return int(cell, 16) if cell.lower().startswith('0x') else int(cell)


def emit_tables(tables, rp1, downstream_doc, by_name):
    hvs_codes_downstream = []
    out = [LICENSE, '',
           '// The constant tables of the Broadcom VC4/VC5/VC6 display: docs/Hardware/Broadcom/Vc4Display.Tables.md and section 9 of Vc4Display.Rp1.md, generated by',
           '// generate_registers.py beside this file. Do not edit: change the document and generate again.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRegisters.hpp"', '',
           'namespace hardware::vc4_display::table {', '']

    # HVS pixel formats
    out.append('// HVS pixel-format codes (CTL0 PIXEL_FORMAT). Not listed in Vc4Display.Registers.md (a gap of the document, see the status file); 24..31 are the')
    out.append('// GEN6 16-bit-container YUV 4:2:0 formats of Vc4Display.Downstream.md section 1.')
    out.append('enum class HvsFormat : uint8_t {')
    for name, code in HVS_FORMATS:
        out.append('  %s = %d,' % (pascal(name), code))
    # Codes 24..31 and the DRM formats that use them: the table of Vc4Display.Downstream.md section 1.
    downstream_rows = table_rows(downstream_doc, 'Pixel formats 24..31')
    if len(downstream_rows) != 8:
        fail('Downstream.md lists %d GEN6 16-bit YUV formats' % len(downstream_rows))
    gen6_formats = []   # (DRM name, HVS format name, planes)
    for r in downstream_rows:
        code, name, planes, users = int(r[0]), r[1], int(r[3]), r[4]
        out.append('  %s = %d,' % (pascal(name), code))
        hvs_codes_downstream.append((name, code))
        for drm in re.findall(r'\b([PS]0\d\d)\b', users):
            gen6_formats.append((drm, name, planes))
    out.append('};')

    # Framebuffer formats
    rows = table_rows(tables, 'Framebuffer format to HVS format')
    formats = [r[0] for r in rows]
    out += ['', '// Framebuffer formats the HVS scans out (the DRM fourcc names of Vc4Display.Tables.md).', 'enum class Format : uint8_t {']
    for f in formats:
        out.append('  %s,' % pascal(f))
    out.append('  // GEN6 only: YUV 4:2:0 in 16-bit containers (Vc4Display.Downstream.md section 1).')
    for drm, _, _ in gen6_formats:
        out.append('  %s,' % pascal(drm))
    out += ['};', 'inline constexpr uint32_t kFormatCount = %d;' % (len(formats) + len(gen6_formats)), '',
            'struct FormatEntry {', '  Format format;', '  HvsFormat hvs;',
            '  int8_t order_gen4;   // CTL0 ORDER on GEN4, -1: the GEN4 HVS cannot fetch the format', '  uint8_t order_gen5;  // CTL0 ORDER (GEN5) / ORDERRGBA (GEN6)',
            '  bool gen6_only;      // only the GEN6 HVS fetches it', '};',
            'inline constexpr FormatEntry kFormats[kFormatCount] = {']
    hvs_codes = dict(HVS_FORMATS)
    for r in rows:
        name, hvs, o4, o5, only = r[0], r[1], r[2], r[3], r[4] if len(r) > 4 else ''
        if hvs not in hvs_codes:
            fail('format %s: unknown HVS format %s' % (name, hvs))
        def order(o):
            sym = by_name.get('HVS_PIXEL_ORDER_' + o)
            if sym is None:
                fail('format %s: unknown order %s' % (name, o))
            return int(sym.text, 0)
        g4 = -1 if not o4 else order(o4)
        if (only == 'yes') != (g4 < 0):
            fail('format %s: GEN5+ only column disagrees with the GEN4 order' % name)
        out.append('    {Format::%s, HvsFormat::%s, %d, %d, false},' % (pascal(name), pascal(hvs), g4, order(o5)))
    # The GEN6 16-bit formats: pixel order XYCBCR (Downstream.md section 1).
    for drm, hvs, _ in gen6_formats:
        out.append('    {Format::%s, HvsFormat::%s, -1, %d, true},' % (pascal(drm), pascal(hvs), order('XYCBCR')))
    out.append('};')

    # Default kernel
    rows = table_rows(tables, 'Default scaling filter kernel')
    words = [hexint(r[1]) for r in rows]
    if len(words) != 11:
        fail('the default kernel has %d words' % len(words))
    out += ['', '// The default PPF filter kernel (mainline, 11 words uploaded into display-list memory).',
            'inline constexpr uint32_t kKernelWords = 11;',
            'inline constexpr uint32_t kDefaultKernel[kKernelWords] = {%s};' % ', '.join('0x%08x' % w for w in words)]
    taps = re.search(r'Taps t0\.\.t15: ([-0-9, ]+)', tables)
    if not taps:
        fail('no taps line')
    tap_values = [int(t) for t in taps.group(1).split(',')]
    out.append('// The 16 half-kernel taps the default kernel packs (t15 is the centre tap).')
    out.append('inline constexpr int16_t kDefaultKernelTaps[16] = {%s};' % ', '.join(str(t) for t in tap_values))
    rows = table_rows(tables, 'Raspberry Pi kernel PPF filter kernels')
    mitchell = [hexint(r[1]) for r in rows]
    # The nearest-neighbour table is the second table of that section.
    section = tables.split('## Raspberry Pi kernel PPF filter kernels')[1].split('## ')[0]
    second = section.split('Nearest neighbour')[1]
    nearest = [int(m, 16) for m in re.findall(r'^\| \d+ \| (0x[0-9a-f]+) \|$', second, re.M)]
    if len(mitchell) != 11 or len(nearest) != 11:
        fail('downstream kernels have %d and %d words' % (len(mitchell), len(nearest)))
    out.append('// The Raspberry Pi kernel\'s Mitchell-Netravali kernel at the 8 key phases, and its nearest-neighbour kernel (Vc4Display.Downstream.md section 4).')
    out.append('inline constexpr uint32_t kMitchellKernel[kKernelWords] = {%s};' % ', '.join('0x%08x' % w for w in mitchell))
    out.append('inline constexpr uint32_t kNearestKernel[kKernelWords] = {%s};' % ', '.join('0x%08x' % w for w in nearest))

    # CFC1
    rows = table_rows(tables, 'BCM2712 C0 HVS CFC1 matrix coefficients')
    if len(rows) != 18:
        fail('CFC1 has %d rows' % len(rows))
    out += ['', '// BCM2712 C0 CFC1 plane matrices: [i][row][column], i = encoding + 3 * range; columns 0..3 S2.22 multipliers, column 4 an S9.15 offset.',
            'inline constexpr uint32_t kCfc1Matrices[6][3][5] = {']
    for i in range(6):
        out.append('    {')
        for row in range(3):
            r = rows[i * 3 + row]
            if int(r[0]) != i or int(r[3]) != row:
                fail('CFC1 row order')
            out.append('        {%s},' % ', '.join('0x%08x' % hexint(c) for c in r[4:9]))
        out.append('    },')
    out.append('};')

    # HDMI CSC
    out += ['', '// BCM2711/BCM2712 HDMI CSC matrices: [range][row][c0, c1, c2, offset], range 0 full, 1 limited (S2.13 multipliers, S9.6 offsets).']
    for heading, cname in [('full_rgb_to_rgb', 'kHdmiCscRgbToRgb'), ('full_rgb_to_yuv_bt601', 'kHdmiCscRgbToYuvBt601'),
                           ('full_rgb_to_yuv_bt709', 'kHdmiCscRgbToYuvBt709')]:
        rows = table_rows(tables, heading)
        out.append('inline constexpr uint16_t %s[2][3][4] = {' % cname)
        for variant in ('full', 'limited'):
            vr = [r for r in rows if r[0] == variant]
            out.append('    {%s},' % ', '.join('{%s}' % ', '.join('0x%04x' % hexint(c) for c in r[2:6]) for r in vr))
        out.append('};')
    section = tables.split('### full_rgb_to_yuv_bt2020\n')[1].split('###')[0]
    rows = [[c.strip() for c in l.strip().strip('|').split('|')] for l in section.splitlines() if re.match(r'^\| (full|limited) \|', l)]
    out.append('// BT.2020 as both Linux drivers program it: its limited-range rows are the BT.601 ones (Vc4Display.Tables.md).')
    out.append('inline constexpr uint16_t kHdmiCscRgbToYuvBt2020Linux[2][3][4] = {')
    for variant in ('full', 'limited'):
        vr = [r for r in rows if r[0] == variant]
        out.append('    {%s},' % ', '.join('{%s}' % ', '.join('0x%04x' % hexint(c) for c in r[2:6]) for r in vr))
    out.append('};')
    rows = table_rows(tables, 'full_rgb_to_yuv_bt2020 (corrected limited range)')
    full = [r for r in table_rows(tables, 'full_rgb_to_yuv_bt2020') if r[0] == 'full']
    out.append('// BT.2020 with the corrected limited-range rows of Vc4Display.Tables.md: what this unit programs.')
    out.append('inline constexpr uint16_t kHdmiCscRgbToYuvBt2020[2][3][4] = {')
    out.append('    {%s},' % ', '.join('{%s}' % ', '.join('0x%04x' % hexint(c) for c in r[2:6]) for r in full))
    out.append('    {%s},' % ', '.join('{%s}' % ', '.join('0x%04x' % hexint(c) for c in r[2:6]) for r in rows))
    out.append('};')

    # PI_CMP_CSC sets
    rows = table_rows(tables, 'BCM2712 D0 HVS plane YCbCr-to-RGB converter')
    out += ['', '// BCM2712 D0 PI_CMP_CSC sets (raspberrypi-linux): [set][RED0, RED1, GREEN0, GREEN1, BLUE0, BLUE1], set = range * 3 + encoding.',
            'inline constexpr uint32_t kD0PlaneCsc[6][6] = {']
    for i, r in enumerate(rows):
        if int(r[0]) != i:
            fail('PI_CMP_CSC order')
        out.append('    {%s},' % ', '.join('0x%08x' % hexint(c) for c in r[3:9]))
    out.append('};')

    # BCM2711 PHY lanes
    rows = table_rows(tables, 'BCM2711 HDMI PHY lane settings')
    out += ['', '// BCM2711 HDMI PHY lane settings by TMDS character rate (the last row is used above its range).',
            'struct Bcm2711PhyLane {', '  uint8_t preemphasis, main_driver, resistor_select, termination;', '};',
            'struct Bcm2711PhyRow {', '  uint64_t min_rate, max_rate;', '  Bcm2711PhyLane data, clock;', '};',
            'inline constexpr Bcm2711PhyRow kBcm2711PhyLanes[%d] = {' % len(rows)]
    for r in rows:
        v = [hexint(c) for c in r]
        out.append('    {%d, %d, {0x%x, 0x%x, 0x%x, 0x%x}, {0x%x, 0x%x, 0x%x, 0x%x}},' % tuple(v))
    out.append('};')

    # BCM2712 PHY lanes
    rows = table_rows(tables, 'BCM2712 HDMI PHY lane settings')
    out += ['', '// BCM2712 HDMI PHY lane settings by TMDS character rate, as TX_PHY_CTL_x words in the HDMI_CTRL_CHX layout.',
            'struct Bcm2712PhyRow {', '  uint64_t min_rate, max_rate;', '  uint32_t data, clock;', '};',
            'inline constexpr Bcm2712PhyRow kBcm2712PhyLanes[%d] = {' % len(rows)]

    def word(cell):
        value = 0
        for item in cell.split(','):
            key, number = item.strip().split('=')
            sym = by_name.get('VC6_HDMI_TX_PHY_HDMI_CTRL_CHX_' + key.strip().upper())
            if sym is None or sym.kind != 'Field':
                fail('BCM2712 lane field %s' % key)
            m = BITS.match(sym.text)
            high = int(m.group(1))
            low = int(m.group(2)) if m.group(2) is not None else high
            n = int(number)
            if n >= (1 << (high - low + 1)):
                fail('BCM2712 lane value %s too wide' % item)
            value |= n << low
        return value
    for r in rows:
        out.append('    {%d, %d, 0x%08x, 0x%08x},' % (hexint(r[0]), hexint(r[1]), word(r[2]), word(r[3])))
    out.append('};')

    # RP1 D-PHY table
    rows = table_rows(rp1, 'D-PHY hsfreqrange')
    out += ['', '// RP1 D-PHY: hsfreqrange and the LP/HS transition times (byte clocks) by maximum lane rate in Mbit/s (Vc4Display.Rp1.md section 9).',
            'struct Rp1DphyRow {', '  uint16_t max_mbps;', '  uint8_t hsfreqrange;', '  uint8_t clock_lp_to_hs, clock_hs_to_lp, data_lp_to_hs, data_hs_to_lp;', '};',
            'inline constexpr Rp1DphyRow kRp1Dphy[%d] = {' % len(rows)]
    for r in rows:
        out.append('    {%d, 0x%02x, %d, %d, %d, %d},' % tuple(hexint(c) for c in r))
    out.append('};')

    # RP1 VEC modes
    rows = table_rows(rp1, 'VEC base modes')
    fields = [r[0] for r in rows]
    columns = len(rows[0]) - 1
    out += ['', '// RP1 VEC base modes at the 108 MHz back-end clock: NTSC-525 p/i, PAL-625 p/i, PAL-525 p/i, System A, System E (Vc4Display.Rp1.md section 9).',
            'struct Rp1VecMode {', '  uint16_t max_rows_per_field, ref_vfp;', '  bool interlaced, first_field_odd;',
            '  uint16_t scale_v, scale_u, scale_y, de_end, de_bgn, half_lines_per_field, pedestal, scale_luma, scale_sync;',
            '  uint32_t scale_burst_chroma, misc;', '  uint64_t nco_freq;', '  uint32_t timing[14];   // DAC_84 .. DAC_B8', '};',
            'inline constexpr Rp1VecMode kRp1VecModes[%d] = {' % columns]
    wanted = ['max_rows_per_field', 'ref_vfp', 'interlaced', 'first_field_odd', 'scale_v', 'scale_u', 'scale_y', 'de_end', 'de_bgn',
              'half_lines_per_field', 'pedestal', 'scale_luma', 'scale_sync', 'scale_burst_chroma', 'misc', 'nco_freq']
    timing = ['0x%02x' % o for o in range(0x84, 0xbc, 4)]
    for f in wanted + timing:
        if f not in fields:
            fail('VEC mode field %s missing' % f)
    for c in range(columns):
        def cell(f):
            return [r for r in rows if r[0] == f][0][c + 1]
        vals = []
        for f in wanted:
            v = cell(f)
            vals.append(v if v in ('true', 'false') else '0x%x' % hexint(v))
        t = ', '.join('0x%08x' % hexint(cell(f)) for f in timing)
        out.append('    {%s, {%s}},' % (', '.join(vals), t))
    out.append('};')

    rows = table_rows(rp1, 'VEC upsampling rate')
    out += ['', '// RP1 VEC upsampling rate: the CIC gain correction (Q12) and the DAC_EC INTERP_RATE_MINUS1 / INTERP_SHIFT_MINUS1 fields.',
            'struct Rp1VecRate {', '  uint8_t rate;', '  uint16_t scale_q12;', '  uint8_t rate_minus1, shift_minus1;', '};',
            'inline constexpr Rp1VecRate kRp1VecRates[%d] = {' % len(rows)]
    for r in rows:
        out.append('    {%d, %d, %d, %d},' % tuple(int(c) for c in r))
    out.append('};')

    out += ['', '}  // namespace hardware::vc4_display::table', '']
    return out


# --------------------------------------------------------------------------------------------------------------------------------------------------------
# Rp1.md register maps (sections 2, 3, 5, 6 and 7)
# --------------------------------------------------------------------------------------------------------------------------------------------------------
# A field in the prose of a "Fields" cell: an upper-case name followed by a bit number ("ARM 0", "LOCK bit 31") or a range ("HIGH_WATER [11:3]").
RP1_FIELD = re.compile(r'(?<![A-Za-z0-9_])(_?[0-9]*[A-Z][A-Z0-9_]*) (?:bit )?(?:\[(\d+):(\d+)\]|(\d+)(?![.x0-9]))')
HEX = re.compile(r'^\+?(0x[0-9a-fA-F]+)$')


def tables_under(text, heading):
    """Every table between a heading that starts with `heading` and the next heading: a list of tables, each a list of rows (header rows dropped)."""
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if line.startswith('#') and line.lstrip('#').strip().startswith(heading):
            tables, current = [], None
            for row in lines[i + 1:]:
                if row.startswith('#'):
                    break
                if row.startswith('|'):
                    if current is None:
                        current = []
                        tables.append(current)
                    current.append([c.strip() for c in row.strip().strip('|').split('|')])
                else:
                    current = None
            if not tables:
                fail('no table under "%s"' % heading)
            return [t[2:] for t in tables]
    fail('no heading "%s"' % heading)


def expand_names(cell, count):
    """`RSTSEQ_AUTO, _PARALLEL`, `DPHY_CTRL_0..4`, `DAC_A0..AC`, `HS_RD, LP_RD, ... BTA timeouts`: `count` register names, or None."""
    m = re.match(r'^([A-Z0-9_]*?)([0-9A-F]+)\.\.([0-9A-F]+)$', cell)
    if m:
        base, a, b = m.groups()
        if a.isdigit() and b.isdigit() and int(b) - int(a) + 1 == count:
            return ['%s%d' % (base, n) for n in range(int(a), int(b) + 1)]
        if (int(b, 16) - int(a, 16)) // 4 + 1 == count and len(a) == len(b):
            return ['%s%0*X' % (base, len(a), int(a, 16) + 4 * n) for n in range(count)]
        return None
    names = [n.strip() for n in cell.split(',')]
    if len(names) != count:
        return None
    out = []
    for n in names:
        n = n.split(' ')[0]
        if n.startswith('_'):
            # `RSTSEQ_AUTO, _PARALLEL`: the first name without its last part, then the suffix (RSTSEQ_PARALLEL).
            n = re.sub(r'_[A-Z0-9]+$', '', out[0]) + n
        out.append(n)
    return out


def offsets_of(cell):
    """`0x10`, `+0x04`, `0x28, 0x2c`, `0x2c..0x3c`: (list of offsets, is_range); None if not an offset."""
    cell = cell.strip()
    m = re.match(r'^\+?(0x[0-9a-fA-F]+)\.\.(0x[0-9a-fA-F]+)$', cell)
    if m:
        a, b = int(m.group(1), 16), int(m.group(2), 16)
        return list(range(a, b + 1, 4)), True
    parts = [p.strip() for p in cell.split(',')]
    if all(HEX.match(p) for p in parts):
        return [int(HEX.match(p).group(1), 16) for p in parts], False
    return None


def rp1_fields(text):
    fields = []
    for m in RP1_FIELD.finditer(text):
        name = m.group(1)
        if name.startswith('_'):
            # `U10_FLD24_FULL_LINE_END [9:0], _BGN [25:16]`: the previous field without its last part, then the suffix.
            if not fields:
                fail('field %s with no field before it in "%s"' % (name, text))
            name = re.sub(r'_[A-Z0-9]+$', '', fields[-1][0]) + name
        if m.group(4) is not None:
            low = high = int(m.group(4))
        else:
            high, low = int(m.group(2)), int(m.group(3))
        if high < low or high > 31:
            fail('field %s: bad range in "%s"' % (name, text))
        fields.append((name, low, high - low + 1))
    return fields


def emit_rp1_registers(rp1):
    out = [LICENSE, '',
           '// The register maps of the Raspberry Pi RP1 display outputs of BCM2712 boards: the scanout DMA engine of the DPI and DSI ports, the VIDEO_OUT',
           '// configuration block, the VEC, the MIPI configuration block, the DesignWare DSI host and the RP1 clock generator (PLLs and clock channels):',
           '// docs/Hardware/Broadcom/Vc4Display.Rp1.md sections 2, 3, 5, 6 and 7, generated by generate_registers.py beside this file. Do not edit: change the',
           '// document and generate again.',
           '//',
           '// Names: k<Block><Register> is the register offset, k<Block><Register><Field> a driver::RegisterField {shift, bits} read from the "Fields" prose',
           '// (single-bit fields have bits = 1). Blocks: Dma (section 2), VideoOut (3), Vec (5), Mipi and Dsi (6), Pll and Clk (7).',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::vc4_display::rp1reg {', '',
           'using Field = driver::RegisterField;', '']
    defined = set()

    def define(cname, line):
        if cname in defined:
            fail('RP1: the C++ name %s is taken twice' % cname)
        defined.add(cname)
        out.append(line)

    def block(block_name, heading, table_index=0, pairs=False):
        tables = tables_under(rp1, heading)
        rows = tables[table_index]
        out.append('// --- %s (Vc4Display.Rp1.md "%s")' % (block_name, heading))
        entries = []
        for r in rows:
            groups = [(r[i], r[i + 1], '') for i in range(0, len(r) - 1, 2)] if pairs else [(r[0], r[1], r[2] if len(r) > 2 else '')]
            for offset_cell, name_cell, fields_cell in groups:
                if not offset_cell:
                    continue
                parsed = offsets_of(offset_cell)
                if parsed is None:
                    fail('RP1 %s: bad offset %s' % (block_name, offset_cell))
                offsets, is_range = parsed
                # In the two-column DSI table the register cell carries its fields in parentheses.
                register_text = name_cell
                if pairs and '(' in name_cell:
                    register_text, fields_cell = name_cell.split('(', 1)[0].strip(), name_cell.split('(', 1)[1]
                names = expand_names(register_text, len(offsets))
                if names is None:
                    fail('RP1 %s: %d offsets for "%s"' % (block_name, len(offsets), register_text))
                for offset, name in zip(offsets, names):
                    cname = 'k%s%s' % (block_name, pascal(name))
                    define(cname, 'inline constexpr uint32_t %s = 0x%03x;' % (cname, offset))
                    entries.append(name)
                if len(offsets) == 1 and not is_range:
                    for fname, low, bits in rp1_fields(fields_cell):
                        cname = 'k%s%s%s' % (block_name, pascal(names[0]), pascal(fname))
                        define(cname, 'inline constexpr Field %s{%d, %d};' % (cname, low, bits))
        out.append('')
        return entries

    block('Dma', '2. The scanout DMA engine')
    block('VideoOut', '3. VIDEO_OUT configuration block')
    block('Vec', '5. VEC (composite video)')
    block('Mipi', 'MIPI configuration block')
    block('Dsi', 'DSI host registers used', pairs=True)
    block('Pll', '7. Clocks', 0)

    # The PLL blocks and the CTRL fields of the clock channels are given in the prose of section 7.
    section = rp1.split('## 7. Clocks')[1].split('\n## ')[0]
    m = re.search(r'`PLL_VIDEO` block at (0x[0-9a-f]+); `PLL_SYS` at (0x[0-9a-f]+)', section)
    if not m:
        fail('RP1: no PLL block offsets')
    define('kPllVideoBase', 'inline constexpr uint32_t kPllVideoBase = %s;' % m.group(1))
    define('kPllSysBase', 'inline constexpr uint32_t kPllSysBase = %s;' % m.group(2))
    m = re.search(r'generator is at RP1 address\s+(0x[0-9a-f_]+)\s+\(window\s+(0x[0-9a-f]+)\s+bytes\)', section)
    if not m:
        fail('RP1: no clock generator address')
    define('kClockGeneratorAddress', 'inline constexpr uint64_t kClockGeneratorAddress = 0x%x;' % int(m.group(1).replace('_', ''), 16))
    define('kClockGeneratorBytes', 'inline constexpr uint32_t kClockGeneratorBytes = %s;' % m.group(2))
    m = re.search(r'CTRL fields: (.*?)\(the\s+source', section)
    if not m:
        fail('RP1: no CTRL fields')
    for fname, low, bits in rp1_fields(m.group(1)):
        cname = 'kClkCtrl%s' % pascal(fname)
        define(cname, 'inline constexpr Field %s{%d, %d};' % (cname, low, bits))
    m = re.search(r'The crystal \(xosc\) is\s+(\d+) MHz', section)
    if not m:
        fail('RP1: no crystal rate')
    define('kXoscHz', 'inline constexpr uint64_t kXoscHz = %d;' % (int(m.group(1)) * 1000000))

    # Clock channels.
    rows = tables_under(rp1, '7. Clocks')[1]
    sources = [('PLL_SYS_PRI_PH', 'PllSysPriPh'), ('PLL_SYS', 'PllSys'), ('PLL_VIDEO_SEC', 'PllVideoSec'), ('PLL_VIDEO', 'PllVideo'),
               ('DSI byte clock', 'DsiByteClock'), ('xosc', 'Xosc')]
    out += ['', '// The clock channels of section 7: CTRL, DIV_INT, DIV_FRAC (0: none), SEL, the AUXSRC value of each named source (-1: not a source of',
            '// that clock) and the rate limit (0: the document gives none).',
            'enum class ClockSource : uint8_t { %s };' % ', '.join(s[1] for s in sources),
            'inline constexpr uint32_t kClockSourceCount = %d;' % len(sources),
            'enum class Clock : uint8_t {']
    names = [r[0] for r in rows]
    for n in names:
        if not n.startswith('CLK_'):
            fail('RP1 clock %s' % n)
        out.append('  %s,' % pascal(n[4:]))
    out += ['};', 'inline constexpr uint32_t kClockCount = %d;' % len(names),
            'struct ClockChannel {', '  uint16_t ctrl, div_int, div_frac, sel;', '  int8_t auxsrc[kClockSourceCount];', '  uint64_t max_hz;', '};',
            'inline constexpr ClockChannel kClocks[kClockCount] = {']
    previous = {}
    for r in rows:
        name, ctrl, div_int, div_frac, sel, src_cell, limit = r
        codes = {}
        m = re.match(r'^as (MIPI\d), with the (MIPI\d) DSI byte clock at (\d+)$', src_cell)
        if m:
            codes = dict(previous['CLK_%s_DPI' % m.group(1)])
            codes['DsiByteClock'] = int(m.group(3))
        else:
            for item in src_cell.split(','):
                if re.match(r'^\d+\.\.\d+ GP ', item.strip()):
                    continue   # the general-purpose clock inputs: no display clock uses them
                im = re.match(r'^(\d+) (.*)$', item.strip())
                if not im:
                    fail('RP1 clock %s: source "%s"' % (name, item))
                for text, enum in sources:
                    if im.group(2) == text or im.group(2).endswith(text):
                        codes[enum] = int(im.group(1))
                        break
        previous[name] = codes
        lm = re.match(r'^(\d+) MHz', limit)
        max_hz = int(lm.group(1)) * 1000000 if lm else 0
        frac = 0 if div_frac == '-' else int(div_frac, 16)
        out.append('    {0x%04x, 0x%04x, 0x%04x, 0x%04x, {%s}, %d},   // %s' % (int(ctrl, 16), int(div_int, 16), frac, int(sel, 16),
                                                                         ', '.join(str(codes.get(s[1], -1)) for s in sources), max_hz, name))
    out += ['};', '', '}  // namespace hardware::vc4_display::rp1reg', '']
    return out


def main():
    symbols, by_name, placement = parse_registers(read('Vc4Display.Registers.md'))
    registers = emit_registers(symbols, by_name, placement)
    rp1 = read('Vc4Display.Rp1.md')
    tables = emit_tables(read('Vc4Display.Tables.md'), rp1, read('Vc4Display.Downstream.md'), by_name)
    rp1_registers = emit_rp1_registers(rp1)
    with open(os.path.join(HERE, 'Vc4DisplayRegisters.hpp'), 'w') as handle:
        handle.write('\n'.join(registers))
    with open(os.path.join(HERE, 'Vc4DisplayTables.hpp'), 'w') as handle:
        handle.write('\n'.join(tables))
    with open(os.path.join(HERE, 'Vc4DisplayRp1Registers.hpp'), 'w') as handle:
        handle.write('\n'.join(rp1_registers))


if __name__ == '__main__':
    main()

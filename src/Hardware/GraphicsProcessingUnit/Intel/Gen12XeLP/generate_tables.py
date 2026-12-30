#!/usr/bin/env python3
# Writes the generated headers of the Gen12 Xe-LP unit from docs/Hardware/Intel/Gen12XeLP.md, so that the tables cannot drift from the
# document: change the document, run this again, never edit the outputs by hand. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/generate_tables.py
#
# Outputs (beside this script):
#   IntelXeLpRegisters.hpp  the register offsets of sections 5.1 (aux table, TR-TT), 5.2 (per engine), 5.3 (GT) and 14.1 (interrupts)
#   IntelXeLpTables.hpp     the device IDs of 1.1, the stepping tables of 1.2, the MOCS tables of 9.5, the aux-table format codes of 9.4
#   IntelXeLpContextState.hpp  the register state of the context image (10.2)
#   IntelXeLpPackets.hpp    the field layouts of the packets, structures and registers the unit encodes (the three companions)
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOC = os.path.join(REPO, 'docs', 'Hardware', 'Intel', 'Gen12XeLP.md')
TEXT = open(DOC, encoding='utf-8').read()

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
    sys.stderr.write('generate_tables.py: %s\n' % message)
    sys.exit(1)


def section(heading):
    """The text of one '### heading' section, up to the next heading of level 2 or 3."""
    start = TEXT.find('\n### ' + heading)
    if start < 0:
        fail('section "%s" not found' % heading)
    end = re.search(r'\n##{1,2} ', TEXT[start + 5:])
    return TEXT[start: start + 5 + end.start()] if end else TEXT[start:]


def rows(text):
    """The body rows of the markdown tables in `text`, as lists of stripped cells (header and rule rows dropped)."""
    out = []
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if not line.startswith('|'):
            continue
        if re.match(r'^\|[-| ]+\|$', line):
            continue
        if i + 1 < len(lines) and re.match(r'^\|[-| ]+\|$', lines[i + 1]):
            continue   # header row
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        out.append(cells)
    return out


def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[_\s]+', name) if p)


# ---------------------------------------------------------------------------------------------------------------------------------
# Registers

HEX = r'`(0x[0-9a-fA-F]+)`'


def expand_names(first, rest):
    """Names of the 2nd, 3rd... offset of a row whose name cell is 'FIRST, x, y'."""
    names = [first]
    for part in rest:
        part = part.strip()
        if re.fullmatch(r'\d+', part):
            names.append(re.sub(r'\d+$', part, first))
        elif part.startswith('_'):
            names.append(first.rsplit('_', 1)[0] + part)
        elif '_' in part or '_' not in first:
            names.append(part)
        else:
            names.append(first.rsplit('_', 1)[0] + '_' + part)
    return names


def register_rows(text, engine):
    """(name, offset, stride, count) for every register row of a section's table. stride/count 0: one register."""
    result = []
    for cells in rows(text):
        if len(cells) < 2:
            continue
        where, name = cells[0], cells[1]
        name = re.sub(r'\s*\(.*$', '', name)      # '(masked)', '(steered)', ...
        # Arrays: `0x270 + 8n`, `0x4000 + 4i` (i = 0...63)
        arr = re.findall(r'`(0x[0-9a-fA-F]+) \+ (\d+)\(?[a-z]', where)
        if arr:
            if name.startswith('CSB entry'):
                result.append(('CSB_ENTRY_0_TO_5', int(arr[0][0], 16), int(arr[0][1]), 6))
                result.append(('CSB_ENTRY_6_TO_11', int(arr[1][0], 16), int(arr[1][1]), 6))
                continue
            counts = re.findall(r'= 0…(\d+)', cells[0] + ' ' + cells[1])
            count = int(counts[0]) + 1 if counts else 0
            if name.startswith('PDPn'):
                result.append(('PDP_LOW', int(arr[0][0], 16), int(arr[0][1]), 4))
                result.append(('PDP_HIGH', int(arr[1][0], 16), int(arr[1][1]), 4))
            elif name.startswith('EXECLIST_SQ_CONTENTS'):
                result.append(('EXECLIST_SQ_LOW', int(arr[0][0], 16), int(arr[0][1]), 2))
                result.append(('EXECLIST_SQ_HIGH', int(arr[1][0], 16), int(arr[1][1]), 2))
            elif name.startswith('CS_GPR'):
                result.append(('CS_GPR', int(arr[0][0], 16), int(arr[0][1]), 16))
            elif name.startswith('FORCEWAKE_MEDIA_VDBOX'):
                result.append(('FORCEWAKE_MEDIA_VDBOX', int(arr[0][0], 16), int(arr[0][1]), 8))
                result.append(('FORCEWAKE_MEDIA_VEBOX', int(arr[1][0], 16), int(arr[1][1]), 4))
            elif name.startswith('Forcewake acks'):
                hexes = re.findall(HEX, where)
                result.append(('FORCEWAKE_ACK_VDBOX', int(arr[0][0], 16), int(arr[0][1]), 8))
                result.append(('FORCEWAKE_ACK_VEBOX', int(arr[1][0], 16), int(arr[1][1]), 4))
                result.append(('FORCEWAKE_ACK_RENDER', int(hexes[-2], 16), 0, 0))
                result.append(('FORCEWAKE_ACK_GT', int(hexes[-1], 16), 0, 0))
            else:
                if count == 0:
                    fail('array row without a count: %s' % cells)
                result.append((name.split()[0], int(arr[0][0], 16), int(arr[0][1]), count))
            continue
        offsets = [int(h, 16) for h in re.findall(HEX, where)]
        if not offsets:
            # `0x444f0…0x444fc`: the four GU misc registers
            m = re.match(r'`(0x[0-9a-fA-F]+)…(0x[0-9a-fA-F]+)`', where)
            if m and name.startswith('GU_MISC'):
                base = int(m.group(1), 16)
                for i, n in enumerate(['GU_MISC_ISR', 'GU_MISC_IMR', 'GU_MISC_IIR', 'GU_MISC_IER']):
                    result.append((n, base + 4 * i, 0, 0))
                continue
            fail('row without an offset: %s' % cells)
        if name.startswith('DG1 master tile'):
            result.append(('DG1_MSTR_TILE_INTR', offsets[0], 0, 0))
            continue
        m = re.fullmatch(r'(\w+) low, high', name)
        if m:
            result.append((m.group(1) + '_LOW', offsets[0], 0, 0))
            result.append((m.group(1) + '_HIGH', offsets[1], 0, 0))
            continue
        m = re.fullmatch(r'((?:\w+, )+\w+) (\w+)', name)
        if m and len(offsets) > 1 and not re.fullmatch(r'[A-Z0-9_]+(, [A-Z0-9_]+)+', name):
            parts = [p.strip() for p in m.group(1).split(',')]
            suffix = {'enables': 'INTR_ENABLE', 'masks': 'INTR_MASK'}.get(m.group(2), m.group(2))
            if len(parts) != len(offsets):
                fail('name/offset count differs: %s' % cells)
            for p, o in zip(parts, offsets):
                result.append((p + '_' + suffix, o, 0, 0))
            continue
        parts = [p.strip() for p in name.split(',')]
        if not re.fullmatch(r'[A-Z][A-Z0-9_]*', parts[0]):
            fail('not a register name: %s' % cells)
        names = expand_names(parts[0], parts[1:])
        if len(names) != len(offsets):
            fail('name/offset count differs: %s' % cells)
        for n, o in zip(names, offsets):
            result.append((n, o, 0, 0))
    return result


def aux_rows():
    """5.1: (engine, base or None, invalidate) and the TR-TT blocks."""
    text = section('5.1 Aux table (GAM)')
    aux = []
    trtt = []
    for cells in rows(text):
        offsets = [int(h, 16) for h in re.findall(HEX, cells[0])]
        name = cells[1]
        if len(cells) == 2 and '-' in cells[1] and cells[1].count('`') == 4:
            first = int(re.findall(HEX, cells[1])[0], 16)
            trtt.append((cells[0], first))
            continue
        if name.startswith('GFX_AUX_TABLE_BASE_ADDR'):
            aux.append(['GFX', offsets[0], None])
        elif name == 'GFX_CCS_AUX_INV':
            aux[-1][2] = offsets[0]
        elif name == 'BCS invalidate':
            aux.append(['BCS', None, offsets[0]])
        elif name == 'AUX_ERR_DBG':
            aux.append(['AUX_ERR_DBG', offsets[0], None])
        else:
            engine = name.split()[0]
            if len(offsets) != 3:
                fail('aux row: %s' % cells)
            aux.append([engine, offsets[0], offsets[2]])
    return aux, trtt


def write_registers():
    engine = register_rows(section('5.2 Per-engine registers (offset from the engine base)'), True)
    gt = register_rows(section('5.3 GT registers used in this document'), False)
    irq = register_rows(section('14.1 Registers'), False)
    aux, trtt = aux_rows()
    out = [LICENSE, '',
           '// The registers of docs/Hardware/Intel/Gen12XeLP.md sections 5.1, 5.2, 5.3 and 14.1 (offsets only; the fields are named where the unit',
           '// uses them). Generated by generate_tables.py beside this file from those tables: do not edit, change the document and generate again.',
           '//',
           '// `eng::` offsets are relative to an engine\'s MMIO base; the others are offsets in BAR 0. An array register `kX` has `kXStride` and',
           '// `kXCount`; element n is at kX + n * kXStride.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::intel_xelp::reg {',
           '']
    seen = set()

    def emit(prefix, items):
        for name, offset, stride, count in items:
            key = prefix + pascal(name)
            if key in seen:
                # A register named in more than one table (5.3 and 14.1, or twice in 5.3) must agree.
                continue
            seen.add(key)
            out.append('inline constexpr uint32_t k%s = 0x%x;' % (pascal(name), offset))
            if count:
                out.append('inline constexpr uint32_t k%sStride = %d, k%sCount = %d;' % (pascal(name), stride, pascal(name), count))
    out.append('// --- 5.3 GT registers')
    emit('', gt)
    out.append('')
    out.append('// --- 14.1 interrupt registers')
    emit('', irq)
    out.append('')
    out.append('// --- 5.1 aux table (GAM): base (64-bit: low, high = low + 4) and invalidation register of each engine; 0 = none')
    out.append('struct AuxRegisters {')
    out.append('  const char* engine;')
    out.append('  uint32_t base;         // GFX_AUX_TABLE_BASE_ADDR and its siblings; 0: the engine has none (the blitter on 12.0)')
    out.append('  uint32_t invalidate;   // CCS_AUX_INV: write 1, the hardware clears it')
    out.append('};')
    out.append('inline constexpr AuxRegisters kAuxRegisters[] = {')
    for engine_name, base, inv in aux:
        if engine_name == 'AUX_ERR_DBG':
            continue
        out.append('    {"%s", 0x%x, 0x%x},' % (engine_name, base or 0, inv or 0))
    out.append('};')
    for engine_name, base, inv in aux:
        if engine_name == 'AUX_ERR_DBG':
            out.append('inline constexpr uint32_t kAuxErrDbg = 0x%x;' % base)
            continue
        n = pascal(engine_name)
        if base:
            out.append('inline constexpr uint32_t kAuxBase%s = 0x%x;' % (n, base))
        out.append('inline constexpr uint32_t kAuxInv%s = 0x%x;' % (n, inv))
    out.append('')
    out.append('// --- 5.1 tiled-resource translation: the first register of each engine\'s block of six')
    out.append('// (+0x0 TRTT_CR, +0x4 VA range, +0x8/+0xc level-3 base low/high, +0x10 null-tile value, +0x14 invalidate)')
    for engine_name, first in trtt:
        out.append('inline constexpr uint32_t kTrtt%s = 0x%x;' % (pascal(engine_name), first))
    out.append('inline constexpr uint32_t kTrttControl = 0x0, kTrttVaRange = 0x4, kTrttL3BaseLow = 0x8, kTrttL3BaseHigh = 0xc, kTrttNull = 0x10,')
    out.append('                          kTrttInvalidate = 0x14;')
    out.append('')
    out.append('namespace eng {')
    out.append('// --- 5.2 per-engine registers (offset from the engine base)')
    seen.clear()
    emit('eng', engine)
    out.append('}  // namespace eng')
    out.append('')
    out.append('}  // namespace hardware::intel_xelp::reg')
    out.append('')
    if len(engine) < 50 or len(gt) < 50:
        fail('too few registers parsed (%d engine, %d GT): the document layout changed' % (len(engine), len(gt)))
    open(os.path.join(HERE, 'IntelXeLpRegisters.hpp'), 'w', encoding='utf-8').write('\n'.join(out))
    return len(engine) + len(gt) + len(irq)


# ---------------------------------------------------------------------------------------------------------------------------------
# Device IDs (1.1), steppings (1.2)

PLATFORM_OF_ROW = [
    ('Tiger Lake (TGL)', 'TigerLake'), ('Rocket Lake (RKL)', 'RocketLake'), ('DG1', 'Dg1'), ('Alder Lake S', 'AlderLakeS'),
    ('Alder Lake P', 'AlderLakeP'), ('Alder Lake N', 'AlderLakeN'), ('Raptor Lake S', 'RaptorLakeS'), ('Raptor Lake U', 'RaptorLakeU'),
    ('Raptor Lake P', 'RaptorLakeP'),
]
STEP_TABLE_OF_ROW = {'TGL UY (GT2 IDs)': 'TigerLakeUy', 'TGL other': 'TigerLake', 'RKL': 'RocketLake', 'DG1': 'Dg1', 'ADL-S': 'AlderLakeS',
                     'ADL-P': 'AlderLakeP', 'ADL-N': 'AlderLakeN', 'RPL-S': 'RaptorLakeS', 'RPL-P': 'RaptorLakeP'}
STEPPINGS = ['A0', 'B0', 'B1', 'C0', 'D0']


def devices():
    result = []
    for cells in rows(section('1.1 Chips covered')):
        platform = None
        for prefix, enum in PLATFORM_OF_ROW:
            if cells[0].startswith(prefix):
                platform = enum
        if platform is None:
            fail('unknown platform row: %s' % cells)
        gt_cell = cells[1]
        m = re.fullmatch(r'GT(\d)(?: \((\w{4}): GT0\.5\))?', gt_cell)
        if not m:
            fail('GT cell: %s' % gt_cell)
        gt = int(m.group(1))
        half = m.group(2).lower() if m.group(2) else None
        for did in cells[2].split():
            d = int(did, 16)
            g = 'Gt0p5' if half and did.lower() == half else 'Gt%d' % gt
            uy = platform == 'TigerLake' and gt == 2
            result.append((d, platform, g, uy))
    ids = [d for d, _, _, _ in result]
    if len(ids) != len(set(ids)):
        fail('a device ID is listed twice')
    return sorted(result)


def steppings():
    tables = []
    for cells in rows(section('1.2 Revision to stepping')):
        name = STEP_TABLE_OF_ROW.get(cells[0])
        if not name:
            fail('unknown stepping row: %s' % cells)
        entries = []
        for group in cells[1].split(','):
            pass
        # "0, 1 → A0, 4 → B0": split on the arrows
        parts = re.findall(r'((?:0x[0-9A-Fa-f]+|\d+)(?:, (?:0x[0-9A-Fa-f]+|\d+))*) → (\w\d)', cells[1])
        for revs, step in parts:
            if step not in STEPPINGS:
                fail('unknown stepping %s' % step)
            for r in revs.split(','):
                entries.append((int(r.strip(), 0), step))
        entries.sort()
        tables.append((name, entries))
    return tables


# ---------------------------------------------------------------------------------------------------------------------------------
# MOCS (9.5)

def mocs_tables():
    text = section('9.5 MOCS')
    split = text.find('Table for DG1')
    gen12_text, dg1_text = text[:split], text[split:]
    gen12 = {}
    for cells in rows(gen12_text):
        if len(cells) != 4:
            continue
        if cells[0] in ('0', '1'):
            continue   # the TGL / Gen12 special rows, handled below from their text
        vals = re.findall(HEX, cells[1]) + re.findall(HEX, cells[2])
        if len(vals) != 2:
            fail('MOCS row: %s' % cells)
        for idx in re.findall(r'\d+', cells[0]):
            gen12[int(idx)] = (int(vals[0], 16), int(vals[1], 16), cells[3])
    # Row 1 on TGL: global 0x00 (use page table), L3 0x10.
    row1 = [c for c in rows(gen12_text) if c[0] == '1'][0]
    m = re.search(r'TGL: `(0x[0-9a-f]+)`.*L3 `(0x[0-9a-f]+)`', row1[1])
    if not m:
        fail('MOCS row 1: %s' % row1)
    tgl_row1 = (int(m.group(1), 16), int(m.group(2), 16))
    unused = re.search(r'index (\d+) on TGL/RKL, index (\d+) on ADL/RPL', text)
    if not unused:
        fail('the unused-index sentence of 9.5 changed')
    dg1 = {}
    for cells in rows(dg1_text):
        if len(cells) != 3:
            continue
        vals = re.findall(HEX, cells[1])
        m = re.fullmatch(r'(\d+)(?:–(\d+))?', cells[0])
        if not m or len(vals) != 1:
            fail('DG1 MOCS row: %s' % cells)
        lo = int(m.group(1))
        hi = int(m.group(2)) if m.group(2) else lo
        for i in range(lo, hi + 1):
            dg1[i] = (0, int(vals[0], 16), cells[2])
    dg1_unused = re.search(r'\| 5 \| `0x30` \| L3 write-back \(also the value for unused indices\)', dg1_text)
    if not dg1_unused:
        fail('the DG1 unused-index row changed')
    return gen12, tgl_row1, int(unused.group(1)), int(unused.group(2)), dg1, 5


# ---------------------------------------------------------------------------------------------------------------------------------
# Aux-table format codes (9.4)

def expand_formats(cell):
    """The surface format names of one format-code cell. The cell is prose: 'A, B and C UNORM and UNORM_SRGB' means A_UNORM,
    A_UNORM_SRGB, B_UNORM, ...; '(UNORM and UNORM_SRGB)' after a list applies to the list; '(and sRGB)' adds _SRGB."""
    names = []
    for clause in cell.split(';'):
        clause = clause.strip()
        clause = re.sub(r'^the 16-bit packed formats ', '', clause)
        m = re.fullmatch(r'(.+?) \((UNORM and UNORM_SRGB)\)(.*)', clause)
        suffixes = None
        rest = ''
        if m:
            clause, rest = m.group(1), m.group(3)
            suffixes = ['UNORM', 'UNORM_SRGB']
        m2 = re.fullmatch(r'(.+?) (UNORM and UNORM_SRGB)', clause)
        if m2 and suffixes is None:
            clause = m2.group(1)
            suffixes = ['UNORM', 'UNORM_SRGB']
        items = [x.strip() for x in re.split(r',| and ', clause) if x.strip()]
        for item in items:
            srgb = item.endswith('(and sRGB)')
            item = item.replace('(and sRGB)', '').strip()
            if suffixes:
                names += [item + '_' + s for s in suffixes]
            else:
                names.append(item)
                if srgb:
                    names.append(item + '_SRGB')
        if rest:
            for item in [x.strip() for x in re.split(r',| and ', rest) if x.strip()]:
                names.append(item)
    return names


def aux_formats():
    text = section('9.4 The aux table (CCS translation)')
    start = text.find('Format code (bits 63:58)')
    table = text[start:text.find('Any other format cannot be mapped', start)]
    codes = []
    for cells in rows(table):
        code = int(re.findall(HEX, cells[0])[0], 16)
        cell = cells[1]
        yuv = None
        m = re.match(r'Planar 4:2:0, (\d+)(?: and (\d+))? bit', cell)
        if m:
            codes.append((code, None, 'Planar420_%s' % m.group(1)))
            if m.group(2):
                codes.append((code, None, 'Planar420_%s' % m.group(2)))
            continue
        if cell.startswith('YCRCB normal'):
            codes.append((code, None, 'YcrcbNormal'))
            continue
        if cell.startswith('YCRCB swap-Y'):
            codes.append((code, None, 'YcrcbSwapY'))
            continue
        for name in expand_formats(cell):
            if not re.fullmatch(r'[A-Z0-9_]+', name):
                fail('format name "%s" from: %s' % (name, cell))
            codes.append((code, name, None))
    names = [n for _, n, _ in codes if n]
    if len(names) != len(set(names)):
        fail('a format is listed under two codes')
    return codes


def write_tables():
    devs = devices()
    steps = steppings()
    gen12, tgl_row1, tgl_unused, gen12_unused, dg1, dg1_unused = mocs_tables()
    formats = aux_formats()
    out = [LICENSE, '',
           '// Tables of docs/Hardware/Intel/Gen12XeLP.md: device IDs (1.1), revision to stepping (1.2), MOCS (9.5), aux-table format codes (9.4).',
           '// Generated by generate_tables.py beside this file from those tables: do not edit, change the document and generate again.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::intel_xelp::tables {',
           '',
           '// The sub-platforms of 1.1. Raptor Lake S is driven as Alder Lake S, Raptor Lake U/P and Alder Lake N as Alder Lake P, except where a',
           '// workaround names them.',
           'enum class Subplatform : uint8_t { %s, Count };' % ', '.join(p for _, p in PLATFORM_OF_ROW),
           'enum class Gt : uint8_t { Gt0p5, Gt1, Gt2 };',
           'enum class Stepping : uint8_t { %s, Count };' % ', '.join(STEPPINGS),
           '',
           'struct DeviceRow {',
           '  uint16_t device_id;',
           '  Subplatform subplatform;',
           '  Gt gt;',
           '  bool tgl_uy;   // a Tiger Lake GT2 ("UY") ID: its own stepping table',
           '};',
           '// Sorted by device ID.',
           'inline constexpr DeviceRow kDevices[] = {']
    for d, p, g, uy in devs:
        out.append('    {0x%04x, Subplatform::%s, Gt::%s, %s},' % (d, p, g, 'true' if uy else 'false'))
    out.append('};')
    out.append('inline constexpr uint32_t kDeviceCount = %d;' % len(devs))
    out.append('static_assert(sizeof(kDevices) / sizeof(kDevices[0]) == kDeviceCount);')
    out.append('')
    out.append('// 1.2: the listed revisions of each table in ascending order. A revision that is not listed takes the stepping of the next higher')
    out.append('// listed one.')
    out.append('enum class StepTable : uint8_t { %s, Count };' % ', '.join(n for n, _ in steps))
    out.append('struct StepRow {')
    out.append('  StepTable table;')
    out.append('  uint8_t revision;')
    out.append('  Stepping stepping;')
    out.append('};')
    out.append('inline constexpr StepRow kSteppings[] = {')
    for name, entries in steps:
        for rev, step in entries:
            out.append('    {StepTable::%s, 0x%x, Stepping::%s},' % (name, rev, step))
    out.append('};')
    out.append('')
    out.append('// 9.5: global control value (0x4000 + 4 i) and L3 control value (16 bits of LNCFCMOCS[i / 2]) of each listed index.')
    out.append('struct MocsRow {')
    out.append('  uint8_t index;')
    out.append('  uint32_t global;')
    out.append('  uint16_t l3;')
    out.append('};')
    out.append('// The table shared by Tiger Lake / Rocket Lake and Alder Lake / Raptor Lake, without indices 0 and 1 (which differ: below).')
    out.append('inline constexpr MocsRow kMocsGen12[] = {')
    for i in sorted(gen12):
        g, l3, use = gen12[i]
        out.append('    {%d, 0x%x, 0x%x},   // %s' % (i, g, l3, use))
    out.append('};')
    out.append('// Tiger Lake / Rocket Lake index 1 ("PTE": use the page table); on Alder Lake / Raptor Lake index 1 is as index 2.')
    out.append('inline constexpr MocsRow kMocsTglIndex1 = {1, 0x%x, 0x%x};' % tgl_row1)
    out.append('// The index whose value every unlisted index takes (index 0 included).')
    out.append('inline constexpr uint8_t kMocsUnusedTgl = %d, kMocsUnusedGen12 = %d;' % (tgl_unused, gen12_unused))
    out.append('// DG1 (no LLC: every global control value is 0).')
    out.append('inline constexpr MocsRow kMocsDg1[] = {')
    for i in sorted(dg1):
        g, l3, use = dg1[i]
        out.append('    {%d, 0x%x, 0x%x},   // %s' % (i, g, l3, use))
    out.append('};')
    out.append('inline constexpr uint8_t kMocsUnusedDg1 = %d;' % dg1_unused)
    out.append('')
    out.append('// 9.4: the aux-table format code (L1 entry bits 63:58) of each surface format that can be compressed. Formats are named as the')
    out.append('// document names them; the YUV layouts by their kind.')
    out.append('struct AuxFormatRow {')
    out.append('  const char* format;   // the surface format name')
    out.append('  uint8_t code;')
    out.append('};')
    out.append('inline constexpr AuxFormatRow kAuxFormats[] = {')
    for code, name, yuv in formats:
        out.append('    {"%s", 0x%02x},' % (name or yuv, code))
    out.append('};')
    out.append('')
    out.append('}  // namespace hardware::intel_xelp::tables')
    out.append('')
    open(os.path.join(HERE, 'IntelXeLpTables.hpp'), 'w', encoding='utf-8').write('\n'.join(out))
    return len(devs), sum(len(e) for _, e in steps), len(gen12), len(dg1), len(formats)


# ---------------------------------------------------------------------------------------------------------------------------------
# 10.2 register state of the logical ring context image

def context_state(heading):
    """The dwords of one register-state table of 10.2: (dword, kind, value) with kind 'noop', 'lri', 'offset', 'end'."""
    out = []
    text = section(heading)
    stop = text.find('\n\n', text.find('\n|'))   # the first table only (the render section goes on with other tables)
    for cells in rows(text[:stop] if stop > 0 else text):
        if len(cells) < 3:
            continue
        dword, content, detail = cells[0], cells[1], cells[2]
        span = re.match(r'^(0x[0-9a-f]+)(?:\s*/\s*(0x[0-9a-f]+)|-(0x[0-9a-f]+))?$', dword)
        if not span:
            fail('10.2: bad dword cell "%s"' % dword)
        first = int(span.group(1), 16)
        if content == 'MI_NOOP':
            last = int(span.group(3), 16) if span.group(3) else first
            for d in range(first, last + 1):
                out.append((d, 'noop', 0))
        elif content == 'MI_LOAD_REGISTER_IMM header':
            m = re.match(r'^(0x[0-9a-f]+) \((\d+) registers?', detail)
            if not m:
                fail('10.2: bad LRI detail "%s"' % detail)
            header, count = int(m.group(1), 16), int(m.group(2))
            if (header & 0xff) != 2 * count - 1:
                fail('10.2: LRI header 0x%x does not announce %d registers' % (header, count))
            out.append((first, 'lri', header))
        elif content == 'register offset / value':
            m = re.match(r'^base \+ (0x[0-9a-f]+) ', detail)
            if not m or not span.group(2) or int(span.group(2), 16) != first + 1:
                fail('10.2: bad register row "%s"' % '|'.join(cells))
            out.append((first, 'offset', int(m.group(1), 16)))
        elif content == 'MI_BATCH_BUFFER_END':
            m = re.match(r'^(0x[0-9a-f]+) ', detail)
            out.append((first, 'end', int(m.group(1), 16)))
        else:
            fail('10.2: unknown content "%s"' % content)
    for i, (d, _, _) in enumerate(out):
        if i and d <= out[i - 1][0]:
            fail('10.2: dwords out of order at 0x%x' % d)
    return out


def write_context_state():
    xcs = context_state('Register state, non-render engines')
    rcs = context_state('Register state, render engine')
    out = [LICENSE, '',
           '// GENERATED by generate_tables.py from docs/Hardware/Intel/Gen12XeLP.md section 10.2. Do not edit.',
           '//',
           '// The register state of the logical ring context image (the page after the per-process status page): for each listed dword,',
           '// what it holds. Value dwords (the one after each offset) are not listed: the driver or the hardware writes them.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::intel_xelp::context_state {',
           '',
           'enum class Kind : uint8_t { Noop, Lri, Offset, End };',
           'struct Dword {',
           '  uint16_t index;   // dword of the register-state page',
           '  Kind kind;',
           '  uint32_t value;   // Lri: the header; Offset: the register offset from the engine base; End: MI_BATCH_BUFFER_END as in the',
           '                    // default image; Noop: 0',
           '};',
           '']
    kinds = {'noop': 'Kind::Noop', 'lri': 'Kind::Lri', 'offset': 'Kind::Offset', 'end': 'Kind::End'}
    for name, table in (('kNonRender', xcs), ('kRender', rcs)):
        out.append('inline constexpr Dword %s[] = {' % name)
        for d, kind, value in table:
            out.append('    {0x%02x, %s, 0x%x},' % (d, kinds[kind], value))
        out.append('};')
        out.append('')
    out.append('}  // namespace hardware::intel_xelp::context_state')
    out.append('')
    open(os.path.join(HERE, 'IntelXeLpContextState.hpp'), 'w', encoding='utf-8').write('\n'.join(out))
    return len(xcs), len(rcs)


# ---------------------------------------------------------------------------------------------------------------------------------
# Packet, structure and register field layouts of the companions (Gen12XeLP.Commands.md, .Structures.md, .Registers.md)

COMPANION = os.path.join(REPO, 'docs', 'Hardware', 'Intel')

# The packets, structures and registers the unit encodes. Only these are emitted: the companions list every command of the decoders.
PACKETS = [
    'MI_FORCE_WAKEUP',
    'PIPELINE_SELECT', 'PIPE_CONTROL', 'STATE_BASE_ADDRESS', 'STATE_SIP', 'MI_SET_APPID',
    '3DSTATE_3D_MODE', '3DSTATE_AA_LINE_PARAMETERS', '3DSTATE_DRAWING_RECTANGLE', '3DSTATE_POLY_STIPPLE_OFFSET',
    '3DSTATE_SAMPLE_PATTERN', '3DSTATE_WM_CHROMAKEY', '3DSTATE_WM_HZ_OP', '3DSTATE_CONSTANT_ALL', '3DSTATE_DEPTH_BOUNDS',
    '3DSTATE_PRIMITIVE_REPLICATION', '3DSTATE_SO_BUFFER_INDEX_0', '3DSTATE_SO_BUFFER_INDEX_1', '3DSTATE_SO_BUFFER_INDEX_2',
    '3DSTATE_SO_BUFFER_INDEX_3', '3DSTATE_VF_SGVS_2', '3DSTATE_VERTEX_BUFFERS', '3DSTATE_DEPTH_BUFFER', '3DSTATE_STENCIL_BUFFER',
    '3DSTATE_HIER_DEPTH_BUFFER', '3DSTATE_PUSH_CONSTANT_ALLOC_VS', '3DSTATE_PUSH_CONSTANT_ALLOC_HS', '3DSTATE_PUSH_CONSTANT_ALLOC_DS',
    '3DSTATE_PUSH_CONSTANT_ALLOC_GS', '3DSTATE_PUSH_CONSTANT_ALLOC_PS', 'XY_BLOCK_COPY_BLT', 'XY_FAST_COLOR_BLT',
    # The 3D device (IntelXeLpGraphicsDevice): the draw-time state of 11 and the Gen11/Gen9 pipeline it inherits.
    '3DPRIMITIVE', '3DSTATE_VS', '3DSTATE_HS', '3DSTATE_DS', '3DSTATE_GS', '3DSTATE_TE', '3DSTATE_STREAMOUT', '3DSTATE_CLIP',
    '3DSTATE_SF', '3DSTATE_RASTER', '3DSTATE_SBE', '3DSTATE_SBE_SWIZ', '3DSTATE_WM', '3DSTATE_PS', '3DSTATE_PS_EXTRA', '3DSTATE_PS_BLEND',
    '3DSTATE_WM_DEPTH_STENCIL', '3DSTATE_MULTISAMPLE', '3DSTATE_SAMPLE_MASK', '3DSTATE_VF', '3DSTATE_VF_TOPOLOGY', '3DSTATE_VF_STATISTICS',
    '3DSTATE_VF_SGVS', '3DSTATE_VF_INSTANCING', '3DSTATE_VERTEX_ELEMENTS', '3DSTATE_INDEX_BUFFER', '3DSTATE_VIEWPORT_STATE_POINTERS_CC',
    '3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP', '3DSTATE_SCISSOR_STATE_POINTERS', '3DSTATE_BLEND_STATE_POINTERS', '3DSTATE_CC_STATE_POINTERS',
    '3DSTATE_BINDING_TABLE_POINTERS_VS', '3DSTATE_BINDING_TABLE_POINTERS_PS', '3DSTATE_SAMPLER_STATE_POINTERS_VS',
    '3DSTATE_SAMPLER_STATE_POINTERS_PS', '3DSTATE_CONSTANT_VS', '3DSTATE_CONSTANT_PS', '3DSTATE_CLEAR_PARAMS', '3DSTATE_URB_ALLOC_VS',
    'MI_BATCH_BUFFER_END',
]
STRUCTURES = ['RENDER_SURFACE_STATE', 'CLEAR_COLOR', '3DSTATE_CONSTANT_ALL_DATA', '3DSTATE_SO_BUFFER_INDEX_BODY', 'VERTEX_BUFFER_STATE',
              'VERTEX_ELEMENT_STATE', 'SF_OUTPUT_ATTRIBUTE_DETAIL', 'SF_CLIP_VIEWPORT', 'CC_VIEWPORT', 'SCISSOR_RECT', 'BLEND_STATE',
              'BLEND_STATE_ENTRY', 'COLOR_CALC_STATE', 'SAMPLER_STATE', 'BINDING_TABLE_STATE', '3DSTATE_CONSTANT_BODY']
# Enumerations of the Structures companion used by those layouts.
ENUMERATIONS = ['3D_Color_Buffer_Blend_Factor', '3D_Color_Buffer_Blend_Function', '3D_Compare_Function', '3D_Prim_Topo_Type',
                '3D_Stencil_Operation', '3D_Vertex_Component_Control', 'Texture Coordinate Mode', 'Shader Channel Select']
# Surface formats (the Surface Format field of RENDER_SURFACE_STATE and VERTEX_ELEMENT_STATE): section 11 inherits them from Gen11, which
# inherits Gen9's table (docs/Hardware/Intel/Gen9Skylake.Formats.md); only those the 3D device uses.
# (render targets and textures: the 8-bit colour formats; vertex elements: the four float formats every device reads)
SURFACE_FORMATS = ['B8G8R8A8_UNORM', 'R8G8B8A8_UNORM', 'B8G8R8A8_UNORM_SRGB', 'R8G8B8A8_UNORM_SRGB',
                   'R32_FLOAT', 'R32G32_FLOAT', 'R32G32B32_FLOAT', 'R32G32B32A32_FLOAT']
REGISTER_FIELDS = ['CS_DEBUG_MODE2', 'CS_CHICKEN1', 'FF_MODE2', 'GT_MODE', 'COMMON_SLICE_CHICKEN1', 'HIZ_CHICKEN', 'L3ALLOC']


def companion_section(filename, heading):
    text = open(os.path.join(COMPANION, filename), encoding='utf-8').read()
    start = text.find('\n### ' + heading + '\n')
    if start < 0:
        fail('%s: section "%s" not found' % (filename, heading))
    end = re.search(r'\n##{1,2} ', text[start + 5:])
    return text[start: start + 5 + end.start()] if end else text[start:]


def namespace_name(name):
    n = name.lower()
    if n.startswith('3dstate_'):
        n = 'state3d_' + n[len('3dstate_'):]
    elif n.startswith('3d'):
        n = 'cmd3d_' + n[len('3d'):]
    if not re.match(r'^[a-z_][a-z0-9_]*$', n):
        fail('cannot name "%s"' % name)
    return n


def field_name(name):
    words = re.findall(r'[A-Za-z0-9]+', name)
    if not words:
        fail('empty field name "%s"' % name)
    return 'k' + ''.join(w[:1].upper() + w[1:] for w in words)


def parse_layout(filename, heading):
    """(summary line, fields, arrays): fields are (name, dword, shift, width, address, values); arrays (first dword, element bits)."""
    text = companion_section(filename, heading)
    summary = text.strip().splitlines()[1].strip() if len(text.strip().splitlines()) > 1 else ''
    for line in text.strip().splitlines()[1:]:
        if line.strip():
            summary = line.strip()
            break
    fields, arrays = [], []
    for cells in rows(text):
        if len(cells) < 5:
            continue
        dw, bits, name, kind, values = cells[:5]
        m = re.match(r'^\*array: (variable number of|\d+) elements? of (\d+) bits', name)
        if m:
            first = re.match(r'^(\d+)\+$', dw)
            if not first:
                fail('%s: bad array row "%s"' % (heading, dw))
            arrays.append((int(first.group(1)), int(m.group(2)), None if m.group(1).startswith('variable') else int(m.group(1))))
            continue
        dm = re.match(r'^(\d+)(?:-(\d+))?$', dw)
        bm = re.match(r'^(\d+)(?::(\d+))?$', bits)
        if not dm or not bm:
            fail('%s: bad row "%s"' % (heading, '|'.join(cells)))
        hi = int(bm.group(1))
        lo = int(bm.group(2)) if bm.group(2) else hi
        width = hi - lo + 1
        first = int(dm.group(1))
        last = int(dm.group(2)) if dm.group(2) else first
        if width > 64 or (last - first) > 1:
            fields.append((name, first, None, None, False, ''))   # an embedded structure: only its dword
            continue
        if last == first and hi > 31:
            fail('%s: bits %s beyond one dword' % (heading, bits))
        fields.append((name, first, lo, width, kind == 'address', values))
    return summary, fields, arrays


def emit_layout(out, ns, summary, fields, arrays, header=None, dwords=None, bias=None, offset=None):
    out.append('// %s' % summary)
    out.append('namespace %s {' % ns)
    if header is not None:
        out.append('inline constexpr uint32_t kHeader = 0x%08x;' % header)
    if dwords is not None:
        out.append('inline constexpr uint32_t kDwords = %d;' % dwords)
    if bias is not None:
        out.append('inline constexpr uint32_t kLengthBias = %d;' % bias)
    if offset is not None:
        out.append('inline constexpr uint32_t kOffset = 0x%x;' % offset)
    for i, (first, bits, count) in enumerate(arrays):
        suffix = '' if len(arrays) == 1 else str(i)
        out.append('inline constexpr uint32_t kArray%sDword = %d, kArray%sElementBits = %d;' % (suffix, first, suffix, bits))
        if count is not None:
            out.append('inline constexpr uint32_t kArray%sElements = %d;' % (suffix, count))
    seen = set()
    for name, dw, lo, width, address, values in fields:
        n = field_name(name.replace('[i].', ''))
        if n in seen:
            n = '%sDw%d' % (n, dw)
        if n in seen:
            fail('%s: duplicate field %s' % (ns, n))
        seen.add(n)
        if lo is None:
            out.append('inline constexpr uint32_t %sDword = %d;   // %s' % (n, dw, name))
            continue
        out.append('inline constexpr Field %s{%d, %d, %d, %s};%s' %
                   (n, dw, lo, width, 'true' if address else 'false', ('   // ' + values) if values else ''))
    out.append('}  // namespace %s' % ns)
    out.append('')


def write_packets():
    out = [LICENSE, '',
           '// GENERATED by generate_tables.py from docs/Hardware/Intel/Gen12XeLP.Commands.md, .Structures.md and .Registers.md. Do not edit.',
           '//',
           '// The field layouts of the packets, structures and registers this unit encodes. A Field is {first dword, shift inside the',
           '// (one or two) dwords from the first, width in bits, address}: an address field holds the address itself (its low `shift`',
           '// bits must be zero), any other field a value shifted into place. Write them with intel_xelp::put_field (IntelXeLpFields.hpp).',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpFields.hpp"',
           '',
           'namespace hardware::intel_xelp::pkt {',
           '']
    count = 0
    for name in PACKETS:
        summary, fields, arrays = parse_layout('Gen12XeLP.Commands.md', name)
        m = re.match(r'^(?:(\d+) dwords|variable length), length bias (\d+), engine: [^,]+, header dword `(0x[0-9A-Fa-f]+)`', summary)
        if not m:
            fail('%s: bad summary "%s"' % (name, summary))
        emit_layout(out, namespace_name(name), summary, fields, arrays, header=int(m.group(3), 16),
                    dwords=int(m.group(1)) if m.group(1) else None, bias=int(m.group(2)))
        count += 1
    for name in STRUCTURES:
        summary, fields, arrays = parse_layout('Gen12XeLP.Structures.md', name)
        m = re.match(r'^(\d+) dwords', summary)
        if not m:
            fail('%s: bad summary "%s"' % (name, summary))
        emit_layout(out, namespace_name(name), summary, fields, arrays, dwords=int(m.group(1)))
        count += 1
    for name in ENUMERATIONS:
        text = companion_section('Gen12XeLP.Structures.md', name)
        ns = 'enum_' + re.sub(r'[^a-z0-9]+', '_', name.lower()).strip('_')
        out.append('// %s (Structures companion, enumeration).' % name)
        out.append('namespace %s {' % ns)
        seen = set()
        for cells in rows(text):
            if len(cells) < 2 or not re.match(r'^\d+$', cells[0]):
                continue
            n = field_name(cells[1])
            if n in seen:
                continue
            seen.add(n)
            out.append('inline constexpr uint32_t %s = %s;' % (n, cells[0]))
        if len(seen) < 4:
            fail('%s: too few values' % name)
        out.append('}  // namespace %s' % ns)
        out.append('')
        count += 1
    formats = open(os.path.join(COMPANION, 'Gen9Skylake.Formats.md'), encoding='utf-8').read()
    out.append('// Surface formats (docs/Hardware/Intel/Gen9Skylake.Formats.md, the table section 11 inherits through Gen11).')
    out.append('namespace surface_format {')
    for name in SURFACE_FORMATS:
        m = re.search(r'^\| (0x[0-9a-fA-F]+) \| %s \|' % re.escape(name), formats, re.M)
        if not m:
            fail('surface format %s not found' % name)
        out.append('inline constexpr uint32_t %s = %s;' % (field_name(name), m.group(1)))
    out.append('}  // namespace surface_format')
    out.append('')
    count += 1
    for name in REGISTER_FIELDS:
        summary, fields, arrays = parse_layout('Gen12XeLP.Registers.md', name)
        m = re.match(r'^MMIO offset `(0x[0-9A-Fa-f]+)`, 32 bits', summary)
        if not m:
            fail('%s: bad summary "%s"' % (name, summary))
        emit_layout(out, namespace_name(name), summary, fields, arrays, offset=int(m.group(1), 16))
        count += 1
    out.append('}  // namespace hardware::intel_xelp::pkt')
    out.append('')
    open(os.path.join(HERE, 'IntelXeLpPackets.hpp'), 'w', encoding='utf-8').write('\n'.join(out))
    return count


# ---------------------------------------------------------------------------------------------------------------------------------
# 13.3 KCR, 13.4 GSC HECI, 13.5 OA: registers and the OA register allow list

def block_rows(heading, first_offset_column=0):
    """(NAME, offset) of every table row of a 13.x section whose first cell holds offsets; FWSTS1-6 expands to six names."""
    result = []
    for cells in rows(section(heading)):
        if len(cells) < 2:
            continue
        offsets = [int(h, 16) for h in re.findall(HEX, cells[first_offset_column])]
        name = cells[1 - first_offset_column] if first_offset_column else cells[1]
        name = re.sub(r'\s*\(.*$', '', name).strip()
        if not offsets:
            continue
        m = re.fullmatch(r'([A-Z]+)(\d+)-(\d+)', name)
        if m:
            names = ['%s%d' % (m.group(1), i) for i in range(int(m.group(2)), int(m.group(3)) + 1)]
            if len(names) != len(offsets):
                fail('%s: name/offset count differs: %s' % (heading, cells))
            result.extend(zip(names, offsets))
            continue
        if not re.fullmatch(r'[A-Z][A-Z0-9_]*', name):
            fail('%s: not a register name: %s' % (heading, cells))
        result.append((name, offsets[0]))
    return result


def oa_allow_list():
    """The ranges of 13.5 'Registers a metric set may program': (first, last) inclusive, dword registers."""
    text = section('13.5 Observation architecture (OA performance counters)')
    start = text.find('Registers a metric set may program')
    end = text.find('The metric sets', start)
    if start < 0 or end < 0:
        fail('13.5: allow list paragraph not found')
    para = text[start:end]
    para = para[para.find(':') + 1:]
    result = []
    for m in re.finditer(r'`(0x[0-9a-fA-F]+)`(?:-`(0x[0-9a-fA-F]+)`)?', para):
        first = int(m.group(1), 16)
        last = int(m.group(2), 16) if m.group(2) else first
        if last < first or first % 4 or last % 4:
            fail('13.5: bad allow-list range %s' % m.group(0))
        result.append((first, last))
    if len(result) < 15:
        fail('13.5: too few allow-list ranges (%d)' % len(result))
    return result


def write_blocks():
    kcr = block_rows('13.3 Protected content (PXP), integrated parts only')
    gsc = rows(section('13.4 DG1 graphics security controller (GSC)'))
    interfaces = []
    heci = []
    for cells in gsc:
        if re.fullmatch(r'HECI\d', cells[0]):
            interfaces.append((cells[0], int(re.findall(HEX, cells[1])[0], 16)))
    heci = block_rows('13.4 DG1 graphics security controller (GSC)')
    oa = block_rows('13.5 Observation architecture (OA performance counters)')
    allow = oa_allow_list()
    out = [LICENSE, '',
           '// GENERATED by generate_tables.py from docs/Hardware/Intel/Gen12XeLP.md sections 13.3 (KCR), 13.4 (GSC HECI) and 13.5 (OA).',
           '// Do not edit: change the document and generate again.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::intel_xelp::reg {',
           '',
           '// --- 13.3 key control unit (BAR 0 offsets)',
           'namespace kcr {']
    for name, offset in kcr:
        out.append('inline constexpr uint32_t k%s = 0x%x;' % (pascal(name), offset))
    out += ['}  // namespace kcr', '', '// --- 13.4 HECI interfaces: base in BAR 0, then the registers inside one (offsets from its base)', 'namespace heci {']
    for name, base in interfaces:
        out.append('inline constexpr uint32_t k%sBase = 0x%x;' % (pascal(name), base))
    m = re.search(r'`0x259000`, length `(0x[0-9a-fA-F]+)`', section('13.4 DG1 graphics security controller (GSC)'))
    if not m:
        fail('13.4: HECI2 length not found')
    out.append('inline constexpr uint32_t kInterfaceLength = %s;' % m.group(1))
    for name, offset in heci:
        out.append('inline constexpr uint32_t k%s = 0x%x;' % (pascal(name), offset))
    out += ['}  // namespace heci', '', '// --- 13.5 OA (BAR 0 offsets; OACTXCONTROL is the render engine\'s, base 0x2000 + 0x360)', 'namespace oa {']
    for name, offset in oa:
        out.append('inline constexpr uint32_t k%s = 0x%x;' % (pascal(name), offset))
    out += ['struct Range {', '  uint32_t first, last;   // inclusive, dword registers', '};',
            '// The registers a metric set may program; the kernel accepts nothing else from user space.',
            'inline constexpr Range kMetricAllowList[] = {']
    for first, last in allow:
        out.append('    {0x%x, 0x%x},' % (first, last))
    out += ['};', '}  // namespace oa', '', '}  // namespace hardware::intel_xelp::reg', '']
    if len(kcr) != 3 or len(interfaces) != 2 or len(heci) < 12 or len(oa) < 12:
        fail('13.x: unexpected row counts (%d kcr, %d interfaces, %d heci, %d oa)' % (len(kcr), len(interfaces), len(heci), len(oa)))
    open(os.path.join(HERE, 'IntelXeLpBlocks.hpp'), 'w', encoding='utf-8').write('\n'.join(out))
    return len(kcr) + len(heci) + len(oa), len(allow)


if __name__ == '__main__':
    n_regs = write_registers()
    n = write_tables()
    c = write_context_state()
    print('IntelXeLpRegisters.hpp: %d registers; IntelXeLpTables.hpp: %d devices, %d stepping rows, %d + %d MOCS rows, %d aux formats' %
          ((n_regs,) + n))
    print('IntelXeLpContextState.hpp: %d non-render and %d render dwords' % c)
    print('IntelXeLpPackets.hpp: %d layouts' % write_packets())
    print('IntelXeLpBlocks.hpp: %d registers, %d OA allow-list ranges' % write_blocks())

#!/usr/bin/env python3
# Writes the generated headers of the Navi2x unit from the companions of docs/Hardware/AMD/Navi2x.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Navi2x/generate_tables.py
#
#   AmdNavi2xSdmaPackets.hpp  the SDMA opcodes, GCR bits, packet layouts (2.1, 2.2) and SDMA MQD words (3.2) of Navi2x.Packets.md
#   AmdNavi2xCpPackets.hpp    the PM4 type-3 opcodes (1) and the graphics and compute MQD words (3.1, 3.3) of Navi2x.Packets.md
#   AmdNavi2xRegisters.hpp  every register of Navi2x.KernelRegisters.md (ten blocks), with segment, index, MMIO byte offset and fields
#   AmdNavi2xPipeRegisters.hpp  every pipeline register of Navi2x.Registers.md with offset, write path and fields, and its enumerations
#   AmdNavi2xTables.hpp     the PCI IDs of Navi2x.md 1.1, the product names of Navi2x.ProductNames.md, the golden tables of
#                           Navi2x.GoldenRegisters.md, the clear-state extents and the cleaner shader of Navi2x.ClearState.md
#   AmdNavi2xDisplayRegisters.hpp  the DCN 3.0 / 3.1 registers of the pre-OS frame-buffer size (9.1), from DisplayCore's register companions
#   AmdNavi2xPowerPlayLayouts.hpp  the size and the board-section and temperature-limit fields of the Sienna Cichlid and Beige Goby
#                           PPTable layouts (FirmwarePspSmu.TablesSmu9to12.md) and of atom_smc_dpm_info_v4_9 (AtomBios.FirmwareTables.md)
#
# The tables are parsed strictly: a row that does not have the documented shape stops the script, so a change of the documents cannot be
# dropped silently. Do not edit the generated files: change the document and run this again.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs', 'Hardware', 'AMD')


def read(name):
    with open(os.path.join(docs, name), encoding='utf-8') as f:
        return f.read()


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


def pascal(name):
    parts = re.split(r'[^A-Za-z0-9]+', name)
    return ''.join(p[:1].upper() + p[1:].lower() for p in parts if p)


def fail(message):
    sys.stderr.write('generate_tables.py: ' + message + '\n')
    sys.exit(1)


# ---------------------------------------------------------------------------------------------------------------------------------------
# Kernel registers
# ---------------------------------------------------------------------------------------------------------------------------------------
SECTIONS = [
    ('1. GC block', 'gc'),
    ('2. GFXHUB 2.1', 'gfxhub'),
    ('3. MMHUB 2.1', 'mmhub21'),
    ('4. MMHUB 2.3', 'mmhub23'),
    ('5. SDMA 5.2', 'sdma'),
    ('6. Interrupt handler', 'oss'),
    ('7. HDP 5.0', 'hdp'),
    ('8. ATHUB 2.1', 'athub'),
    ('9. SMUIO', 'smuio'),
    ('10. NBIO 2.3', 'nbio'),
]
ROW = re.compile(r'^\| (0x[0-9A-Fa-f]+) \| (\d) \| (0x[0-9a-fA-F]+) \| `(\w+)`( \(([^)]*)\))? \| (.*) \|$')
MOVED = re.compile(r'GFX10\.1 index; on GFX10\.3 seg (\d) (0x[0-9a-fA-F]+) = (0x[0-9A-Fa-f]+)$')
FIELD = re.compile(r'^(\w+) \[(\d+)(?::(\d+))?\]$')


def parse_fields(text, where):
    fields = []
    seen = {}
    text = text.strip()
    if not text:
        return fields
    for part in text.split(';'):
        m = FIELD.match(part.strip())
        if not m:
            fail('%s: bad field "%s"' % (where, part))
        hi = int(m.group(2))
        lo = int(m.group(3)) if m.group(3) else hi
        if lo > hi or hi > 31:
            fail('%s: bad bit range in "%s"' % (where, part))
        name = m.group(1)
        key = pascal(name)
        if key in seen:
            if seen[key] != (lo, hi):
                fail('%s: field %s listed twice with different bits' % (where, name))
            continue
        seen[key] = (lo, hi)
        if name.upper().startswith(('RESERVED', 'UNUSED', 'RSVD')):
            continue
        fields.append((key, lo, hi - lo + 1))
    return fields


def kernel_registers():
    md = read('Navi2x.KernelRegisters.md')
    blocks = {ns: [] for _, ns in SECTIONS}
    bases = {}
    current = None
    for line in md.splitlines():
        if line.startswith('## '):
            current = None
            for prefix, ns in SECTIONS:
                if line[3:].startswith(prefix):
                    current = ns
            continue
        if current and 'Segment bases used:' in line and current not in bases:
            bases[current] = [(int(s), int(v, 16)) for s, v in re.findall(r'seg (\d) = (0x[0-9A-Fa-f]+)', line)]
            continue
        if not current or not line.startswith('| 0x'):
            continue
        m = ROW.match(line)
        if not m:
            fail('KernelRegisters: bad row: ' + line[:120])
        mmio, seg, index, name, note, fields = int(m.group(1), 16), int(m.group(2)), int(m.group(3), 16), m.group(4), m.group(6), m.group(7)
        if note:
            if 'GFX10.1 only' in note:
                continue                      # absent on GFX10.3: never generated, so it cannot be written by mistake
            mm = MOVED.match(note)
            if not mm:
                fail('KernelRegisters: unknown note on %s: %s' % (name, note))
            seg, index, mmio = int(mm.group(1)), int(mm.group(2), 16), int(mm.group(3), 16)
        blocks[current].append((name, seg, index, mmio, parse_fields(fields, name)))
    for _, ns in SECTIONS:
        if not blocks[ns]:
            fail('KernelRegisters: section %s is empty' % ns)
        if ns not in bases:
            fail('KernelRegisters: section %s has no segment bases' % ns)
    return blocks, bases


def emit_registers(blocks, bases):
    out = [LICENSE, '',
           '// The registers the kernel side touches on GC 10.3 (docs/Hardware/AMD/Navi2x.KernelRegisters.md), per IP block. Generated by',
           '// generate_tables.py beside this file: change the document and generate again; do not edit this file.',
           '//',
           '// Every register is a `Reg`: its segment and dword index inside the block, and the MMIO byte offset in the register BAR computed with',
           '// the segment bases printed at the head of the block (kBases), which are those of every GFX10.3 chip with a base header (Navi2x.md',
           '// 4.2). A chip whose bases differ (GC 10.3.6, GC 10.3.7: no header, bases from the IP discovery table) addresses a register through',
           '// AmdNavi2xBases::word(), which adds the index to the discovered base. Rows the companion marks "GFX10.1 index" are generated at',
           '// their GFX10.3 location; rows marked "GFX10.1 only" are left out. A field is a driver::RegisterField {shift, bits}; fields named',
           '// RESERVED or UNUSED are left out.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/Driver/RegisterSpace.hpp"',
           '',
           'namespace hardware::amd_navi2x::reg {',
           '',
           'using Field = driver::RegisterField;',
           '',
           '// One register: segment, dword index inside the segment, and MMIO byte offset with the default bases of its block.',
           'struct Reg {',
           '  uint8_t segment;',
           '  uint32_t index;',
           '  uint32_t mmio;',
           '  constexpr uint32_t word() const { return mmio / 4; }',
           '};',
           '']
    total = 0
    for _, ns in SECTIONS:
        out.append('namespace %s {' % ns)
        b = bases[ns]
        out.append('// Segment bases (dword indices) the byte offsets of this block were computed with.')
        out.append('inline constexpr uint32_t kBases[] = {%s};' % ', '.join('0x%X' % v for _, v in sorted(b)))
        names = {}
        for name, seg, index, mmio, fields in blocks[ns]:
            key = pascal(name)
            if key in names:
                if names[key] != (seg, index, mmio):
                    fail('KernelRegisters: %s::%s listed twice at different places' % (ns, name))
                continue
            names[key] = (seg, index, mmio)
            foreign = name.startswith('MP0_') or name.startswith('GOLDEN_TSC')   # SMUIO and MP0 rows listed in the GC block
            if not foreign and seg < len(b) and b[seg][0] == seg and (b[seg][1] + index) * 4 != mmio:
                fail('KernelRegisters: %s::%s byte offset 0x%X does not match base 0x%X + index 0x%X' % (ns, name, mmio, b[seg][1], index))
            out.append('inline constexpr Reg k%s{%d, 0x%04X, 0x%05X};' % (key, seg, index, mmio))
            for fkey, shift, bits in fields:
                if bits == 32:
                    continue
                out.append('inline constexpr Field k%s_%s{%d, %d};' % (key, fkey, shift, bits))
            total += 1
        out.append('}  // namespace %s' % ns)
        out.append('')
    out.append('inline constexpr uint32_t kGeneratedRegisterCount = %d;' % total)
    out += ['', '}  // namespace hardware::amd_navi2x::reg', '']
    return '\n'.join(out), total


# ---------------------------------------------------------------------------------------------------------------------------------------
# PCI IDs (Navi2x.md 1.1) and product names
# ---------------------------------------------------------------------------------------------------------------------------------------
CHIP_ROWS = [('Navi 21', 'kNavi21'), ('Navi 22', 'kNavi22'), ('Navi 23', 'kNavi23'), ('Navi 24', 'kNavi24'), ('Van Gogh', 'kVanGogh'),
             ('Rembrandt', 'kRembrandt'), ('Raphael', 'kRaphael'), ('Mendocino', 'kMendocino')]


def pci_ids():
    md = read('Navi2x.md')
    start = md.index('### 1.1 Chips covered')
    end = md.index('### 1.2')
    fixed, seen = [], []
    for line in md[start:end].splitlines():
        if line.startswith('| Chip | Device'):
            break                                     # the second table (values read from real chips) lists no new IDs
        if not line.startswith('| ') or line.startswith('| Chip') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip('|').split('|')]
        chip = None
        for label, enum in CHIP_ROWS:
            if cells[0].startswith(label):
                chip = enum
        if chip is None:
            continue
        ids = [int(x, 16) for x in re.findall(r'`(0x[0-9A-Fa-f]{4})`', cells[1])]
        if not ids:
            fail('Navi2x.md 1.1: no IDs for ' + cells[0])
        if cells[1].startswith('matched through'):
            seen += [(i, chip) for i in ids]          # seen in practice: the chip is identified through discovery
        else:
            fixed += [(i, chip) for i in ids]
    if len(fixed) != 42:
        fail('Navi2x.md 1.1: expected 42 listed IDs, found %d' % len(fixed))
    return sorted(fixed), sorted(seen)


def product_names():
    md = read('Navi2x.ProductNames.md')
    rows, chip = [], None
    for line in md.splitlines():
        if line.startswith('## '):
            chip = None
            for label, enum in CHIP_ROWS:
                if line[3:].startswith(label):
                    chip = enum
            if line[3:].startswith('Not confirmed'):
                chip = 'kUnknown'
            continue
        m = re.match(r'^\| `(0x[0-9A-Fa-f]{4})` \| `(0x[0-9A-Fa-f]{2})` \| (.+) \|$', line)
        if m:
            if chip is None:
                fail('ProductNames: row outside a chip section: ' + line)
            if '"' in m.group(3) or '\\' in m.group(3):
                fail('ProductNames: unexpected character in ' + m.group(3))
            rows.append((int(m.group(1), 16), int(m.group(2), 16), m.group(3).strip(), chip))
    if len(rows) < 50:
        fail('ProductNames: only %d rows' % len(rows))
    return sorted(rows)


# ---------------------------------------------------------------------------------------------------------------------------------------
# Golden registers
# ---------------------------------------------------------------------------------------------------------------------------------------
GOLDEN_SECTIONS = [('GC 10.3.0 (Navi 21 / Sienna Cichlid), part 1', 'kGc1030'), ('GC 10.3.0 (Navi 21 / Sienna Cichlid), part 2', 'kGc1030Part2'),
                   ('GC 10.3.2', 'kGc1032'), ('GC 10.3.1', 'kGc1031'), ('GC 10.3.3', 'kGc1033'), ('GC 10.3.4', 'kGc1034'),
                   ('GC 10.3.5', 'kGc1035'), ('GC 10.3.6', 'kGc1036'), ('GC 10.3.7', 'kGc1037')]
# Registers that Navi1x.md 7.4 says are written in RLC safe mode (Navi2x.md 7.4: "the rule is the one of GFX10").
SAFE_MODE_NAMES = {'PA_SC_BINNER_EVENT_CNTL_3', 'PA_SC_ENHANCE', 'PA_SC_ENHANCE_1', 'SH_MEM_CONFIG'}


def golden():
    md = read('Navi2x.GoldenRegisters.md')
    tables, current, declared = {}, None, {}
    for line in md.splitlines():
        if line.startswith('## '):
            current = None
            for title, key in GOLDEN_SECTIONS:
                if line[3:].startswith(title):
                    current = key
                    tables[key] = []
            continue
        if current is None:
            continue
        m = re.match(r'^(\d+) entries \(`(\w+)`\)\.$', line)
        if m:
            declared[current] = (int(m.group(1)), m.group(2))
            continue
        if not line.startswith('| ') or line.startswith('| #') or line.startswith('|---'):
            continue
        m = re.match(r'^\| (\d+) \| (0x[0-9A-Fa-f]+) \| (\d) \| (0x[0-9a-fA-F]+) \| `(\w+)` \| (0x[0-9A-Fa-f]{8}) \| (0x[0-9A-Fa-f]{8}) \| (.*) \|$', line)
        if not m:
            fail('GoldenRegisters: bad row: ' + line)
        mmio, seg, index = int(m.group(2), 16), int(m.group(3)), int(m.group(4), 16)
        base = 0x1260 if seg == 0 else 0xA000
        if seg > 1 or (base + index) * 4 != mmio:
            fail('GoldenRegisters: byte offset of %s does not match its segment and index' % m.group(5))
        name = m.group(5)
        alt = m.group(8).strip().strip('`')
        plain = re.sub(r'_(Sienna_Cichlid|Vangogh|gc_10_3|GC_10_3_6)$', '', name)
        safe = plain in SAFE_MODE_NAMES or (alt and alt in SAFE_MODE_NAMES)
        tables[current].append((mmio, int(m.group(6), 16), int(m.group(7), 16), safe, name))
        if int(m.group(1)) != len(tables[current]):
            fail('GoldenRegisters: row numbers of %s are not consecutive' % current)
    for title, key in GOLDEN_SECTIONS:
        if key not in tables or key not in declared:
            fail('GoldenRegisters: section "%s" missing' % title)
        if declared[key][0] != len(tables[key]):
            fail('GoldenRegisters: %s declares %d entries, has %d' % (key, declared[key][0], len(tables[key])))
    return tables, declared


# ---------------------------------------------------------------------------------------------------------------------------------------
# Clear state and cleaner shader
# ---------------------------------------------------------------------------------------------------------------------------------------
def clear_state():
    md = read('Navi2x.ClearState.md')
    extents = []
    for m in re.finditer(r'^\| (\d) \| (0x[0-9A-F]{4}) \| (0x[0-9A-F]{5}) \| (\d+) \|$', md, re.M):
        first, count = int(m.group(2), 16), int(m.group(4))
        if first * 4 != int(m.group(3), 16) or int(m.group(1)) != len(extents) + 1:
            fail('ClearState: bad extent row ' + m.group(0))
        extents.append((first, count))
    if len(extents) != 8:
        fail('ClearState: expected 8 extents, found %d' % len(extents))
    values = {}
    for m in re.finditer(r'^\| (0x[0-9A-F]{5}) \| (0x[0-9A-F]{4}) \| `(\w+)` \| (0x[0-9A-F]{8}) \|$', md, re.M):
        reg = int(m.group(2), 16)
        if reg * 4 != int(m.group(1), 16) or reg in values:
            fail('ClearState: bad value row ' + m.group(0))
        values[reg] = int(m.group(4), 16)
    flat = []
    for first, count in extents:
        for reg in range(first, first + count):
            flat.append(values.pop(reg, 0))
    if values:
        fail('ClearState: values outside every extent: ' + ', '.join('0x%X' % r for r in values))
    total = re.search(r'Total: (\d+) register values, (\d+) words', md)
    if not total or int(total.group(1)) != len(flat) or int(total.group(2)) != len(flat) + 2 * len(extents):
        fail('ClearState: totals do not match the extents')
    m = re.search(r'## 2\. Cleaner shader \(GFX10\.3\)\n\n(\d+) words \((\d+) bytes\)', md)
    if not m:
        fail('ClearState: cleaner shader header missing')
    words = {}
    start = md.index('## 2. Cleaner shader')
    for row in md[start:].splitlines():
        for w, v in re.findall(r'\| (\d+) \| (0x[0-9A-F]{8}) ', row + ' '):
            words[int(w)] = int(v, 16)
    if sorted(words) != list(range(int(m.group(1)))) or int(m.group(2)) != 4 * len(words):
        fail('ClearState: cleaner shader words are not 0..%s' % m.group(1))
    return extents, flat, [words[i] for i in range(len(words))]


def emit_tables(fixed, seen, products, tables, declared, extents, flat, cleaner):
    out = [LICENSE, '',
           '// The tables of docs/Hardware/AMD/Navi2x.md and its companions that are data rather than registers: the PCI IDs of section 1.1, the',
           '// product names (Navi2x.ProductNames.md), the golden register tables (Navi2x.GoldenRegisters.md), the clear-state context values and',
           '// the cleaner shader (Navi2x.ClearState.md). Generated by generate_tables.py beside this file; do not edit this file.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::amd_navi2x {',
           '',
           '// The chips of Navi2x.md section 1.1, in the order of that table.',
           'enum class Chip : uint8_t { kUnknown, kNavi21, kNavi22, kNavi23, kNavi24, kVanGogh, kRembrandt, kRaphael, kMendocino };',
           '',
           'struct PciId {',
           '  uint16_t device;',
           '  Chip chip;',
           '};',
           '// The device IDs listed for the four discrete chips and Rembrandt, sorted.',
           'inline constexpr PciId kPciIds[] = {']
    for i in range(0, len(fixed), 4):
        out.append('    ' + ' '.join('{0x%04X, Chip::%s},' % (d, c) for d, c in fixed[i:i + 4]))
    out += ['};', 'inline constexpr uint32_t kPciIdCount = %d;' % len(fixed),
            '// Device IDs seen in practice for the chips the reference matches through the display class and the discovery table only.',
            'inline constexpr PciId kSeenPciIds[] = {']
    out.append('    ' + ' '.join('{0x%04X, Chip::%s},' % (d, c) for d, c in seen))
    out += ['};', 'inline constexpr uint32_t kSeenPciIdCount = %d;' % len(seen), '',
            'struct ProductName {',
            '  uint16_t device;',
            '  uint8_t revision;',
            '  Chip chip;            // the chip section of the companion (kUnknown: "not confirmed by any source")',
            '  const char* name;',
            '};',
            '// libdrm\'s names by (device, revision), sorted.',
            'inline constexpr ProductName kProductNames[] = {']
    for d, r, n, c in products:
        out.append('    {0x%04X, 0x%02X, Chip::%s, "%s"},' % (d, r, c, n))
    out += ['};', 'inline constexpr uint32_t kProductNameCount = %d;' % len(products), '',
            '// One golden entry (Navi2x.md 7.4): with and_mask 0xFFFFFFFF the value is written, otherwise read-modify-written as',
            '// (read & ~and_mask) | (or_value & and_mask). `rlc_safe_mode`: one of the registers the GFX10 rule writes inside RLC safe mode.',
            'struct GoldenEntry {',
            '  uint32_t mmio;',
            '  uint32_t and_mask;',
            '  uint32_t or_value;',
            '  bool rlc_safe_mode;',
            '};',
            '']
    for title, key in GOLDEN_SECTIONS:
        rows = tables[key]
        out.append('// %s: `%s`, %d entries.' % (title, declared[key][1], len(rows)))
        if not rows:
            out.append('inline constexpr const GoldenEntry* k%sGolden = nullptr;' % key[1:])
        else:
            out.append('inline constexpr GoldenEntry k%sGolden[] = {' % key[1:])
            for mmio, andm, orv, safe, name in rows:
                out.append('    {0x%05X, 0x%08X, 0x%08X, %s},   // %s' % (mmio, andm, orv, 'true' if safe else 'false', name))
            out.append('};')
        out.append('inline constexpr uint32_t k%sGoldenCount = %d;' % (key[1:], len(rows)))
        out.append('inline constexpr const char* k%sGoldenName = "%s";' % (key[1:], declared[key][1]))
        out.append('')
    out += ['// The clear-state extents (Navi2x.ClearState.md section 1): context register number of the first register, and the count.',
            'struct ClearStateExtent {',
            '  uint32_t first;',
            '  uint32_t count;',
            '};',
            'inline constexpr ClearStateExtent kClearStateExtents[] = {']
    out.append('    ' + ' '.join('{0x%04X, %d},' % e for e in extents))
    out += ['};', 'inline constexpr uint32_t kClearStateExtentCount = %d;' % len(extents),
            '// Every register value of the extents in order (zeros included), %d words.' % len(flat),
            'inline constexpr uint32_t kClearStateValues[] = {']
    for i in range(0, len(flat), 8):
        out.append('    ' + ' '.join('0x%08X,' % v for v in flat[i:i + 8]))
    out += ['};', 'inline constexpr uint32_t kClearStateValueCount = %d;' % len(flat), '',
            '// The cleaner shader of GFX10.3 (Navi2x.ClearState.md section 2), little-endian machine words.',
            'inline constexpr uint32_t kCleanerShader[] = {']
    for i in range(0, len(cleaner), 6):
        out.append('    ' + ' '.join('0x%08X,' % v for v in cleaner[i:i + 6]))
    out += ['};', 'inline constexpr uint32_t kCleanerShaderWords = %d;' % len(cleaner), '',
            '}  // namespace hardware::amd_navi2x', '']
    return '\n'.join(out)


# ---------------------------------------------------------------------------------------------------------------------------------------
# SDMA packets (Navi2x.Packets.md sections 2.1, 2.2) and the SDMA MQD (section 3.2)
# ---------------------------------------------------------------------------------------------------------------------------------------
OPCODE_ROW = re.compile(r'^\| `(\w+)` \| (\d+) \|$')
GCR_ROW = re.compile(r'^\| `SDMA_GCR_(\w+)` \| (?:bit (\d+)|\[(\d+):(\d+)\]) \|$')
LAYOUT_ROW = re.compile(r'^\| `(\w+)` \| (\d+) \| (\w+) \| \[(\d+)(?::(\d+))?\] \|$')
MQD_ROW = re.compile(r'^\| (\d+) \| (0x[0-9A-Fa-f]+) \| `(\w+)` \|$')


def section_lines(text, start, end):
    begin = text.find(start)
    if begin < 0:
        fail('Navi2x.Packets.md: section "%s" not found' % start)
    stop = text.find(end, begin + len(start))
    if stop < 0:
        fail('Navi2x.Packets.md: section "%s" not found' % end)
    return text[begin:stop].splitlines()


def table_rows(lines):
    rows = [l for l in lines if l.startswith('| ') and not l.startswith('|---')]
    return rows[1:] if rows else rows   # the first row is the heading


def sdma_packets():
    text = read('Navi2x.Packets.md')
    opcodes, gcr = [], []
    for line in table_rows(section_lines(text, '### 2.1 Opcodes and sub-opcodes', 'Cache-control request bits')):
        m = OPCODE_ROW.match(line)
        if not m:
            fail('Navi2x.Packets.md 2.1: bad row: ' + line)
        opcodes.append((m.group(1), int(m.group(2))))
    for line in table_rows(section_lines(text, 'Cache-control request bits', '### 2.2 Packet layouts')):
        m = GCR_ROW.match(line)
        if not m:
            fail('Navi2x.Packets.md 2.1 GCR: bad row: ' + line)
        if m.group(2) is not None:
            gcr.append((m.group(1), int(m.group(2)), 1))
        else:
            hi, lo = int(m.group(3)), int(m.group(4))
            gcr.append((m.group(1), lo, hi - lo + 1))
    packets = {}
    order = []
    for line in table_rows(section_lines(text, '### 2.2 Packet layouts', '## 3. Queue descriptors')):
        m = LAYOUT_ROW.match(line)
        if not m:
            fail('Navi2x.Packets.md 2.2: bad row: ' + line)
        name, word, field = m.group(1), int(m.group(2)), m.group(3)
        hi = int(m.group(4))
        lo = int(m.group(5)) if m.group(5) is not None else hi
        if lo > hi or hi > 31:
            fail('Navi2x.Packets.md 2.2: bad bits: ' + line)
        if name not in packets:
            packets[name] = []
            order.append(name)
        packets[name].append((word, field, lo, hi - lo + 1))
    mqd = []
    for line in table_rows(section_lines(text, '### 3.2 SDMA queue MQD', '### 3.3 Compute queue MQD')):
        m = MQD_ROW.match(line)
        if not m:
            fail('Navi2x.Packets.md 3.2: bad row: ' + line)
        word, offset = int(m.group(1)), int(m.group(2), 16)
        if offset != word * 4:
            fail('Navi2x.Packets.md 3.2: offset does not match word: ' + line)
        mqd.append((word, m.group(3)))
    if len(opcodes) < 40 or len(gcr) != 15 or len(order) < 40 or len(mqd) != 44:
        fail('Navi2x.Packets.md: unexpected counts (opcodes %d, gcr %d, packets %d, mqd %d)' % (len(opcodes), len(gcr), len(order), len(mqd)))
    return opcodes, gcr, packets, order, mqd


def emit_sdma(opcodes, gcr, packets, order, mqd):
    out = [LICENSE, '',
           '// The SDMA 5.x packets of GC 10.3 (docs/Hardware/AMD/Navi2x.Packets.md sections 2.1 and 2.2) and the word layout of the SDMA queue',
           '// MQD (section 3.2). Generated by generate_tables.py beside this file: change the document and generate again; do not edit this file.',
           '//',
           '// A packet field is a PacketField {dword, shift, bits}: the word of the packet (0 is the header) and the bit range in it. The',
           '// SDMA 5.2 cache-policy fields and the wider 5.2 count fields are not in the companion; they are in AmdNavi2xSdmaWriter.hpp, from',
           '// Navi2x.md 10.3.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::amd_navi2x::sdma_packet {',
           '',
           'struct PacketField {',
           '  uint8_t dword;',
           '  uint8_t shift;',
           '  uint8_t bits;',
           '  constexpr uint32_t mask() const { return bits >= 32 ? 0xFFFFFFFFu : ((1u << bits) - 1u) << shift; }',
           '  constexpr uint32_t max() const { return bits >= 32 ? 0xFFFFFFFFu : (1u << bits) - 1u; }',
           '  constexpr bool fits(uint64_t value) const { return value <= max(); }',
           '  constexpr uint32_t place(uint32_t value) const { return (value << shift) & mask(); }',
           '};',
           '',
           '// 2.1: opcodes and sub-opcodes.']
    for name, value in opcodes:
        out.append('inline constexpr uint8_t k%s = %d;' % (pascal(name), value))
    out += ['', '// 2.1: the bits of the 19-bit gcr_control value of GCR_REQ (dword 0 means "inside the control value").']
    for name, shift, bits in gcr:
        out.append('inline constexpr PacketField kGcr%s{0, %d, %d};' % (pascal(name), shift, bits))
    out += ['']
    total = 0
    for name in order:
        fields = packets[name]
        words = max(w for w, _, _, _ in fields) + 1
        ns = name.lower()
        out.append('namespace %s {' % ns)
        out.append('inline constexpr uint32_t kWords = %d;   // up to and including the last listed word' % words)
        seen = set()
        for word, field, shift, bits in fields:
            ident = 'k' + pascal(field)
            if ident in seen:
                fail('Navi2x.Packets.md 2.2: field %s listed twice in %s' % (field, name))
            seen.add(ident)
            out.append('inline constexpr PacketField %s{%d, %d, %d};' % (ident, word, shift, bits))
            total += 1
        out.append('}  // namespace %s' % ns)
    out += ['', 'inline constexpr uint32_t kGeneratedPacketCount = %d;' % len(order),
            'inline constexpr uint32_t kGeneratedFieldCount = %d;' % total, '',
            '// 3.2: the SDMA queue MQD, word indices. Words not listed are reserved (zero).', 'namespace mqd {',
            'inline constexpr uint32_t kWords = 130;']
    for word, name in mqd:
        out.append('inline constexpr uint32_t k%s = %d;' % (pascal(name), word))
    out += ['}  // namespace mqd', '', '}  // namespace hardware::amd_navi2x::sdma_packet', '']
    return '\n'.join(out), total

# ---------------------------------------------------------------------------------------------------------------------------------------
# PM4 opcodes (Navi2x.Packets.md section 1), graphics and compute MQDs (sections 3.1, 3.3)
# ---------------------------------------------------------------------------------------------------------------------------------------
PM4_ROW = re.compile(r'^\| (0x[0-9A-Fa-f]+) \| `(\w+)` \| (.*?) ?\|$')


def mqd_words(text, start, end, where):
    words = []
    for line in table_rows(section_lines(text, start, end)):
        m = MQD_ROW.match(line)
        if not m:
            fail('Navi2x.Packets.md %s: bad row: %s' % (where, line))
        word, offset = int(m.group(1)), int(m.group(2), 16)
        if offset != word * 4 or word >= 512:
            fail('Navi2x.Packets.md %s: offset does not match word: %s' % (where, line))
        if words and word <= words[-1][0]:
            fail('Navi2x.Packets.md %s: words out of order: %s' % (where, line))
        words.append((word, m.group(3)))
    return words


def cp_packets():
    text = read('Navi2x.Packets.md')
    opcodes = []
    for line in table_rows(section_lines(text, '## 1. PM4 type-3 packets', '## 2. SDMA 5.x packets')):
        m = PM4_ROW.match(line)
        if not m:
            fail('Navi2x.Packets.md 1: bad row: ' + line)
        value, name = int(m.group(1), 16), m.group(2)
        # The *_START / *_END rows are the register-space bounds of the SET_*_REG packets (dword indices), not opcodes.
        if (name.endswith('_START') or name.endswith('_END')) and value > 0xFF:
            opcodes.append((name, value, True))
            continue
        if value > 0xFF:
            fail('Navi2x.Packets.md 1: opcode above 0xFF: ' + line)
        opcodes.append((name, value, False))
    gfx = mqd_words(text, '### 3.1 Graphics queue MQD', '### 3.2 SDMA queue MQD', '3.1')
    compute = mqd_words(text, '### 3.3 Compute queue MQD', '### 3.4 Constant-engine', '3.3')
    if len(opcodes) < 120 or len(gfx) < 100 or len(compute) < 150:
        fail('Navi2x.Packets.md: unexpected counts (opcodes %d, gfx MQD %d, compute MQD %d)' % (len(opcodes), len(gfx), len(compute)))
    return opcodes, gfx, compute


def emit_cp(opcodes, gfx, compute):
    out = [LICENSE, '',
           '// The PM4 type-3 opcodes of the GFX10.3 command processor (docs/Hardware/AMD/Navi2x.Packets.md section 1) and the word layouts of the',
           '// graphics and compute queue MQDs (sections 3.1 and 3.3). Generated by generate_tables.py beside this file: change the document and',
           '// generate again; do not edit this file. The payload words of the packets the kernel writes are those of Navi1x.md 10.4 and 10.5.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::amd_navi2x::cp_packet {',
           '',
           '// 1: opcodes (several names share an opcode).']
    seen = set()
    for name, value, bound in opcodes:
        ident = 'k' + pascal(name)
        if ident in seen:
            fail('Navi2x.Packets.md 1: %s listed twice' % name)
        seen.add(ident)
        if bound:
            out.append('inline constexpr uint32_t %s = 0x%X;   // register-space bound (dword index)' % (ident, value))
        else:
            out.append('inline constexpr uint8_t %s = 0x%02X;' % (ident, value))
    out += ['', 'inline constexpr uint32_t kMqdWords = 512;', '']
    for ns, words in (('gfx_mqd', gfx), ('compute_mqd', compute)):
        out.append('// %s: word indices; words not listed are reserved (zero).' % ('3.1 graphics queue MQD' if ns == 'gfx_mqd' else '3.3 compute queue MQD'))
        out.append('namespace %s {' % ns)
        names = set()
        for word, name in words:
            ident = 'k' + pascal(name)
            if ident in names:
                fail('Navi2x.Packets.md %s: %s listed twice' % (ns, name))
            names.add(ident)
            out.append('inline constexpr uint32_t %s = %d;' % (ident, word))
        out.append('inline constexpr uint32_t kGeneratedWordCount = %d;' % len(words))
        out.append('}  // namespace %s' % ns)
        out.append('')
    out += ['}  // namespace hardware::amd_navi2x::cp_packet', '']
    return '\n'.join(out)



# ---------------------------------------------------------------------------------------------------------------------------------------
# Pipeline registers (Navi2x.Registers.md): every register with its byte offset, write path and fields, and the enumerations
# ---------------------------------------------------------------------------------------------------------------------------------------
PIPE_ROW = re.compile(r'^\| (0x[0-9A-Fa-f]{5}) \| `(\w+)` \| (.*) \|$')
PIPE_FIELD = re.compile(r'^(\w+) \[(\d+)(?::(\d+))?\](?:=(\w+))?$')
ENUM_ROW = re.compile(r'^\| (\w+) \| (.*) \|$')
ENUM_VALUE = re.compile(r'^(\d+) = (\w+)$')


def enum_name(name):
    # CamelCase names of the companion (BlendOp, ColorFormat) stay as they are; UPPER_SNAKE ones become PascalCase.
    if re.match(r'^[A-Za-z0-9]+$', name) and re.search(r'[a-z]', name) and name[0].isupper():
        return name
    return pascal(name)


def pipe_space(offset):
    if 0x8000 <= offset < 0xB000:
        return 'kConfig'
    if 0xB000 <= offset < 0xC000:
        return 'kSh'
    if 0x28000 <= offset < 0x2A000:
        return 'kContext'
    if 0x30000 <= offset < 0x40000:
        return 'kUconfig'
    return 'kOther'


def pipe_registers():
    md = read('Navi2x.Registers.md')
    regs = []
    enums = []
    in_enums = False
    names = {}
    for line in md.splitlines():
        if line.startswith('## Enumerations'):
            in_enums = True
            continue
        if in_enums:
            if not line.startswith('| ') or line.startswith('| Enumeration') or line.startswith('|---'):
                continue
            m = ENUM_ROW.match(line)
            if not m:
                fail('Registers: bad enumeration row: ' + line[:120])
            values = []
            seen = {}
            for part in m.group(2).split(';'):
                mv = ENUM_VALUE.match(part.strip())
                if not mv:
                    fail('Registers: bad enumeration value "%s" in %s' % (part, m.group(1)))
                key = pascal(mv.group(2))
                if key in seen:
                    if seen[key] != int(mv.group(1)):
                        fail('Registers: %s value %s listed twice' % (m.group(1), mv.group(2)))
                    continue
                seen[key] = int(mv.group(1))
                values.append((key, int(mv.group(1))))
            enums.append((enum_name(m.group(1)), m.group(1), values))
            continue
        if not line.startswith('| 0x'):
            continue
        m = PIPE_ROW.match(line)
        if not m:
            fail('Registers: bad row: ' + line[:120])
        offset, name, text = int(m.group(1), 16), m.group(2), m.group(3).strip()
        if offset % 4:
            fail('Registers: %s at an unaligned offset' % name)
        key = pascal(name)
        if key in names:
            fail('Registers: %s listed twice' % name)
        names[key] = offset
        fields = []
        fseen = {}
        if text:
            for part in text.split(';'):
                mf = PIPE_FIELD.match(part.strip())
                if not mf:
                    fail('Registers: %s: bad field "%s"' % (name, part))
                hi = int(mf.group(2))
                lo = int(mf.group(3)) if mf.group(3) else hi
                if lo > hi or hi > 31:
                    fail('Registers: %s: bad bit range in "%s"' % (name, part))
                fname = mf.group(1)
                fkey = pascal(fname)
                if fname.upper().startswith(('RESERVED', 'UNUSED', 'RSVD')):
                    continue
                if fkey in fseen:
                    if fseen[fkey] != (lo, hi):
                        fail('Registers: %s.%s listed twice with different bits' % (name, fname))
                    continue
                fseen[fkey] = (lo, hi)
                fields.append((fkey, lo, hi - lo + 1))
        regs.append((key, name, offset, pipe_space(offset), fields))
    if len(regs) < 1000 or len(enums) < 50:
        fail('Registers: only %d registers and %d enumerations found' % (len(regs), len(enums)))
    return regs, enums


def emit_pipe(regs, enums):
    out = [LICENSE, '',
           '// The pipeline registers of GFX10.3 (docs/Hardware/AMD/Navi2x.Registers.md): byte offset, the packet that writes the register from a',
           '// command stream (Navi2x.md 11: SET_CONFIG_REG, SET_SH_REG, SET_CONTEXT_REG, SET_UCONFIG_REG by offset range), its fields, and the',
           '// enumerations the fields take. Generated by generate_tables.py beside this file: change the document and generate again; do not edit',
           '// this file. A field is a driver::RegisterField {shift, bits}; fields named RESERVED or UNUSED and whole-register fields are left out.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/Driver/RegisterSpace.hpp"',
           '',
           'namespace hardware::amd_navi2x::pipe {',
           '',
           'using Field = driver::RegisterField;',
           '',
           '// Where a register is written from a command stream: kOther registers (below 0x8000) are not written by packets.',
           'enum class Space : uint8_t { kOther, kConfig, kSh, kContext, kUconfig };',
           '',
           'struct PipeReg {',
           '  uint32_t offset;   // byte offset in the register BAR',
           '  Space space;',
           '  constexpr uint32_t word() const { return offset / 4; }',
           '};',
           '']
    nfields = 0
    for key, name, offset, space, fields in regs:
        out.append('inline constexpr PipeReg k%s{0x%05X, Space::%s};' % (key, offset, space))
        for fkey, shift, bits in fields:
            if bits == 32:
                continue
            out.append('inline constexpr Field k%s_%s{%d, %d};' % (key, fkey, shift, bits))
            nfields += 1
    out.append('')
    out.append('inline constexpr uint32_t kGeneratedRegisterCount = %d;' % len(regs))
    out.append('inline constexpr uint32_t kGeneratedFieldCount = %d;' % nfields)
    out.append('')
    out.append('// The enumerations of the companion, one namespace each.')
    out.append('namespace en {')
    for key, name, values in enums:
        out.append('namespace %s {   // %s' % (key, name))
        for vkey, value in values:
            out.append('inline constexpr uint32_t k%s = %d;' % (vkey, value))
        out.append('}  // namespace %s' % key)
    out.append('}  // namespace en')
    out.append('inline constexpr uint32_t kGeneratedEnumerationCount = %d;' % len(enums))
    out += ['', '}  // namespace hardware::amd_navi2x::pipe', '']
    return '\n'.join(out), nfields


# ---------------------------------------------------------------------------------------------------------------------------------------
# Power-play layouts
# ---------------------------------------------------------------------------------------------------------------------------------------
SMU_STRUCT_HEAD = re.compile(r'^#### `(\w+)` \(struct, (\d+) bytes = 0x[0-9A-F]+\)$')
SMU_FIELD_ROW = re.compile(r'^\| (0x[0-9A-F]+) \| `(\w+)` \| (\w+) \| (\d*) \| [^|]*\|$')
ATOM_STRUCT_HEAD = re.compile(r'^#### (\w+)$')
ATOM_SIZE = re.compile(r'^struct, (\d+) bytes\.$')
ATOM_FIELD_ROW = re.compile(r'^\| (0x[0-9A-F]+) \| (\d+) \| (\w+) \| ([\w\[\]]+) \|$')
TYPE_BYTES = {'uint8_t': 1, 'int8_t': 1, 'uint16_t': 2, 'int16_t': 2, 'uint32_t': 4, 'int32_t': 4, 'uint64_t': 8}


def smu_struct(text, section, name):
    """The size and fields (offset, element type, count) of one structure of a FirmwarePspSmu tables section."""
    start = text.find('## `' + section + '`')
    if start < 0:
        fail('no section %s' % section)
    end = text.find('\n## ', start + 1)
    lines = text[start:end if end > 0 else len(text)].split('\n')
    for i, line in enumerate(lines):
        m = SMU_STRUCT_HEAD.match(line)
        if not m or m.group(1) != name:
            continue
        fields = {}
        for row in lines[i + 1:]:
            if row.startswith('#### '):
                break
            if not row.startswith('| 0x'):
                continue
            f = SMU_FIELD_ROW.match(row)
            if not f:
                fail('%s %s: bad row %r' % (section, name, row))
            fields[f.group(2)] = (int(f.group(1), 16), f.group(3), int(f.group(4) or '1'))
        return int(m.group(2)), fields
    fail('no structure %s in %s' % (name, section))


def atom_struct(text, name):
    lines = text.split('\n')
    for i, line in enumerate(lines):
        m = ATOM_STRUCT_HEAD.match(line)
        if not m or m.group(1) != name:
            continue
        size = None
        fields = {}
        for row in lines[i + 1:]:
            if row.startswith('#### '):
                break
            s = ATOM_SIZE.match(row)
            if s:
                size = int(s.group(1))
                continue
            if not row.startswith('| 0x'):
                continue
            f = ATOM_FIELD_ROW.match(row)
            if not f:
                fail('%s: bad row %r' % (name, row))
            fields[f.group(3)] = (int(f.group(1), 16), int(f.group(2)))
        if size is None:
            fail('%s: no size line' % name)
        return size, fields
    fail('no structure %s' % name)


def power_play_layouts():
    smu = read('FirmwarePspSmu.TablesSmu9to12.md')
    section = 'pm/swsmu/inc/pmfw_if/smu11_driver_if_sienna_cichlid.h'
    out = []
    for label, struct in (('SiennaCichlid', 'PPTable_t'), ('BeigeGoby', 'PPTable_beige_goby_t')):
        size, fields = smu_struct(smu, section, struct)
        for need in ('I2cControllers', 'BoardReserved', 'TemperatureLimit'):
            if need not in fields:
                fail('%s lacks %s' % (struct, need))
        board_off, board_type, board_count = fields['BoardReserved']
        temp_off, temp_type, temp_count = fields['TemperatureLimit']
        if temp_type != 'uint16_t' or board_type not in TYPE_BYTES:
            fail('%s: unexpected field types' % struct)
        out.append((label, struct, size, fields['I2cControllers'][0], board_off + TYPE_BYTES[board_type] * board_count, temp_off,
                    temp_count))
    atom = read('AtomBios.FirmwareTables.md')
    dsize, dfields = atom_struct(atom, 'atom_smc_dpm_info_v4_9')
    for need in ('I2cControllers', 'BoardReserved'):
        if need not in dfields:
            fail('atom_smc_dpm_info_v4_9 lacks %s' % need)
    dpm = (dsize, dfields['I2cControllers'][0], dfields['BoardReserved'][0] + dfields['BoardReserved'][1])
    return out, dpm


def emit_power_play(layouts, dpm):
    lines = [LICENSE, '',
             '// Generated by generate_tables.py from docs/Hardware/AMD/FirmwarePspSmu.TablesSmu9to12.md (smu11_driver_if_sienna_cichlid.h) and',
             '// docs/Hardware/AMD/AtomBios.FirmwareTables.md (atom_smc_dpm_info_v4_9). Do not edit.',
             '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_navi2x::pplayout {', '',
             '// One PPTable layout: its size, the board section [board_begin, board_end) that smc_dpm_info overlays (I2cControllers up to the',
             '// end of BoardReserved), and TemperatureLimit (uint16_t[temperature_count], degrees C).',
             'struct PpTableLayout {', '  const char* name;', '  uint32_t bytes;', '  uint32_t board_begin;', '  uint32_t board_end;',
             '  uint32_t temperature_limit;', '  uint32_t temperature_count;', '};', '']
    for label, struct, size, begin, end, temp, count in layouts:
        lines.append('inline constexpr PpTableLayout k%s{"%s", 0x%X, 0x%X, 0x%X, 0x%X, %d};' % (label, struct, size, begin, end, temp, count))
    lines += ['', '// atom_smc_dpm_info_v4_9: its size and its board section [I2cControllers, end of BoardReserved).',
              'inline constexpr uint32_t kSmcDpmInfoV49Bytes = 0x%X;' % dpm[0],
              'inline constexpr uint32_t kSmcDpmInfoV49BoardBegin = 0x%X;' % dpm[1],
              'inline constexpr uint32_t kSmcDpmInfoV49BoardEnd = 0x%X;' % dpm[2], '']
    for label, struct, size, begin, end, temp, count in layouts:
        lines.append('static_assert(k%s.board_end - k%s.board_begin == kSmcDpmInfoV49BoardEnd - kSmcDpmInfoV49BoardBegin, '
                     '"the board sections must match");' % (label, label))
    lines += ['', '}  // namespace hardware::amd_navi2x::pplayout', '']
    return '\n'.join(lines)


# ---------------------------------------------------------------------------------------------------------------------------------------
# The display registers of 9.1 (the pre-OS frame buffer), from DisplayCore.RegistersDcn30.md and DisplayCore.RegistersDcn31.md
# ---------------------------------------------------------------------------------------------------------------------------------------
# (register, field) pairs: D1VGA_CONTROL.D1VGA_MODE_ENABLE, the primary pipe's viewport height and surface pitch.
SCANOUT_REGISTERS = [
    ('D{n}VGA_CONTROL', 'D1VGA_MODE_ENABLE', 'D1VgaControl', 1),
    ('HUBP{n}_DCSURF_PRI_VIEWPORT_DIMENSION', 'PRI_VIEWPORT_HEIGHT', 'Hubp0PriViewportDimension', 0),
    ('HUBPREQ{n}_DCSURF_SURFACE_PITCH', 'PITCH', 'Hubpreq0SurfacePitch', 0),
]
# The companion sections: the full table of each family's reference version, then the diff sections of the other versions of GC 10.3.
SCANOUT_SECTIONS = [
    ('DisplayCore.RegistersDcn30.md', '## DCN 3.0 (Sienna Cichlid, Navy Flounder)',
     ['## DCN 3.0.1 (Van Gogh)', '## DCN 3.0.2 (Dimgrey Cavefish)', '## DCN 3.0.3 (Beige Goby)']),
    ('DisplayCore.RegistersDcn31.md', '## DCN 3.1.2, 3.1.3 (Yellow Carp)', ['## DCN 3.1.5 (GC 10.3.6)', '## DCN 3.1.6 (GC 10.3.7)']),
]
DISPLAY_ROW = re.compile(r'^\| ([\w{}]+) \| (\d) \| ([^|]+) \| ([^|]*) \| (.*) \|$')


def display_offset(spec, instance, where):
    spec = spec.strip()
    m = re.match(r'^(0x[0-9A-Fa-f]+)( \+ n\*0x[0-9A-Fa-f]+)?$', spec)
    if m:
        stride = int(m.group(2).split('*')[1], 16) if m.group(2) else 0
        return int(m.group(1), 16) + stride * instance
    for part in spec.split():
        m = re.match(r'^(\d+):(0x[0-9A-Fa-f]+)$', part)
        if not m:
            fail('%s: bad offset "%s"' % (where, spec))
        if int(m.group(1)) == instance:
            return int(m.group(2), 16)
    fail('%s: no instance %d in "%s"' % (where, instance, spec))


def scanout_registers():
    out = None
    for name, reference, diffs in SCANOUT_SECTIONS:
        text = read(name)
        lines = text.split('\n')
        heads = [i for i, l in enumerate(lines) if l.startswith('## ')]

        def section(title):
            starts = [i for i in heads if lines[i].startswith(title)]
            if len(starts) != 1:
                fail('%s: section "%s" not found once' % (name, title))
            start = starts[0]
            end = min([i for i in heads if i > start] + [len(lines)])
            return lines[start + 1:end]

        found = {}
        for line in section(reference):
            m = DISPLAY_ROW.match(line)
            if not m:
                continue
            for reg, field, label, instance in SCANOUT_REGISTERS:
                if m.group(1) != reg:
                    continue
                if label in found:
                    fail('%s: %s listed twice' % (name, reg))
                fm = re.search(re.escape(field) + r'\[(\d+)(?::(\d+))?\]', m.group(5))
                if not fm:
                    fail('%s: %s has no field %s' % (name, reg, field))
                hi = int(fm.group(1))
                lo = int(fm.group(2)) if fm.group(2) else hi
                found[label] = (int(m.group(2)), display_offset(m.group(3), instance, name + ' ' + reg), lo, hi - lo + 1)
        if len(found) != len(SCANOUT_REGISTERS):
            fail('%s: missing %s' % (name, [l for _, _, l, _ in SCANOUT_REGISTERS if l not in found]))
        # A diff section that lists one of them must give the same place and fields ("(same)").
        for title in diffs:
            for line in section(title):
                m = DISPLAY_ROW.match(line)
                if not m:
                    continue
                for reg, field, label, instance in SCANOUT_REGISTERS:
                    if m.group(1) != reg:
                        continue
                    seg, offset, _, _ = found[label]
                    if int(m.group(2)) != seg or display_offset(m.group(3), instance, title) != offset or m.group(5).strip() != '(same)':
                        fail('%s %s: %s changed; the unit takes one layout for every GC 10.3 display' % (name, title, reg))
        if out is None:
            out = found
        elif out != found:
            fail('%s: the DCN 3.1 registers differ from DCN 3.0; the unit takes one layout' % name)
    return out


def emit_scanout(regs):
    lines = [LICENSE, '',
             '// Generated by generate_tables.py from docs/Hardware/AMD/DisplayCore.RegistersDcn30.md and DisplayCore.RegistersDcn31.md (the',
             '// same places on DCN 3.0, 3.0.1, 3.0.2, 3.0.3, 3.1.2/3.1.3, 3.1.5 and 3.1.6; the script checks every diff section). Do not edit.',
             '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_navi2x::dcn {', '',
             '// A display register: its segment of the display IP (DisplayCore.md 4), its dword offset there, and the one field 9.1 reads.',
             'struct DisplayReg {', '  uint8_t segment;', '  uint32_t offset;', '  uint8_t field_shift;', '  uint8_t field_bits;',
             '  constexpr uint32_t take(uint32_t value) const { return (value >> field_shift) & ((1u << field_bits) - 1u); }', '};', '']
    for _, field, label, instance in SCANOUT_REGISTERS:
        seg, offset, lo, bits = regs[label]
        lines.append('inline constexpr DisplayReg k%s{%d, 0x%04X, %d, %d};   // field %s' % (label, seg, offset, lo, bits, field))
    lines += ['', '}  // namespace hardware::amd_navi2x::dcn', '']
    return '\n'.join(lines)


def main():
    opcodes_cp, gfx_mqd, compute_mqd = cp_packets()
    with open(os.path.join(here, 'AmdNavi2xCpPackets.hpp'), 'w', encoding='utf-8') as f:
        f.write(emit_cp(opcodes_cp, gfx_mqd, compute_mqd))
    print('PM4 opcodes %d, graphics MQD words %d, compute MQD words %d' % (len(opcodes_cp), len(gfx_mqd), len(compute_mqd)))
    opcodes, gcr, packets, order, mqd = sdma_packets()
    sdma_text, sdma_fields = emit_sdma(opcodes, gcr, packets, order, mqd)
    with open(os.path.join(here, 'AmdNavi2xSdmaPackets.hpp'), 'w', encoding='utf-8') as f:
        f.write(sdma_text)
    print('SDMA packets %d (%d fields), opcodes %d, MQD words %d' % (len(order), sdma_fields, len(opcodes), len(mqd)))
    blocks, bases = kernel_registers()
    text, total = emit_registers(blocks, bases)
    with open(os.path.join(here, 'AmdNavi2xRegisters.hpp'), 'w', encoding='utf-8') as f:
        f.write(text)
    fixed, seen = pci_ids()
    tables, declared = golden()
    extents, flat, cleaner = clear_state()
    with open(os.path.join(here, 'AmdNavi2xTables.hpp'), 'w', encoding='utf-8') as f:
        f.write(emit_tables(fixed, seen, product_names(), tables, declared, extents, flat, cleaner))
    print('registers %d, PCI IDs %d (+%d seen), golden tables %d, clear-state values %d, cleaner words %d'
          % (total, len(fixed), len(seen), len(tables), len(flat), len(cleaner)))
    pregs, enums = pipe_registers()
    ptext, pfields = emit_pipe(pregs, enums)
    with open(os.path.join(here, 'AmdNavi2xPipeRegisters.hpp'), 'w', encoding='utf-8') as f:
        f.write(ptext)
    print('pipeline registers %d (%d fields), enumerations %d' % (len(pregs), pfields, len(enums)))
    layouts, dpm = power_play_layouts()
    with open(os.path.join(here, 'AmdNavi2xPowerPlayLayouts.hpp'), 'w', encoding='utf-8') as f:
        f.write(emit_power_play(layouts, dpm))
    print('power-play layouts %d, smc_dpm_info board section %d bytes' % (len(layouts), dpm[2] - dpm[1]))
    scanout = scanout_registers()
    with open(os.path.join(here, 'AmdNavi2xDisplayRegisters.hpp'), 'w', encoding='utf-8') as f:
        f.write(emit_scanout(scanout))
    print('display registers %d' % len(scanout))


if __name__ == '__main__':
    main()

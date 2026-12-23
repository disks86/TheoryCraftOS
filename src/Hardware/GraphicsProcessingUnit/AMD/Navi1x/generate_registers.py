#!/usr/bin/env python3
# Writes AmdNavi1xRegisters.hpp from docs/Hardware/AMD/Navi1x.KernelRegisters.md, AmdNavi1xGoldenTables.hpp from
# docs/Hardware/AMD/Navi1x.GoldenRegisters.md, and AmdNavi1xStructures.hpp (the dword layout of the MQDs and the context metadata) from
# docs/Hardware/AMD/Navi1x.Structures.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Navi1x/generate_registers.py
# The two headers are generated so that they cannot drift from the documents: change a document and generate again; do not edit the
# headers by hand.
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'AMD')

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
    return ''.join(p[:1].upper() + p[1:].lower() for p in name.split('_') if p)


# --- Kernel registers ---------------------------------------------------------------------------------------------------------------

# Section heading (start) -> C++ namespace.
BLOCKS = [
    ('Graphics core', 'gc'),
    ('Multimedia hub', 'mmhub'),
    ('Interrupt handler', 'osssys'),
    ('Bus interface', 'nbio'),
    ('Address translation hub', 'athub'),
    ('Host data path', 'hdp'),
    ('SMU I/O', 'smuio'),
    ('Platform security', 'mp'),
    ('Thermal', 'thm'),
]


def parse_kernel_registers():
    text = open(os.path.join(DOCS, 'Navi1x.KernelRegisters.md')).read()
    blocks = []
    current = None
    for line in text.splitlines():
        if line.startswith('## '):
            heading = line[3:].strip()
            current = None
            for start, ns in BLOCKS:
                if heading.startswith(start):
                    current = {'ns': ns, 'heading': heading, 'bases': [], 'regs': []}
                    blocks.append(current)
            continue
        if current is None:
            continue
        m = re.match(r'Segment bases \(dword index\): (.*)\.$', line)
        if m:
            for part in m.group(1).split(','):
                mm = re.match(r'\s*seg (\d+) = (0x[0-9A-Fa-f]+)', part)
                assert mm, part
                assert int(mm.group(1)) == len(current['bases'])
                current['bases'].append(int(mm.group(2), 16))
            continue
        m = re.match(r'\| (\d):(0x[0-9A-F]+) \| (0x[0-9A-F]+) \| (\w+) \| (.*) \|$', line)
        if not m:
            continue
        seg, idx, mmio, name, fields = int(m.group(1)), int(m.group(2), 16), int(m.group(3), 16), m.group(4), m.group(5)
        assert mmio == 4 * (current['bases'][seg] + idx), (name, hex(mmio))
        parsed = []
        for fm in re.finditer(r'`(\w+)` \[(\d+)(?::(\d+))?\]', fields):
            hi = int(fm.group(2))
            lo = int(fm.group(3)) if fm.group(3) is not None else hi
            assert 0 <= lo <= hi <= 31, (name, fm.group(0))
            parsed.append((fm.group(1), lo, hi - lo + 1))
        current['regs'].append((seg, idx, mmio, name, parsed))
    assert len(blocks) == len(BLOCKS), [b['heading'] for b in blocks]
    return blocks


def write_registers(blocks):
    out = [LICENSE, '',
           '// The privileged registers of Navi 10, 12, 14 and Cyan Skillfish that the kernel-side bring-up touches: every register and field of',
           '// docs/Hardware/AMD/Navi1x.KernelRegisters.md, per IP block. Generated from that table by generate_registers.py beside this file; do',
           '// not edit this file.',
           '//',
           '// Each register is its MMIO byte offset in the register BAR (BAR 5), that is 4 * (segment base + index); `kName_Field` is a field as',
           '// {shift, bits}. Whole-register fields ([31:0]) and RESERVED fields are left out. `kSegmentBases` are the block\'s segment bases',
           '// (dword indices) as the table gives them; registers of a segment above the BAR are reached through the PCIE pair.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/Driver/RegisterSpace.hpp"',
           '',
           'namespace hardware::amd_navi1x::reg {',
           '',
           'using Field = driver::RegisterField;',
           '']
    total = 0
    for block in blocks:
        out.append('// --- %s' % block['heading'])
        out.append('namespace %s {' % block['ns'])
        out.append('inline constexpr uint32_t kSegmentBases[] = {%s};' % ', '.join('0x%X' % b for b in block['bases']))
        used = 0
        for seg, _, _, _, _ in block['regs']:
            used |= 1 << seg
        out.append('inline constexpr uint32_t kUsedSegments = 0x%X;   // bit s: a register of this table lies in segment s' % used)
        seen = set()
        for seg, idx, mmio, name, fields in block['regs']:
            pn = pascal(name)
            assert pn not in seen, name
            seen.add(pn)
            out.append('inline constexpr uint32_t k%s = 0x%05X;   // %d:0x%04X' % (pn, mmio, seg, idx))
            fseen = set()
            for fname, lo, bits in fields:
                if fname.startswith('RESERVED') or bits == 32:
                    continue
                fp = pascal(fname)
                if fp in fseen:
                    continue
                fseen.add(fp)
                out.append('inline constexpr Field k%s_%s{%d, %d};' % (pn, fp, lo, bits))
            total += 1
        out.append('}  // namespace %s' % block['ns'])
        out.append('')
    out.append('inline constexpr uint32_t kRegisterCount = %d;   // registers in Navi1x.KernelRegisters.md' % total)
    out.append('')
    out.append('}  // namespace hardware::amd_navi1x::reg')
    out.append('')
    open(os.path.join(HERE, 'AmdNavi1xRegisters.hpp'), 'w').write('\n'.join(out))
    return total


# --- Golden settings ------------------------------------------------------------------------------------------------------------------

# Registers that 7.4 says are written inside RLC safe mode.
SAFE_MODE = {'PA_SC_BINNER_EVENT_CNTL_3', 'PA_SC_ENHANCE', 'PA_SC_ENHANCE_1', 'SH_MEM_CONFIG'}


def parse_golden():
    text = open(os.path.join(DOCS, 'Navi1x.GoldenRegisters.md')).read()
    tables = []      # (name, kind, rows)
    extents = []     # (number, first dword, first index, count)
    defaults = {}    # extent -> [(index, value, name)]
    cur = None
    mode = None
    for line in text.splitlines():
        m = re.match(r'### `golden_settings_(\w+)`', line)
        if m:
            cur = {'name': m.group(1), 'rows': [], 'spm': 'rlc_spm' in m.group(1)}
            tables.append(cur)
            mode = 'golden'
            continue
        m = re.match(r'### Extent (\d+): non-zero defaults', line)
        if m:
            cur = None
            mode = ('extent', int(m.group(1)))
            defaults[int(m.group(1))] = []
            continue
        if line.startswith('## Clear-state'):
            mode = 'extents'
            cur = None
            continue
        if mode == 'golden' and cur is not None:
            if cur['spm']:
                mm = re.match(r'\| (0x[0-9A-F]{6}) \| (GLB pair|SE pair|(\w+) \((0x[0-9A-F]+)\)) \| (?:mask )?(0x[0-9A-F]+) \| (0x[0-9A-F]+) \|$', line)
                if mm:
                    index = int(mm.group(1), 16)
                    assert index < (1 << 24)
                    if mm.group(2) == 'GLB pair':
                        cur['rows'].append(('kGlbPair', index, 0, int(mm.group(5), 16), int(mm.group(6), 16), 'GLB'))
                    elif mm.group(2) == 'SE pair':
                        cur['rows'].append(('kSePair', index, 0, int(mm.group(5), 16), int(mm.group(6), 16), 'SE'))
                    else:
                        cur['rows'].append(('kMasked', index, int(mm.group(4), 16), int(mm.group(5), 16), int(mm.group(6), 16), mm.group(3)))
            else:
                mm = re.match(r'\| (0x[0-9A-F]{5}) \| (\w+) \| (0x[0-9A-F]{8}) \| (0x[0-9A-F]{8}) \|$', line)
                if mm:
                    cur['rows'].append((int(mm.group(1), 16), mm.group(2), int(mm.group(3), 16), int(mm.group(4), 16)))
            continue
        if mode == 'extents':
            mm = re.match(r'\| (\d+) \| (0x[0-9A-F]+) \| (0x[0-9A-F]+) \| (\d+) \|$', line)
            if mm:
                extents.append((int(mm.group(1)), int(mm.group(2), 16), int(mm.group(3), 16), int(mm.group(4))))
            continue
        if isinstance(mode, tuple):
            mm = re.match(r'\| (0x[0-9A-F]{3}) \| (0x[0-9A-F]{5}) \| (\w+) \| (0x[0-9A-F]{8}) \|$', line)
            if mm:
                index = int(mm.group(1), 16)
                assert int(mm.group(2), 16) == 0x28000 + 4 * index
                defaults[mode[1]].append((index, int(mm.group(4), 16), mm.group(3)))
    return tables, extents, defaults


def write_golden(tables, extents, defaults):
    out = [LICENSE, '',
           '// The golden register settings, the RLC SPM sample-delay tables and the clear-state context defaults of Navi 10, 12, 14 and Cyan',
           '// Skillfish: every row of docs/Hardware/AMD/Navi1x.GoldenRegisters.md. Generated from that file by generate_registers.py beside',
           '// this file; do not edit this file. Which tables apply to which chip is in AmdNavi1xGolden.cpp (Navi1x.md 7.4).',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::amd_navi1x::golden {',
           '',
           '// One golden row: new = (old & ~mask) | (value & mask), written without a read when the mask is all-ones. `safe_mode`: one of the',
           '// registers 7.4 writes inside RLC safe mode.',
           'struct Entry {',
           '  uint32_t mmio;',
           '  uint32_t mask;',
           '  uint32_t value;',
           '  bool safe_mode;',
           '};',
           '',
           '// One row of an SPM sample-delay table. GRBM_GFX_INDEX bits 23:0 are set to `gfx_index` before each register write. A pair row',
           '// writes `address` to the pair\'s address register and `data` to its data register; a masked row is a masked write of `mmio`.',
           'enum class SpmTarget : uint8_t { kGlbPair, kSePair, kMasked };',
           'struct SpmEntry {',
           '  SpmTarget target;',
           '  uint32_t gfx_index;',
           '  uint32_t mmio;      // kMasked only',
           '  uint32_t address;   // the pair\'s address, or the mask of a masked row',
           '  uint32_t data;',
           '};',
           '',
           '// A table: `first` and `count` rows of kEntries (or of kSpmEntries when `spm`).',
           'struct Table {',
           '  const char* name;',
           '  uint32_t first;',
           '  uint32_t count;',
           '  bool spm;',
           '};',
           '']
    entries = []
    spm = []
    table_rows = []
    for t in tables:
        if t['spm']:
            table_rows.append((t['name'], len(spm), len(t['rows']), True))
            spm.extend(t['rows'])
        else:
            table_rows.append((t['name'], len(entries), len(t['rows']), False))
            entries.extend(t['rows'])
    out.append('inline constexpr Entry kEntries[] = {')
    for mmio, name, mask, value in entries:
        out.append('    {0x%05X, 0x%08X, 0x%08X, %s},   // %s' % (mmio, mask, value, 'true' if name in SAFE_MODE else 'false', name))
    out.append('};')
    out.append('inline constexpr SpmEntry kSpmEntries[] = {')
    for target, index, mmio, address, data, name in spm:
        out.append('    {SpmTarget::%s, 0x%06X, 0x%05X, 0x%08X, 0x%08X},   // %s' % (target, index, mmio, address, data, name))
    out.append('};')
    out.append('')
    out.append('enum class TableId : uint8_t {')
    for name, first, count, is_spm in table_rows:
        out.append('  k%s,' % pascal(name))
    out.append('};')
    out.append('inline constexpr Table kTables[] = {')
    for name, first, count, is_spm in table_rows:
        out.append('    {"%s", %d, %d, %s},' % (name, first, count, 'true' if is_spm else 'false'))
    out.append('};')
    out.append('inline constexpr uint32_t kTableCount = %d;' % len(table_rows))
    out.append('')
    out.append('// The SPM pairs: address and data registers (MMIO bytes).')
    out.append('inline constexpr uint32_t kSpmGlbAddress = 0x37240, kSpmGlbData = 0x37244, kSpmSeAddress = 0x37248, kSpmSeData = 0x3724C;')
    out.append('')
    out.append('// The clear-state extents: each is one SET_CONTEXT_REG packet of `count` registers from context index `first_index`; every register')
    out.append('// of an extent is 0 except the non-zero defaults of kClearStateDefaults with that extent number.')
    out.append('struct Extent {')
    out.append('  uint32_t first_dword;   // the first register as a dword index (0xA000 + first_index)')
    out.append('  uint16_t first_index;')
    out.append('  uint16_t count;')
    out.append('};')
    out.append('struct ContextDefault {')
    out.append('  uint8_t extent;   // 0-based')
    out.append('  uint16_t index;   // context register index')
    out.append('  uint32_t value;')
    out.append('};')
    out.append('inline constexpr Extent kExtents[] = {')
    total = 0
    for number, first_dword, first_index, count in extents:
        assert first_dword == 0xA000 + first_index
        out.append('    {0x%04X, 0x%03X, %d},' % (first_dword, first_index, count))
        total += count
    out.append('};')
    out.append('inline constexpr ContextDefault kClearStateDefaults[] = {')
    ndef = 0
    for number, first_dword, first_index, count in extents:
        for index, value, name in defaults.get(number, []):
            assert first_index <= index < first_index + count, (number, hex(index))
            out.append('    {%d, 0x%03X, 0x%08X},   // %s' % (number - 1, index, value, name))
            ndef += 1
    out.append('};')
    out.append('inline constexpr uint32_t kExtentCount = %d;' % len(extents))
    out.append('inline constexpr uint32_t kClearStateRegisters = %d;   // registers over all extents' % total)
    out.append('')
    out.append('}  // namespace hardware::amd_navi1x::golden')
    out.append('')
    open(os.path.join(HERE, 'AmdNavi1xGoldenTables.hpp'), 'w').write('\n'.join(out))
    return len(entries), len(spm), len(table_rows), len(extents), ndef


# --- Structures -----------------------------------------------------------------------------------------------------------------------

# Structure name in the companion -> C++ namespace.
STRUCTURES = [
    ('v10_gfx_mqd', 'gfx_mqd'),
    ('v10_sdma_mqd', 'sdma_mqd'),
    ('v10_compute_mqd', 'compute_mqd'),
    ('v10_ce_ib_state', 'ce_ib_state'),
    ('v10_de_ib_state', 'de_ib_state'),
    ('v10_gfx_meta_data', 'gfx_meta_data'),
]


def field_name(name):
    # snake_case with camel-case pieces (ce_ibOffset_ib1, DeIbBaseAddrLo): each piece capitalised, inner capitals kept.
    return 'k' + ''.join(p[:1].upper() + p[1:] for p in name.split('_') if p)


def parse_structures():
    text = open(os.path.join(DOCS, 'Navi1x.Structures.md')).read()
    found = {}
    current = None
    for line in text.splitlines():
        m = re.match(r'^### .*\(`(v10_[a-z_]+)`\)', line)
        if m:
            current = m.group(1)
            found[current] = {'size': None, 'fields': []}
            continue
        if line.startswith('## ') or line.startswith('### '):
            current = None
            continue
        if current is None:
            continue
        m = re.match(r'^Size: (\d+) dwords', line)
        if m:
            found[current]['size'] = int(m.group(1))
            continue
        m = re.match(r'^\| (\d+)(?:-(\d+))? \| ([A-Za-z0-9_]+)( \(embedded `(v10_[a-z_]+)`\))? \|$', line)
        if not m:
            continue
        first = int(m.group(1))
        last = int(m.group(2)) if m.group(2) else first
        name = m.group(3)
        if name == 'reserved':
            continue
        found[current]['fields'].append((first, last, name, m.group(5)))
    for struct, _ in STRUCTURES:
        info = found.get(struct)
        assert info and info['size'], 'structure %s missing in the companion' % struct
        names = set()
        end = 0
        for first, last, name, _ in info['fields']:
            assert first >= end, '%s: %s overlaps the field before it' % (struct, name)
            assert last < info['size'], '%s: %s lies outside the structure' % (struct, name)
            assert name not in names, '%s: %s twice' % (struct, name)
            names.add(name)
            end = last + 1
    return found


def write_structures(found):
    out = [LICENSE, '']
    out.append('// The dword layout of the Navi 1x memory queue descriptors and context metadata: every field of docs/Hardware/AMD/Navi1x.Structures.md')
    out.append('// ("Memory queue descriptors and context metadata"). Generated from that table by generate_registers.py beside this file; do not')
    out.append('// edit this file. Each field is its dword index in the structure; an embedded structure gives its first dword and its length.')
    out.append('#pragma once')
    out.append('#include <stdint.h>')
    out.append('')
    out.append('namespace hardware::amd_navi1x::layout {')
    total = 0
    for struct, space in STRUCTURES:
        info = found[struct]
        out.append('')
        out.append('// `%s`, %d dwords.' % (struct, info['size']))
        out.append('namespace %s {' % space)
        out.append('inline constexpr uint32_t kDwords = %d;' % info['size'])
        for first, last, name, embedded in info['fields']:
            if embedded:
                out.append('inline constexpr uint32_t %s = %d;   // embedded `%s`' % (field_name(name), first, embedded))
                out.append('inline constexpr uint32_t %sDwords = %d;' % (field_name(name), last - first + 1))
            elif last != first:
                out.append('inline constexpr uint32_t %s = %d;   // %d dwords' % (field_name(name), first, last - first + 1))
                out.append('inline constexpr uint32_t %sDwords = %d;' % (field_name(name), last - first + 1))
            else:
                out.append('inline constexpr uint32_t %s = %d;' % (field_name(name), first))
            total += 1
        out.append('}  // namespace %s' % space)
    out.append('')
    out.append('}  // namespace hardware::amd_navi1x::layout')
    out.append('')
    open(os.path.join(HERE, 'AmdNavi1xStructures.hpp'), 'w').write('\n'.join(out))
    return len(STRUCTURES), total


if __name__ == '__main__':
    count = write_registers(parse_kernel_registers())
    golden = write_golden(*parse_golden())
    structures = write_structures(parse_structures())
    print('AmdNavi1xRegisters.hpp: %d registers' % count)
    print('AmdNavi1xGoldenTables.hpp: %d golden rows, %d SPM rows, %d tables, %d extents, %d context defaults' % golden)
    print('AmdNavi1xStructures.hpp: %d structures, %d fields' % structures)

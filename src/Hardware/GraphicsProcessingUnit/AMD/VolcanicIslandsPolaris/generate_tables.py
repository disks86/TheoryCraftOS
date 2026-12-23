#!/usr/bin/env python3
# Writes AmdPolarisRegisters.hpp and AmdPolarisTables.hpp from the GFX8 hardware document and its generated companions:
#   docs/Hardware/AMD/VolcanicIslandsPolaris.KernelRegisters.md  -> registers, fields, interrupt sources, doorbells, CP structures
#   docs/Hardware/AMD/VolcanicIslandsPolaris.GoldenRegisters.md  -> golden-register, tile-mode and clear-state tables
#   docs/Hardware/AMD/VolcanicIslandsPolaris.md section 1.2       -> the PCI device IDs per chip
# Run from anywhere:  python3 -I src/Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/generate_tables.py
# The outputs are not to be edited by hand: change the documents and generate again.
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOC = os.path.join(REPO, 'docs', 'Hardware', 'AMD')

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


def read(name):
    with open(os.path.join(DOC, name), encoding='utf-8') as f:
        return f.read()


def pascal(name):
    parts = [p for p in re.split(r'[^A-Za-z0-9]+', name) if p]
    out = ''.join(p[:1].upper() + p[1:].lower() for p in parts)
    if out[:1].isdigit():
        out = 'N' + out
    return out


# ------------------------------------------------------------------------------------------------------------- kernel registers

def parse_kernel_registers():
    md = read('VolcanicIslandsPolaris.KernelRegisters.md')
    section = None
    registers = []        # (section, space, index, name, fields[(name, lo, bits)])
    extra_fields = []     # (register name, fields)
    sources = []          # (id, ext, name)
    doorbells = []        # (index, use)
    structs = {}          # name -> [(dw, member, count)]
    struct = None
    for line in md.splitlines():
        if line.startswith('## '):
            section = line[3:].strip()
            struct = None
            continue
        if line.startswith('### struct '):
            struct = line.split()[2]
            structs[struct] = []
            continue
        if section is None:
            continue
        num = section.split('.', 1)[0]
        if num.isdigit() and int(num) <= 12:
            m = re.match(r'^\| (mm|ix) (0x[0-9A-Fa-f]+) \| [^|]* \| `(\w+)` \|(?: [^|]* \|)? (.*)\|$', line)
            if m:
                fields = parse_fields(m.group(4))
                registers.append((int(num), m.group(1), int(m.group(2), 16), m.group(3), fields))
                continue
            m = re.match(r'^\| - \| - \| `(\w+)` \(extra fields\) \| [^|]* \| (.*)\|$', line)
            if m:
                extra_fields.append((m.group(1), parse_fields(m.group(2))))
                continue
        if section.startswith('13.'):
            m = re.match(r'^\| (\d+) \(0x[0-9A-F]+\) \| *(\d*) *\| `(\w+)` \|$', line)
            if m:
                sources.append((int(m.group(1)), m.group(2), m.group(3)))
            continue
        if section.startswith('14.'):
            m = re.match(r'^\| (0x[0-9A-F]+) \| (\w+) \|$', line)
            if m:
                doorbells.append((int(m.group(1), 16), m.group(2)))
            continue
        if section.startswith('15.') and struct:
            m = re.match(r'^\| (\d+) \| 0x[0-9A-F]+ \| `(\w+)`(.*)\|$', line)
            if m:
                count = 1
                mm = re.search(r'\[(\d+) dwords\]|\((\d+) dwords', m.group(3))
                if mm:
                    count = int(mm.group(1) or mm.group(2))
                structs[struct].append((int(m.group(1)), m.group(2), count))
    return registers, extra_fields, sources, doorbells, structs


def parse_fields(text):
    fields = []
    for f in text.split(';'):
        f = f.strip()
        if not f:
            continue
        m = re.match(r'^(\w+) \[(\d+)(?::(\d+))?\]$', f)
        assert m, f
        hi = int(m.group(2))
        lo = int(m.group(3)) if m.group(3) else hi
        fields.append((m.group(1), lo, hi - lo + 1))
    return fields


SECTION_NAMES = {1: 'GFX 8.0', 2: 'GMC 8.1', 3: 'OSS 3.0', 4: 'BIF 5.0', 5: 'BIF 5.1', 6: 'SMU 7.1.3', 7: 'GMC 8.2', 8: 'OSS 3.0.1',
                 9: 'DCE 10.0', 10: 'UVD 6.0', 11: 'SMU 8.0', 12: 'driver sources'}
SPACES = {('ix', 1): 'SQ indirect (SQ_IND_INDEX)', ('ix', 2): 'MC IO debug', ('ix', 4): 'PCIE indirect', ('ix', 6): 'SMC indirect',
          ('ix', 12): 'PCIE or SMC indirect'}


def emit_registers(registers, extra_fields, sources, doorbells, structs):
    out = [LICENSE, '',
           '// The system registers of GFX8 (Tonga, Fiji, Topaz, Carrizo, Stoney, Polaris, VegaM) as the kernel side uses them: every row of',
           '// docs/Hardware/AMD/VolcanicIslandsPolaris.KernelRegisters.md, written by generate_tables.py beside this file. Do not edit.',
           '//',
           '// `mm` registers are DWORD indices into the register BAR (byte offset = index * 4: use mm()). `ix` registers are indices in an',
           '// indirect space (the comment names it). Fields are driver::RegisterField {shift, bits}. Interrupt source IDs (kSrc*), the',
           '// doorbell slots (kDoorbell*) and the word offsets of the CP structures (vi_mqd and friends) follow the registers.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::amd_polaris::reg {', '', 'using Field = driver::RegisterField;', '',
           '// Byte offset of an mm register in the register BAR.',
           'constexpr uint64_t mm(uint32_t index) { return uint64_t{index} * 4; }', '']
    seen = {}
    fields_of = {}
    for sec, space, index, name, fields in registers:
        fields_of.setdefault(name, [])
        for f in fields:
            if f not in fields_of[name]:
                fields_of[name].append(f)
    for name, fields in extra_fields:
        fields_of.setdefault(name, [])
        for f in fields:
            if f not in fields_of[name]:
                fields_of[name].append(f)
    current = None
    count = 0
    for sec, space, index, name, fields in registers:
        if name in seen:
            assert seen[name] == index, name
            continue
        seen[name] = index
        if sec != current:
            out.append('')
            out.append('// --- %d. %s' % (sec, SECTION_NAMES[sec]))
            current = sec
        p = pascal(name)
        note = '' if space == 'mm' else '   // %s' % SPACES.get((space, sec), 'indirect')
        out.append('inline constexpr uint32_t k%s = 0x%X;%s' % (p, index, note))
        count += 1
        names = set()
        for fname, lo, bits in fields_of[name]:
            fp = pascal(fname)
            if fp in names:
                continue
            names.add(fp)
            out.append('inline constexpr Field k%s_%s{%d, %d};' % (p, fp, lo, bits))
    # Extra fields of registers named only there (CG_ACLK_CNTL, PCIE_LC_CNTL6, PCIE_LINK_CAP, RLC_GPR_REG2) or already emitted.
    out.append('')
    out.append('// --- fields the driver sources define for registers (section 12 "extra fields")')
    for name, fields in extra_fields:
        if name in seen:
            continue
        p = pascal(name)
        for fname, lo, bits in fields:
            out.append('inline constexpr Field k%s_%s{%d, %d};' % (p, pascal(fname), lo, bits))
    out.append('')
    out.append('// --- 13. interrupt source IDs (IH entry dword 0 bits 7:0); Ext is the extended ID in the source data where IDs are shared')
    sn = set()
    for sid, ext, name in sources:
        p = pascal(name)
        if p in sn:
            continue
        sn.add(p)
        out.append('inline constexpr uint32_t kSrc%s = %d;%s' % (p, sid, ('   // ext %s' % ext) if ext not in ('', '0') else ''))
    out.append('')
    out.append('// --- 14. doorbell slots (32-bit slots of the doorbell BAR, byte offset = index * 4)')
    for index, use in doorbells:
        out.append('inline constexpr uint32_t kDoorbell%s = 0x%X;' % (pascal(use), index))
    out.append('')
    out.append('// --- 15. CP structures (vi_structs.h): dword offsets of the members')
    for sname, members in structs.items():
        out.append('namespace %s {' % sname)
        last = 0
        for dw, member, cnt in members:
            out.append('inline constexpr uint32_t k%s = %d;%s' % (pascal(member), dw, ('   // %d dwords' % cnt) if cnt > 1 else ''))
            last = max(last, dw + cnt)
        out.append('inline constexpr uint32_t kDwords = %d;' % last)
        out.append('}  // namespace %s' % sname)
    out += ['', '}  // namespace hardware::amd_polaris::reg', '']
    return '\n'.join(out), count


# ------------------------------------------------------------------------------------------------------------- golden tables

def parse_golden(ix_names, field_masks):
    md = read('VolcanicIslandsPolaris.GoldenRegisters.md')
    section = None
    table = None
    tables = []   # (section number, name, entries)
    tile = {}     # group -> {'tile': {i: v}, 'macro': {i: v}, 'tile_skip': [], 'macro_skip': []}
    group = None
    mode = None
    clear = []    # (start index, count, {index: value})
    extent = None
    for line in md.splitlines():
        if line.startswith('## '):
            section = int(line[3:].split('.')[0])
            table = None
            continue
        if line.startswith('### '):
            title = line[4:].strip()
            if section <= 6:
                m = re.match(r'^(\w+) \((\d+) entries\)$', title)
                assert m, title
                table = (section, m.group(1), int(m.group(2)), [])
                tables.append(table)
            elif section == 7:
                group = title.split(' (')[0]
                tile[group] = {'tile': {}, 'macro': {}, 'tile_skip': [], 'macro_skip': []}
                mode = None
            elif section == 8:
                m = re.match(r'^Extent at index (0x[0-9A-F]+) \(byte 0x[0-9A-F]+\), (\d+) registers$', title)
                assert m, title
                extent = (int(m.group(1), 16), int(m.group(2)), {})
                clear.append(extent)
            continue
        if section is None:
            continue
        if section <= 6 and table:
            m = re.match(r'^\| `(\w+)` \| mm (0x[0-9A-Fa-f]+) \| (0x[0-9A-Fa-f]+|\w+__\w+_MASK) \| (0x[0-9A-Fa-f]+|ix\w+) \|$', line)
            if m:
                value = m.group(4)
                # A value written as an indirect register's name (ixPCIE_CNTL2) is that register's index (the PCIE_INDEX/SMC index write).
                value = ix_names[value[2:]] if value.startswith('ix') else int(value, 16)
                mask = m.group(3)
                # A mask written as a field mask name (MC_RD_GRP_OTH__UVD_MASK) is that field's mask from the register companion.
                mask = field_masks[mask] if mask.endswith('_MASK') else int(mask, 16)
                table[3].append((m.group(1), int(m.group(2), 16), mask, value))
        elif section == 7 and group:
            if line.startswith('| GB_TILE_MODE |'):
                mode = 'tile'
            elif line.startswith('| GB_MACROTILE_MODE |'):
                mode = 'macro'
            m = re.match(r'^\| (\d+) \| (0x[0-9A-F]+) \|', line)
            if m and mode:
                tile[group][mode][int(m.group(1))] = int(m.group(2), 16)
            m = re.match(r'^Not written: (.*)\.$', line)
            if m:
                skip = [] if m.group(1) == 'none' else [int(x) for x in m.group(1).split(',')]
                tile[group][mode + '_skip'] = skip
        elif section == 8 and extent:
            m = re.match(r'^\| (0x[0-9A-F]+) \| 0x[0-9A-F]+ \| `(\w+)` \| (0x[0-9a-fA-F]+) \|$', line)
            if m:
                extent[2][int(m.group(1), 16)] = int(m.group(3), 16)
    for t in tables:
        assert len(t[3]) == t[2], (t[1], len(t[3]), t[2])
    return tables, tile, clear


def parse_pci_ids():
    md = read('VolcanicIslandsPolaris.md')
    ids = []
    inside = False
    for line in md.splitlines():
        if line.startswith('### 1.2 PCI IDs'):
            inside = True
            continue
        if inside and line.startswith('### '):
            break
        if not inside:
            continue
        m = re.match(r'^\| ([A-Za-z0-9 ()]+?) \| ([0-9A-F ]+) \|$', line)
        if m:
            chip = m.group(1).split(' (')[0].strip()
            for d in m.group(2).split():
                ids.append((chip, int(d, 16)))
    return ids


CHIP_ENUM = {'Topaz': 'Topaz', 'Tonga': 'Tonga', 'Fiji': 'Fiji', 'Carrizo': 'Carrizo', 'Stoney': 'Stoney', 'Polaris 10': 'Polaris10',
             'Polaris 11': 'Polaris11', 'Polaris 12': 'Polaris12', 'VegaM': 'VegaM'}
SECTION_NS = {1: 'vi', 2: 'gfx', 3: 'gmc', 4: 'sdma', 5: 'sdma24', 6: 'xgpu'}
GROUP_NAME = {'TOPAZ': 'Topaz', 'FIJI, VEGAM': 'FijiVegaM', 'TONGA': 'Tonga', 'POLARIS11, POLARIS12': 'Polaris11', 'POLARIS10': 'Polaris10',
              'STONEY': 'Stoney', 'CARRIZO': 'Carrizo'}


def emit_tables(tables, tile, clear, ids):
    out = [LICENSE, '',
           '// The GFX8 tables: PCI IDs (VolcanicIslandsPolaris.md 1.2), the golden-register tables of vi.c, gfx_v8_0.c, gmc_v8_0.c,',
           '// sdma_v3_0.c, sdma_v2_4.c and mxgpu_vi.c, the tile-mode and macro-tile-mode tables per chip group and the clear-state',
           '// context defaults (VolcanicIslandsPolaris.GoldenRegisters.md). Written by generate_tables.py beside this file. Do not edit.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChipId.hpp"',
           '#include "Utility/ArrayView.hpp"', '',
           'namespace hardware::amd_polaris::tables {', '',
           '// One golden entry: if mask is 0xFFFFFFFF write value, else write (read & ~mask) | value (main document 6.7).',
           'struct GoldenEntry {', '  uint32_t reg, mask, value;', '};', '',
           'struct PciId {', '  uint16_t device;', '  Chip chip;', '};', '',
           'inline constexpr PciId kPciIds[] = {']
    for chip, dev in ids:
        out.append('    {0x%04X, Chip::%s},' % (dev, CHIP_ENUM[chip]))
    out.append('};')
    out.append('inline constexpr uint32_t kPciIdCount = %d;' % len(ids))
    out.append('')
    for sec, name, n, entries in tables:
        ns = SECTION_NS[sec]
        out.append('namespace %s {' % ns)
        out.append('inline constexpr GoldenEntry k%s[] = {' % pascal(name))
        for rname, idx, mask, value in entries:
            out.append('    {0x%X, 0x%08X, 0x%08X},   // %s' % (idx, mask, value, rname))
        out.append('};')
        out.append('}  // namespace %s' % ns)
    out.append('')
    out.append('// Tile tables: value per index; `tile_written` / `macro_written` say which indices the kernel writes (the rest are left as')
    out.append('// they are). Indices not listed in the document but written are written as 0.')
    out.append('struct TileTable {')
    out.append('  uint32_t tile[32];')
    out.append('  uint32_t macro[16];')
    out.append('  uint32_t tile_written;    // bit i: GB_TILE_MODEi is written')
    out.append('  uint16_t macro_written;   // bit i: GB_MACROTILE_MODEi is written')
    out.append('};')
    for group, t in tile.items():
        tw = 0xFFFFFFFF
        for i in t['tile_skip']:
            tw &= ~(1 << i)
        mw = 0xFFFF
        for i in t['macro_skip']:
            mw &= ~(1 << i)
        tv = ', '.join('0x%08X' % t['tile'].get(i, 0) for i in range(32))
        mv = ', '.join('0x%08X' % t['macro'].get(i, 0) for i in range(16))
        out.append('inline constexpr TileTable kTile%s = {{%s},' % (GROUP_NAME[group], tv))
        out.append('    {%s}, 0x%08X, 0x%04X};' % (mv, tw, mw))
    out.append('')
    out.append('// Clear-state context register defaults: one SET_CONTEXT_REG packet per extent; register index then the values.')
    out.append('struct ClearStateExtent {')
    out.append('  uint32_t first;        // dword index (context registers start at 0xA000)')
    out.append('  uint32_t offset;       // into kClearStateValues')
    out.append('  uint32_t count;')
    out.append('};')
    values = []
    ext_rows = []
    for start, count, nz in clear:
        ext_rows.append('    {0x%X, %d, %d},' % (start, len(values), count))
        for i in range(count):
            values.append(nz.get(start + i, 0))
    out.append('inline constexpr ClearStateExtent kClearStateExtents[] = {')
    out += ext_rows
    out.append('};')
    out.append('inline constexpr uint32_t kClearStateValueCount = %d;' % len(values))
    out.append('inline constexpr uint32_t kClearStateValues[] = {')
    for i in range(0, len(values), 8):
        out.append('    ' + ', '.join('0x%08X' % v for v in values[i:i + 8]) + ',')
    out.append('};')
    out += ['', '}  // namespace hardware::amd_polaris::tables', '']
    return '\n'.join(out), len(values)


def main():
    registers, extra, sources, doorbells, structs = parse_kernel_registers()
    text, count = emit_registers(registers, extra, sources, doorbells, structs)
    assert count > 2000, count
    assert len(sources) > 100, len(sources)
    assert structs['vi_mqd'] and structs['vi_sdma_mqd']
    with open(os.path.join(HERE, 'AmdPolarisRegisters.hpp'), 'w', encoding='utf-8') as f:
        f.write(text)
    ix_names = {name: index for sec, space, index, name, fields in registers if space == 'ix'}
    field_masks = {}
    for sec, space, index, name, fields in registers:
        for fname, lo, bits in fields:
            field_masks['%s__%s_MASK' % (name, fname)] = ((1 << bits) - 1) << lo
    tables, tile, clear = parse_golden(ix_names, field_masks)
    ids = parse_pci_ids()
    assert len(ids) == 58, len(ids)
    assert len(tile) == 7, list(tile)
    text, values = emit_tables(tables, tile, clear, ids)
    assert values == 885, values
    with open(os.path.join(HERE, 'AmdPolarisTables.hpp'), 'w', encoding='utf-8') as f:
        f.write(text)
    print('registers %d, sources %d, golden tables %d, PCI IDs %d, clear-state values %d' % (count, len(sources), len(tables), len(ids), values))


if __name__ == '__main__':
    main()

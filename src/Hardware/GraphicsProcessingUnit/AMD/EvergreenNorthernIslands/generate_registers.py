#!/usr/bin/env python3
# Writes the generated headers of the Evergreen / Northern Islands unit from the companions of docs/Hardware/AMD/EvergreenNorthernIslands.md:
#   AmdEvergreenRegisters.hpp  from EvergreenNorthernIslands.Registers.md (every register, field and constant of the eight sections)
#   AmdEvergreenTables.hpp     from EvergreenNorthernIslands.GoldenRegisters.md (golden sequences, MC I/O debug tables, RLC lists,
#                              default context state streams, RLC clear-state sections) and EvergreenNorthernIslands.Dpm.md section 5
#                              (the SMC interrupt-vector images)
#   AmdEvergreenStateRegisters.hpp from EvergreenNorthernIslands.StateRegisters.md (Mesa's 3D state registers, fields and packet
#                              constants: the rendering and compute state of section 11)
#   AmdEvergreenSafeRegisters.hpp from EvergreenNorthernIslands.CommandChecker.md section 6 (the safe-register lists of the
#                              relocation-path command checker, one per register set: Evergreen/BTC/Fusion and Cayman/Aruba)
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/generate_registers.py
# The tables are typed by nobody: change the document, generate again, never edit the outputs.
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
    parts = [p for p in re.split(r'[^0-9A-Za-z]+', name) if p]
    out = ''.join(p[:1].upper() + p[1:].lower() for p in parts)
    if out and out[0].isdigit():
        out = 'N' + out
    return out


def read(name):
    with open(os.path.join(DOCS, name), encoding='utf-8') as handle:
        return handle.read()


def number(text):
    text = text.strip().strip('`').strip()
    m = re.fullmatch(r'\((0x[0-9A-Fa-f]+|\d+) - (0x[0-9A-Fa-f]+|\d+)\)', text)
    if m:
        return int(m.group(1), 0) - int(m.group(2), 0)
    m = re.fullmatch(r'\((0x[0-9A-Fa-f]+|\d+) << (\d+)\)', text)
    if m:
        return int(m.group(1), 0) << int(m.group(2))
    if re.fullmatch(r'0x[0-9A-Fa-f]+|\d+', text):
        return int(text, 0)
    return None


# ---------------------------------------------------------------------------------------------------------------- registers
SECTIONS = {
    '1': ('eg', 'Evergreen core, PM4 and DMA packets, UVD, HDMI audio (evergreend.h): Cedar to Caicos and the Fusion chips'),
    '2': ('egd', 'Evergreen display controller (evergreen_reg.h)'),
    '3': ('ni', 'Cayman and Aruba core, PM4 and DMA packets (nid.h): these override section 1 for the Cayman path'),
    '4': ('nid', 'Northern Islands display additions (ni_reg.h)'),
    '5': ('btc', 'Barts/Turks/Caicos power management (btcd.h)'),
    '6': ('sumo', 'Sumo and Palm power management (sumod.h)'),
    '7': ('tn', 'Trinity and Richland power management (trinityd.h)'),
}


def split_fields(text):
    # Fields are separated by "; " outside backticks.
    out, cur, tick = [], '', False
    for ch in text:
        if ch == '`':
            tick = not tick
        if ch == ';' and not tick:
            out.append(cur.strip())
            cur = ''
            continue
        cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def parse_fields(text, name):
    # One row's "Fields and values" cell, in the notation of the companions' reading notes.
    fields = []
    for f in split_fields(text) if text else []:
        fm = re.fullmatch(r'(\w+) \[(\d+):(\d+)\]', f)
        if fm:
            hi, lo = int(fm.group(2)), int(fm.group(3))
            fields.append(('field', fm.group(1), lo, hi - lo + 1))
            continue
        fm = re.fullmatch(r'(\w+) \[(\d+)\]', f)
        if fm:
            fields.append(('field', fm.group(1), int(fm.group(2)), 1))
            continue
        fm = re.fullmatch(r'(\w+)\(\w+\) \[from (\d+)\]', f)
        if fm:
            fields.append(('shift', fm.group(1), int(fm.group(2)), 0))
            continue
        fm = re.fullmatch(r'(\w+) = (0x[0-9A-Fa-f]+|\d+)(?: \(at bit (\d+)\))?', f)
        if fm:
            fields.append(('const', fm.group(1), int(fm.group(2), 0), int(fm.group(3)) if fm.group(3) else -1))
            continue
        fm = re.fullmatch(r'(\w+) = `(.*)`', f)
        if fm:
            v = number(fm.group(2))
            if v is not None:
                fields.append(('const', fm.group(1), v, -1))
            continue   # a getter macro: not representable
        # A setter macro "NAME(x) = `(((unsigned)(x) & MASK) << SHIFT)`": a field of popcount(MASK) bits at SHIFT.
        fm = re.fullmatch(r'(\w+)\(\w+\) = `\(\(\(unsigned\)\(\w+\) & (0x[0-9A-Fa-f]+|\d+)\) << (\d+)\)`', f)
        if fm:
            mask = int(fm.group(2), 0)
            if mask and (mask & (mask + 1)) == 0:
                fields.append(('field', re.sub(r'^[A-Z]+_S_[0-9A-F]{6}_', '', fm.group(1)), int(fm.group(3)), bin(mask).count('1')))
            continue
        fm = re.fullmatch(r'(\w+)\(\w+\) = `.*`', f)
        if fm:
            continue
        raise SystemExit('unparsed field %r of %s' % (f, name))
    return fields


def registers():
    md = read('EvergreenNorthernIslands.Registers.md')
    section = None
    entries = {key: [] for key in SECTIONS}
    rows = 0
    for line in md.splitlines():
        m = re.match(r'## (\d)\. ', line)
        if m:
            section = m.group(1)
            continue
        if section not in SECTIONS or not line.startswith('| '):
            continue
        cells = [c.strip() for c in re.split(r'(?<!\\)\|', line)[1:-1]]
        if len(cells) != 3 or cells[0] in ('Offset', 'Block') or cells[0].startswith('---'):
            continue
        rows += 1
        name = cells[1].strip('`').strip()
        value = number(cells[0])
        if value is None or not re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', name):
            continue   # a function-like macro or an expression of other names: not representable as a constant
        fields = parse_fields(cells[2], name)
        entries[section].append((value, name, fields))
    assert rows > 1500, rows
    return entries


def emit_registers(entries):
    out = [LICENSE, '',
           '// Every register, field and constant of docs/Hardware/AMD/EvergreenNorthernIslands.Registers.md. Generated by generate_registers.py',
           '// beside this file: change the document and generate again; do not edit this file.',
           '//',
           '// One namespace per section of the companion, because the Cayman header (section 3) redefines many Evergreen registers:',
           '//   reg::eg   section 1 (evergreend.h)    reg::egd  section 2 (evergreen_reg.h)  reg::ni   section 3 (nid.h)',
           '//   reg::nid  section 4 (ni_reg.h)        reg::btc  section 5 (btcd.h)           reg::sumo section 6 (sumod.h)',
           '//   reg::tn   section 7 (trinityd.h)',
           '// A row becomes k<Name> (its offset or value). Its fields become k<Name>_<Field> as a RegisterField for "[hi:lo]" and "[n]",',
           '// k<Name>_<Field>Shift for "FIELD(x) [from n]" (the width is in the main document), and k<Name>_<Field> as a value for "FIELD = v".',
           '// Function-like macros of the headers (packet builders, getters) are not representable and are written by hand where they are used.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::amd_evergreen::reg {', '', 'using Field = driver::RegisterField;', '']
    total = 0
    for key in sorted(SECTIONS):
        ns, title = SECTIONS[key]
        out.append('// ---- Section %s: %s' % (key, title))
        out.append('namespace %s {' % ns)
        seen = {}
        for value, name, fields in entries[key]:
            pn = 'k' + pascal(name)
            if pn in seen:
                if seen[pn] == value:
                    continue
                n = 2
                while '%s_%d' % (pn, n) in seen:
                    n += 1
                pn = '%s_%d' % (pn, n)
            seen[pn] = value
            out.append('inline constexpr uint32_t %s = 0x%X;   // %s' % (pn, value, name))
            total += 1
            fseen = set()
            for kind, fname, a, b in fields:
                fp = '%s_%s' % (pn, pascal(fname))
                if kind == 'shift':
                    fp += 'Shift'
                if fp in fseen or fp in seen:
                    continue
                fseen.add(fp)
                if kind == 'field':
                    out.append('inline constexpr Field %s{%d, %d};' % (fp, a, b))
                elif kind == 'shift':
                    out.append('inline constexpr uint32_t %s = %d;' % (fp, a))
                else:
                    comment = '' if b < 0 else '   // at bit %d' % b
                    out.append('inline constexpr uint32_t %s = 0x%X;%s' % (fp, a, comment))
        out.append('}  // namespace %s' % ns)
        out.append('')
    # Section 8: the AFMT/HDMI block offsets (a table, not rows of a header).
    md = read('EvergreenNorthernIslands.Registers.md')
    blocks = re.findall(r'^\| (\d) \| (0x[0-9A-F]{4}) \| (0x[0-9A-F]+) \|$', md, re.M)
    assert len(blocks) == 6, blocks
    out.append('// ---- Section 8: the six AFMT/HDMI/DP register blocks, added to the block-0 offsets of section 1 (the CRTC offsets of 12.1).')
    out.append('inline constexpr uint32_t kAfmtBlockOffsets[6] = {%s};' % ', '.join(b[1] for b in blocks))
    out += ['', '}  // namespace hardware::amd_evergreen::reg', '']
    with open(os.path.join(HERE, 'AmdEvergreenRegisters.hpp'), 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    return total


# ---------------------------------------------------------------------------------------------------------------- tables
def tables():
    md = read('EvergreenNorthernIslands.GoldenRegisters.md')
    parts = re.split(r'^### `(\w+)` \((\d+) (entries|registers|dwords)\)$', md, flags=re.M)
    golden, lists, streams, clear = [], [], [], []
    for i in range(1, len(parts), 4):
        name, count, unit, body = parts[i], int(parts[i + 1]), parts[i + 2], parts[i + 3]
        body = body.split('\n## ')[0]
        if unit == 'entries':
            triples = []
            for line in body.splitlines():
                if not line.startswith('| 0x'):
                    continue
                cells = [c.strip() for c in line.strip('|').split('|')]
                for k in range(0, len(cells), 3):
                    if cells[k]:
                        triples.append((int(cells[k], 16), int(cells[k + 1], 16), int(cells[k + 2], 16)))
            assert len(triples) == count, (name, len(triples), count)
            golden.append((name, triples))
        elif unit == 'registers':
            regs = [int(x, 16) for x in re.findall(r'0x[0-9a-f]+', body)]
            assert len(regs) == count, (name, len(regs))
            lists.append((name, regs))
        elif name.endswith('_default_state'):
            words = []
            for line in body.splitlines():
                m = re.match(r'\| SET_CONTEXT_REG \| (0x[0-9a-f]+) \| ([0-9a-fx ]+) \|$', line)
                if not m:
                    assert not line.startswith('| SET') and not line.startswith('| PACKET'), line
                    continue
                start = int(m.group(1), 16)
                values = [int(v, 16) for v in m.group(2).split()]
                words.append((3 << 30) | ((len(values) + 1 - 1) << 16) | (0x69 << 8))
                words.append((start - 0x28000) >> 2)
                words += values
            assert len(words) == count, (name, len(words), count)
            streams.append((name, words))
        else:
            raise SystemExit('unknown table ' + name)
    # Clear-state sections (section 5): tables without the ### count suffix.
    for name in ('evergreen_cs_data', 'cayman_cs_data'):
        m = re.search(r'^### `%s` .*?\n(.*?)(?=\n### |\Z)' % name, md, re.S | re.M)
        assert m, name
        extents = []
        for line in m.group(1).splitlines():
            em = re.match(r'\| (SECT_\w+) extent (\d+) \| (0x[0-9a-f]+) \| (\d+) \| (.*) \|$', line)
            if not em:
                continue
            first, cnt = int(em.group(3), 16), int(em.group(4))
            values = [0] * cnt
            if em.group(5) != '(all zero)':
                for reg, val in re.findall(r'(0x[0-9a-f]+): (0x[0-9a-f]+)', em.group(5)):
                    index = (int(reg, 16) - first) // 4
                    assert 0 <= index < cnt, (name, reg)
                    values[index] = int(val, 16)
            extents.append((em.group(1), first, values))
        assert len(extents) == 9, (name, len(extents))
        clear.append((name, extents))
    # MC I/O debug tables (section 2).
    io = re.findall(r'^\| (0x[0-9a-f]{2}) \| (0x[0-9a-f]{8}) \| (0x[0-9a-f]{8}) \| (0x[0-9a-f]{8}) \| (0x[0-9a-f]{8}) \|$', md, re.M)
    assert len(io) == 29, len(io)
    # SMC vector images (Dpm section 5).
    dpm = read('EvergreenNorthernIslands.Dpm.md')
    vectors = re.findall(r'^\| (Cedar|Redwood|Juniper|Cypress|Barts|Turks|Caicos|Cayman) \| ((?:[0-9a-f]{8} ?){10}) \|$', dpm, re.M)
    assert len(vectors) == 8, vectors
    return golden, lists, streams, clear, io, vectors, devices()


FAMILIES = ['CEDAR', 'REDWOOD', 'JUNIPER', 'CYPRESS', 'HEMLOCK', 'PALM', 'SUMO', 'SUMO2', 'BARTS', 'TURKS', 'CAICOS', 'CAYMAN',
            'ARUBA']


def devices():
    # Section 1.2 of the main document: "| FAMILY (n) | 68E0 M, 68E1 M, 6740-6745 M, ... |".
    md = read('EvergreenNorthernIslands.md')
    sec = md.split('### 1.2 PCI device IDs')[1].split('### 1.3')[0]
    out = []
    for fam, count, body in re.findall(r'^\| ([A-Z0-9]+) \((\d+)\) \| (.*) \|$', sec, re.M):
        ids = []
        every = ''
        m = re.fullmatch(r'(.*) \(all (M|I|MI)\)', body)
        if m:
            body, every = m.group(1), m.group(2)
        for item in body.split(','):
            item = item.strip()
            m = re.fullmatch(r'([0-9A-F]{4})(?:-([0-9A-F]{4}))?(?: (M|I|MI))?', item)
            assert m, item
            first = int(m.group(1), 16)
            last = int(m.group(2), 16) if m.group(2) else first
            flags = (m.group(3) or '') + every
            for dev in range(first, last + 1):
                ids.append((dev, 'M' in flags, 'I' in flags))
        assert len(ids) == int(count), (fam, len(ids), count)
        out.append((fam, ids))
    assert [f for f, _ in out] == FAMILIES, [f for f, _ in out]
    return out


def emit_tables(golden, lists, streams, clear, io, vectors, devs):
    out = [LICENSE, '',
           '// The constant tables of docs/Hardware/AMD/EvergreenNorthernIslands.GoldenRegisters.md (golden register sequences, MC I/O debug',
           '// tables, RLC save/restore lists, default context state streams, RLC clear-state sections) and of EvergreenNorthernIslands.Dpm.md',
           '// section 5 (SMC interrupt-vector images). Generated by generate_registers.py beside this file; do not edit this file.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_evergreen::tables {', '',
           '// One golden entry: (offset, mask, value). Mask 0xffffffff: write the value; otherwise read, clear the mask bits, OR in the value.',
           'struct GoldenEntry {', '  uint32_t offset;', '  uint32_t mask;', '  uint32_t value;', '};', '']
    for name, triples in golden:
        out.append('inline constexpr GoldenEntry k%s[%d] = {' % (pascal(name), len(triples)))
        for k in range(0, len(triples), 3):
            out.append('    ' + ' '.join('{0x%05x, 0x%08x, 0x%08x},' % t for t in triples[k:k + 3]))
        out.append('};')
    out += ['', '// MC sequencer I/O debug tables (index, data), one per chip: Barts, Turks, Caicos, Cayman.',
            'struct IoDebugEntry {', '  uint32_t index;', '  uint32_t data;', '};']
    for col, chip in enumerate(('Barts', 'Turks', 'Caicos', 'Cayman')):
        out.append('inline constexpr IoDebugEntry k%sIoDebug[%d] = {' % (chip, len(io)))
        for k in range(0, len(io), 6):
            out.append('    ' + ' '.join('{%s, %s},' % (r[0], r[1 + col]) for r in io[k:k + 6]))
        out.append('};')
    out += ['', '// RLC save/restore register lists (MMIO byte offsets).']
    for name, regs in lists:
        out.append('inline constexpr uint32_t k%s[%d] = {' % (pascal(name), len(regs)))
        for k in range(0, len(regs), 12):
            out.append('    ' + ' '.join('0x%04x,' % r for r in regs[k:k + 12]))
        out.append('};')
    out += ['', '// Default context state streams: the PM4 dwords sent between PREAMBLE_CNTL begin and end clear state (10.3).']
    for name, words in streams:
        out.append('inline constexpr uint32_t k%s[%d] = {' % (pascal(name), len(words)))
        for k in range(0, len(words), 8):
            out.append('    ' + ' '.join('0x%08x,' % w for w in words[k:k + 8]))
        out.append('};')
    out += ['', '// RLC clear-state sections (8.3): each extent is a run of registers starting at `first` (byte offset).',
            'enum class ClearSection : uint8_t { Context, Clear, ControlConstant };',
            'struct ClearExtent {', '  ClearSection section;', '  uint32_t first;', '  uint32_t count;', '  const uint32_t* values;', '};']
    kind = {'SECT_CONTEXT': 'Context', 'SECT_CLEAR': 'Clear', 'SECT_CTRLCONST': 'ControlConstant'}
    for name, extents in clear:
        pn = pascal(name)
        for idx, (sect, first, values) in enumerate(extents):
            out.append('inline constexpr uint32_t k%sValues%d[%d] = {' % (pn, idx, len(values)))
            for k in range(0, len(values), 8):
                out.append('    ' + ' '.join('0x%08x,' % v for v in values[k:k + 8]))
            out.append('};')
        out.append('inline constexpr ClearExtent k%s[%d] = {' % (pn, len(extents)))
        for idx, (sect, first, values) in enumerate(extents):
            out.append('    {ClearSection::%s, 0x%05x, %d, k%sValues%d},' % (kind[sect], first, len(values), pn, idx))
        out.append('};')
    out += ['', '// SMC interrupt-vector images: bytes 0x18-0x3f of the 0x40-byte table for SMC 0xffc0, as the ten big-endian dwords written',
            '// to SMC_ISR_FFD8_FFDB (0x218) and the nine registers after it.']
    for chip, words in vectors:
        ws = words.split()
        out.append('inline constexpr uint32_t k%sSmcVectors[10] = {%s};' % (chip, ', '.join('0x' + w for w in ws)))
    rows = sorted((dev, FAMILIES.index(fam), mob, igp) for fam, ids in devs for dev, mob, igp in ids)
    assert len(set(r[0] for r in rows)) == len(rows)
    out += ['', '// The PCI device IDs of section 1.2 (vendor 0x1002), in ascending order: device, family index (Cedar = 0 .. Aruba = 12 in',
            '// the order of section 1.1), mobility, IGP.',
            'struct DeviceRow {', '  uint16_t device;', '  uint8_t family;', '  uint8_t mobility : 1;', '  uint8_t igp : 1;', '};',
            'inline constexpr DeviceRow kDevices[%d] = {' % len(rows)]
    for k in range(0, len(rows), 6):
        out.append('    ' + ' '.join('{0x%04X, %d, %d, %d},' % r for r in rows[k:k + 6]))
    out += ['};', '', '}  // namespace hardware::amd_evergreen::tables', '']
    with open(os.path.join(HERE, 'AmdEvergreenTables.hpp'), 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))


# ---------------------------------------------------------------------------------------------------------------- safe registers
def safe_registers():
    md = read('EvergreenNorthernIslands.CommandChecker.md')
    sec = md.split('## 6. Safe registers')[1]
    evergreen, cayman = [], []
    rows = 0
    for line in sec.splitlines():
        m = re.match(r'^\| (0x[0-9A-F]{5}) \| `([^`]+)` \| (yes|) \| (yes|) \|$', line)
        if not m:
            assert not line.startswith('| 0x'), line
            continue
        rows += 1
        offset = int(m.group(1), 16)
        assert offset % 4 == 0, line
        if m.group(3):
            evergreen.append((offset, m.group(2)))
        if m.group(4):
            cayman.append((offset, m.group(2)))
    assert rows > 600, rows
    for lst in (evergreen, cayman):
        offs = [o for o, _ in lst]
        assert offs == sorted(offs) and len(set(offs)) == len(offs)
    return evergreen, cayman


def emit_safe(evergreen, cayman):
    out = [LICENSE, '',
           '// The safe-register lists of docs/Hardware/AMD/EvergreenNorthernIslands.CommandChecker.md section 6: the registers user space',
           '// may write with SET_CONFIG_REG / SET_CONTEXT_REG (or name as a register operand of COPY_DW and COND_WRITE) on the relocation',
           '// path without further inspection. Generated by generate_registers.py beside this file; do not edit this file.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_evergreen::safe_registers {', '']
    for name, lst, chips in (('Evergreen', evergreen, 'Cedar to Caicos, the Fusion chips'), ('Cayman', cayman, 'Cayman and Aruba')):
        out.append('// %s (%d registers, ascending byte offsets).' % (chips, len(lst)))
        out.append('inline constexpr uint32_t k%s[%d] = {' % (name, len(lst)))
        for k in range(0, len(lst), 8):
            out.append('    ' + ' '.join('0x%05X,' % o for o, _ in lst[k:k + 8]))
        out.append('};')
        out.append('')
    out += ['}  // namespace hardware::amd_evergreen::safe_registers', '']
    with open(os.path.join(HERE, 'AmdEvergreenSafeRegisters.hpp'), 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    return len(evergreen), len(cayman)

# ---------------------------------------------------------------------------------------------------------------- 3D state registers
def state_registers():
    md = read('EvergreenNorthernIslands.StateRegisters.md')
    rows, entries = 0, []
    for line in md.splitlines():
        if not line.startswith('| '):
            continue
        cells = [c.strip() for c in re.split(r'(?<!\\)\|', line)[1:-1]]
        if len(cells) != 3 or cells[0] == 'Offset' or cells[0].startswith('---'):
            continue
        rows += 1
        name = cells[1].strip('`').strip()
        value = number(cells[0])
        if value is None or not re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', name):
            continue
        # Cayman's "CM_R_028BD4_PA_SC_CENTROID_PRIORITY_0" becomes CM_PA_SC_CENTROID_PRIORITY_0: the offset is the value.
        name = re.sub(r'^CM_R_[0-9A-F]{6}_', 'CM_', name)
        entries.append((value, name, parse_fields(cells[2], name)))
    assert rows > 700, rows
    return entries


def emit_state(entries):
    out = [LICENSE, '',
           '// Every register, field and constant of docs/Hardware/AMD/EvergreenNorthernIslands.StateRegisters.md (Mesa\'s 3D state names),',
           '// in namespace reg::st. Generated by generate_registers.py beside this file: change the document and generate again; do not edit',
           '// this file. Same naming as AmdEvergreenRegisters.hpp; Cayman\'s "CM_R_<offset>_<NAME>" rows are written kCm<Name>.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::amd_evergreen::reg::st {', '', 'using Field = driver::RegisterField;', '']
    seen, total = {}, 0
    for value, name, fields in entries:
        pn = 'k' + pascal(name)
        if pn in seen:
            if seen[pn] == value:
                continue
            n = 2
            while '%s_%d' % (pn, n) in seen:
                n += 1
            pn = '%s_%d' % (pn, n)
        seen[pn] = value
        out.append('inline constexpr uint32_t %s = 0x%X;   // %s' % (pn, value, name))
        total += 1
        fseen = set()
        for kind, fname, a, b in fields:
            fp = '%s_%s' % (pn, pascal(fname))
            if kind == 'shift':
                fp += 'Shift'
            if fp in fseen or fp in seen:
                continue
            fseen.add(fp)
            if kind == 'field':
                out.append('inline constexpr Field %s{%d, %d};' % (fp, a, b))
            elif kind == 'shift':
                out.append('inline constexpr uint32_t %s = %d;' % (fp, a))
            else:
                comment = '' if b < 0 else '   // at bit %d' % b
                out.append('inline constexpr uint32_t %s = 0x%X;%s' % (fp, a, comment))
    out += ['', '}  // namespace hardware::amd_evergreen::reg::st', '']
    with open(os.path.join(HERE, 'AmdEvergreenStateRegisters.hpp'), 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    return total


if __name__ == '__main__':
    count = emit_registers(registers())
    emit_tables(*tables())
    eg_count, cm_count = emit_safe(*safe_registers())
    state_count = emit_state(state_registers())
    print('AmdEvergreenRegisters.hpp: %d constants; AmdEvergreenTables.hpp written; AmdEvergreenSafeRegisters.hpp: %d + %d registers'
          % (count, eg_count, cm_count))
    print('AmdEvergreenStateRegisters.hpp: %d constants' % state_count)

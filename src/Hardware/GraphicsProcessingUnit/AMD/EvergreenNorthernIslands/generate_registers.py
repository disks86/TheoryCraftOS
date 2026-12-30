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
#   AmdEvergreenRv7xxRegisters.hpp from R600R700.Registers.md sections 2, 5 and 6 (rv770d.h, rv730d.h, rv740d.h: the R7xx
#                              power-management registers of the Cypress DPM, which builds on the RV770 DPM of R600R700.Dpm.md)
#   AmdEvergreenPowerTables.hpp from EvergreenNorthernIslands.PowerTables.md (the clock-gating sequences of section 1, the Cayman CAC
#                              weight sets of section 2, the BTC/Cayman engine-clock grid and clock blacklist of section 3)
#   AmdEvergreenSmcLayout.hpp  from EvergreenNorthernIslands.Dpm.md sections 1-4 (the SMC state-table structures as byte offsets and
#                              sizes, the constants defined with them, the PPSMC message and result codes)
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


# ---------------------------------------------------------------------------------------------------------------- R7xx registers
RV7XX_SECTIONS = (('2', 'R7xx overrides and additions', 'r7', 'rv770d.h'),
                  ('5', 'RV730/RV710 power management', 'r730', 'rv730d.h'),
                  ('6', 'RV740 power management', 'r740', 'rv740d.h'))


def rv7xx_registers():
    # Sections 2, 5 and 6 of R600R700.Registers.md: the R7xx power-management registers that the Cypress DPM of this unit programs
    # and that the Evergreen companion does not list (the unit's R600R700 dependency is on that document, contract section 2.1).
    md = read('R600R700.Registers.md')
    out = {}
    for number_, title, ns, header in RV7XX_SECTIONS:
        sec = md.split('## %s. %s' % (number_, title))[1].split('\n## ')[0]
        entries = []
        for line in sec.splitlines():
            if not line.startswith('| '):
                continue
            cells = [c.strip() for c in re.split(r'(?<!\\)\|', line)[1:-1]]
            if len(cells) != 3 or cells[0] in ('Offset', 'Block') or cells[0].startswith('---'):
                continue
            name = cells[1].strip('`').strip()
            value = number(cells[0])
            if value is None or not re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', name):
                continue
            # This companion writes "NAME = v at bit n" where the Evergreen one writes "NAME = v (at bit n)".
            text = re.sub(r' = (0x[0-9A-Fa-f]+|\d+) at bit (\d+)', r' = \1 (at bit \2)', cells[2])
            entries.append((value, name, parse_fields(text, name)))
        assert entries, number_
        out[ns] = entries
    assert len(out['r7']) > 100, len(out['r7'])
    return out


def emit_rv7xx(sections):
    out = [LICENSE, '',
           '// The R7xx registers of docs/Hardware/AMD/R600R700.Registers.md sections 2 (rv770d.h, reg::r7), 5 (rv730d.h, reg::r730) and 6',
           '// (rv740d.h, reg::r740): the power-management registers of the RV770-layout DPM (R600R700.Dpm.md section 7) that the Cypress DPM',
           '// of this unit (EvergreenNorthernIslands.md 15.7) programs. Same naming as AmdEvergreenRegisters.hpp. Generated by',
           '// generate_registers.py beside this file; do not edit this file.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::amd_evergreen::reg {', '', 'using Field = driver::RegisterField;', '']
    total = 0
    for _, title, ns, header in RV7XX_SECTIONS:
        out.append('// ---- %s (%s)' % (title, header))
        out.append('namespace %s {' % ns)
        seen = {}
        for value, name, fields in sections[ns]:
            pn = 'k' + pascal(name)
            if pn in seen:
                if seen[pn] == value:
                    continue
                n = 2
                while '%s_%d' % (pn, n) in seen:
                    n += 1
                pn = '%s_%d' % (pn, n)
            seen[pn] = value
            total += 1
            out.append('inline constexpr uint32_t %s = 0x%X;   // %s' % (pn, value, name))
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
                    out.append('inline constexpr uint32_t %s = 0x%X;' % (fp, a))
        out.append('}  // namespace %s' % ns)
        out.append('')
    out += ['}  // namespace hardware::amd_evergreen::reg', '']
    with open(os.path.join(HERE, 'AmdEvergreenRv7xxRegisters.hpp'), 'w', encoding='utf-8') as handle:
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

# ---------------------------------------------------------------------------------------------------------------- SMC structures
def smc_layout():
    # Sections 1-3 of EvergreenNorthernIslands.Dpm.md: "### `NAME` (struct|union, N bytes)" with "| 0x000 | size | `type` | `field` |"
    # rows, and the "| `NAME` | value |" constant tables after them.
    md = read('EvergreenNorthernIslands.Dpm.md')
    body = md.split('## 4. SMC message')[0]
    structs, constants = [], []
    parts = re.split(r'^### `(\w+)` \((struct|union), (\d+) bytes\)$', body, flags=re.M)
    for i in range(1, len(parts), 4):
        name, size, text = parts[i], int(parts[i + 2]), parts[i + 3]
        fields = []
        for line in text.splitlines():
            m = re.match(r'^\| (0x[0-9a-f]+) \| (\d+) \| `(\w+)` \| `([^`]+)`(?: / `(\w+)`)?.*\|$', line)
            if m:
                offset, width, ftype = int(m.group(1), 16), int(m.group(2)), m.group(3)
                names = [m.group(4)] + ([m.group(5)] if m.group(5) else [])
                for fname in names:
                    am = re.fullmatch(r'(\w+)\[(\w+)\]', fname)
                    fields.append((am.group(1) if am else fname, offset, width, ftype, am is not None))
                assert offset + width <= size, (name, line)
                continue
            assert not line.startswith('| 0x'), line
            cm = re.match(r'^\| `(\w+)` \| (0x[0-9A-Fa-f]+|\d+) \|$', line)
            if cm:
                constants.append((cm.group(1), int(cm.group(2), 0)))
        assert fields, name
        structs.append((name, size, fields))
    # Section 4: the PPSMC message, result and flag codes.
    messages = md.split('## 4. SMC message')[1].split('\n## 5.')[0]
    for line in messages.splitlines():
        cm = re.match(r'^\| `(\w+)` \| (0x[0-9A-Fa-f]+|\d+) \|$', line)
        if cm:
            constants.append((cm.group(1), int(cm.group(2), 0)))
        else:
            assert not re.match(r'^\| `', line), line
    # A name the document repeats with the same value (the header lists some twice) is kept once; two values for one name are an error.
    unique, seen = [], {}
    for cname, value in constants:
        if cname in seen:
            assert seen[cname] == value, ('conflicting SMC constant', cname)
            continue
        seen[cname] = value
        unique.append((cname, value))
    return structs, unique


def camel(name):
    words = re.findall(r'[A-Z]+(?=[A-Z][a-z])|[A-Z]?[a-z]+|[A-Z]+|[0-9]+', name)
    out = ''.join(w[:1].upper() + w[1:].lower() for w in words)
    return 'N' + out if out[:1].isdigit() else out


def emit_smc_layout(structs, constants):
    out = [LICENSE, '',
           '// The SMC state-table structures of docs/Hardware/AMD/EvergreenNorthernIslands.Dpm.md sections 1-3 (RV770 layout of the',
           '// Evergreen chips, the Evergreen MC register table, the Northern Islands structures) as byte offsets and sizes, and the constants',
           '// defined with them, and the PPSMC codes of section 4. The SMC stores every multi-byte field big-endian. Generated by generate_registers.py beside this file; do not',
           '// edit this file. One namespace per structure (its name in lower case); a field is k<Field> (offset) and k<Field>Bytes (size).',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_evergreen::smc_layout {', '']
    for cname, value in constants:
        out.append('inline constexpr uint32_t k%s = 0x%X;   // %s' % (camel(cname), value, cname))
    out.append('')
    for name, size, fields in structs:
        out.append('namespace %s {' % name.lower())
        out.append('inline constexpr uint32_t kSize = %d;' % size)
        seen = set()
        for fname, offset, width, ftype, array in fields:
            key = camel(fname)
            assert key not in seen, (name, fname)
            seen.add(key)
            out.append('inline constexpr uint32_t k%s = 0x%03X, k%sBytes = %d;   // %s%s' %
                       (key, offset, key, width, ftype, ' []' if array else ''))
        out.append('}  // namespace %s' % name.lower())
        out.append('')
    out += ['}  // namespace hardware::amd_evergreen::smc_layout', '']
    with open(os.path.join(HERE, 'AmdEvergreenSmcLayout.hpp'), 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    return len(structs), len(constants)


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


# ---------------------------------------------------------------------------------------------------------------- shader opcodes
SLOT_KINDS = {
    '-': 'None', 'V or S': 'Any', 'V': 'Vector', 'S': 'Trans', '4 vector slots': 'Vector4', '2 vector slots (xy or zw)': 'Vector2',
}
ALU_FLAGS = ['M_COMM', 'M_ASSOC', 'IEEE', 'DX10', 'SET', 'PRED', 'PRED_PUSH', 'KILL', 'MOVA', 'INT_DST', 'UINT_DST', 'INT_CMP',
             'UINT_CMP', 'CC_E', 'CC_GT', 'CC_GE', 'CC_NE', 'CC_LT', 'CC_LE', 'CVT', 'CMOV', 'REPL', '64', 'LDS', 'INTERP',
             'PREV_NEXT', 'PREV_INTERLEAVE', '24']
FETCH_FLAGS = ['VTX', 'TEX', 'GDS', 'MEM', 'GETGRAD', 'SETGRAD', 'USEGRAD', 'SET_TEXTURE_OFFSETS', 'USE_TEXTURE_OFFSETS']
CF_FLAGS = ['CLAUSE', 'FETCH', 'ALU', 'ALU_EXT', 'EXP', 'MEM', 'STRM', 'RAT', 'BRANCH', 'LOOP', 'LOOP_START', 'CALL', 'EMIT', 'ACK',
            'UNCOND']


def flag_name(f):
    return 'k' + ('F' + f if f[0].isdigit() else pascal(f))


def opcodes():
    md = read('EvergreenNorthernIslands.Opcodes.md')
    words, alu, fetch, cf = [], [], [], []
    sec1 = md.split('## 1. Instruction word fields')[1].split('## 2.')[0]
    table1, rest = sec1.split('Local-data-share index-mode fields')
    for line in table1.splitlines():
        m = re.match(r'^\| `(SQ_\w+)` \| (.*) \|$', line)
        if m:
            words.append((m.group(1), parse_fields(m.group(2).strip(), m.group(1))))
    lds_fields = []
    for line in rest.splitlines():
        m = re.match(r'^- `SQ_(ALU_WORD[01])_LDS_IDX_OP_(\w+) \[(\d+)(?::(\d+))?\]`$', line)
        if m:
            hi = int(m.group(3))
            lo = int(m.group(4)) if m.group(4) else hi
            lds_fields.append(('field', 'LDS_' + m.group(2), lo, hi - lo + 1))
            continue
        m = re.match(r'^\| `(SQ_\w+)` \| (0x[0-9a-fA-F]+) \|$', line)
        if m:
            lds_fields.append(('const', m.group(1), int(m.group(2), 16), -1))
    assert len(lds_fields) == 7 + 28, len(lds_fields)
    words.append(('SQ_LDS_IDX', lds_fields))
    sec2 = md.split('## 2. ALU opcodes')[1].split('## 3.')[0]
    for line in sec2.splitlines():
        m = re.match(r'^\| `(\w+)` \| (\d) \| (0x[0-9A-F]+) \| ([^|]+) \| ([^|]+) \| ([^|]*) \|$', line)
        if not m:
            assert not line.startswith('| `'), line
            continue
        flags = [f.strip() for f in m.group(6).split(',') if f.strip()]
        for f in flags:
            assert f in ALU_FLAGS, (f, line)
        value = int(m.group(3), 16)
        lds = 0
        if value > 0xFF:
            lds, value = value >> 8, value & 0xFF
        alu.append((m.group(1), int(m.group(2)), value, lds, SLOT_KINDS[m.group(4).strip()], SLOT_KINDS[m.group(5).strip()], flags))
    sec3 = md.split('## 3. Fetch opcodes')[1].split('## 4.')[0]
    for line in sec3.splitlines():
        m = re.match(r'^\| `(\w+)` \| (0x[0-9A-F]+|-) \| (0x[0-9A-F]+|-) \| ([^|]*) \|$', line)
        if not m:
            assert not line.startswith('| `'), line
            continue
        flags = [f.strip() for f in m.group(4).split(',') if f.strip()]
        for f in flags:
            assert f in FETCH_FLAGS, (f, line)
        conv = lambda t: -1 if t == '-' else int(t, 16)
        fetch.append((m.group(1), conv(m.group(2)), conv(m.group(3)), flags))
    sec4 = md.split('## 4. Control-flow opcodes')[1]
    for line in sec4.splitlines():
        m = re.match(r'^\| `(\w+)` \| (0x[0-9A-F]+|-) \| (0x[0-9A-F]+|-) \| ([^|]*) \|$', line)
        if not m:
            assert not line.startswith('| `'), line
            continue
        flags = [f.strip() for f in m.group(4).split(',') if f.strip()]
        for f in flags:
            assert f in CF_FLAGS, (f, line)
        conv = lambda t: -1 if t == '-' else int(t, 16)
        cf.append((m.group(1), conv(m.group(2)), conv(m.group(3)), flags))
    assert len(words) == 27 and len(alu) > 240 and len(fetch) > 80 and len(cf) > 75, (len(words), len(alu), len(fetch), len(cf))
    return words, alu, fetch, cf


def emit_opcodes(words, alu, fetch, cf):
    out = [LICENSE, '',
           '// The shader instruction words and opcodes of docs/Hardware/AMD/EvergreenNorthernIslands.Opcodes.md: the word fields of section 1',
           '// (kWordField, Field{shift, bits}) and their enumerated values, the ALU opcodes of section 2 (with their operand count, slot',
           '// rules on Evergreen and Cayman and flags), the fetch opcodes of section 3 and the control-flow opcodes of section 4 (-1: not on',
           '// that family). Generated by generate_registers.py beside this file: change the document and generate again; do not edit this file.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::amd_evergreen::isa {', '', 'using Field = driver::RegisterField;', '',
           '// --- section 1: instruction word fields']
    seen = set()
    for word, fields in words:
        wp = pascal(re.sub(r'^SQ_', '', word))
        for kind, fname, a, b in fields:
            if kind == 'field':
                name = 'k%s%s' % (wp, pascal(fname))
                assert name not in seen, name
                seen.add(name)
                out.append('inline constexpr Field %s{%d, %d};' % (name, a, b))
            elif kind == 'const':
                name = 'k' + pascal(fname)
                if name in seen:
                    continue
                seen.add(name)
                out.append('inline constexpr uint32_t %s = 0x%X;' % (name, a))
    out += ['', '// --- section 2: ALU opcodes', '// Where an instruction may go: Any (vector or trans), Vector (x..w), Trans (the t slot; on Cayman, which has none, the',
            '// three or four vector copies of 11.10), Vector4 (all four vector slots), Vector2 (xy or zw), None (not on the family).',
            'enum class AluSlots : uint8_t { None, Any, Vector, Trans, Vector4, Vector2 };']
    for i, f in enumerate(ALU_FLAGS):
        out.append('inline constexpr uint32_t kAlu%s = 1u << %d;   // %s' % (flag_name(f)[1:], i, f))
    out += ['', 'struct AluOpInfo {', '  const char* name;', '  uint8_t sources;     // 0..3', '  uint8_t opcode;      // ALU_INST of the OP2 form (sources <= 2) or of the OP3 form',
            '  uint8_t lds_op;      // LDS_IDX_OP: the LDS_OP field (word 1 bits 26:21)', '  AluSlots evergreen;', '  AluSlots cayman;', '  uint32_t flags;', '};', '',
            'enum class AluOp : uint16_t {']
    names = []
    for name, *_ in alu:
        pn = pascal(name)
        assert pn not in names, pn
        names.append(pn)
    for k in range(0, len(names), 8):
        out.append('  ' + ' '.join(n + ',' for n in names[k:k + 8]))
    out += ['};', 'inline constexpr uint32_t kAluOpCount = %d;' % len(alu), '', 'inline constexpr AluOpInfo kAluOps[kAluOpCount] = {']
    for name, src, value, lds, eg, cm, flags in alu:
        fl = ' | '.join('kAlu' + flag_name(f)[1:] for f in flags) or '0'
        out.append('    {"%s", %d, 0x%02X, 0x%02X, AluSlots::%s, AluSlots::%s, %s},' % (name, src, value, lds, eg, cm, fl))
    out += ['};', '', '// --- section 3: fetch opcodes (low byte: the instruction field; second byte: INST_MOD / MEM_OP; third: GDS bookkeeping)']
    for i, f in enumerate(FETCH_FLAGS):
        out.append('inline constexpr uint32_t kFetch%s = 1u << %d;   // %s' % (flag_name(f)[1:], i, f))
    out += ['', 'struct FetchOpInfo {', '  const char* name;', '  int32_t evergreen;', '  int32_t cayman;', '  uint32_t flags;', '};', '', 'enum class FetchOp : uint8_t {']
    names = [pascal(n) for n, *_ in fetch]
    assert len(set(names)) == len(names)
    for k in range(0, len(names), 8):
        out.append('  ' + ' '.join(n + ',' for n in names[k:k + 8]))
    out += ['};', 'inline constexpr uint32_t kFetchOpCount = %d;' % len(fetch), '', 'inline constexpr FetchOpInfo kFetchOps[kFetchOpCount] = {']
    for name, eg, cm, flags in fetch:
        fl = ' | '.join('kFetch' + flag_name(f)[1:] for f in flags) or '0'
        out.append('    {"%s", %d, %d, %s},' % (name, eg, cm, fl))
    out += ['};', '', '// --- section 4: control-flow opcodes (ALU clause instructions: the 4-bit CF_ALU_WORD1.CF_INST value)']
    for i, f in enumerate(CF_FLAGS):
        out.append('inline constexpr uint32_t kCf%s = 1u << %d;   // %s' % (flag_name(f)[1:], i, f))
    out += ['', 'struct CfOpInfo {', '  const char* name;', '  int32_t evergreen;', '  int32_t cayman;', '  uint32_t flags;', '};', '', 'enum class CfOp : uint8_t {']
    names = [pascal(n) for n, *_ in cf]
    assert len(set(names)) == len(names)
    for k in range(0, len(names), 8):
        out.append('  ' + ' '.join(n + ',' for n in names[k:k + 8]))
    out += ['};', 'inline constexpr uint32_t kCfOpCount = %d;' % len(cf), '', 'inline constexpr CfOpInfo kCfOps[kCfOpCount] = {']
    for name, eg, cm, flags in cf:
        fl = ' | '.join('kCf' + flag_name(f)[1:] for f in flags) or '0'
        out.append('    {"%s", %d, %d, %s},' % (name, eg, cm, fl))
    out += ['};', '', '}  // namespace hardware::amd_evergreen::isa', '']
    with open(os.path.join(HERE, 'AmdEvergreenOpcodes.hpp'), 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    return len(alu), len(fetch), len(cf)

# ---------------------------------------------------------------------------------------------------------------- power tables
def power_tables():
    md = read('EvergreenNorthernIslands.PowerTables.md')
    sec1 = md.split('\n## 1. ')[1].split('\n## 2. ')[0]
    sec2 = md.split('\n## 2. ')[1].split('\n## 3. ')[0]
    sec3 = md.split('\n## 3. ')[1]
    parts = re.split(r'^### `(\w+)` \((\d+) entries\)$', sec1, flags=re.M)
    sequences = []
    for i in range(1, len(parts), 3):
        name, count, body = parts[i], int(parts[i + 1]), parts[i + 2]
        rows = []
        for line in body.splitlines():
            cells = [c.strip() for c in line.strip().strip('|').split('|')]
            if not cells or not cells[0].startswith('0x'):
                continue
            rows.append(tuple(int(c, 16) for c in cells))
        assert len(rows) == count, (name, len(rows), count)
        width = len(rows[0])
        assert width in (2, 3) and all(len(r) == width for r in rows), name
        sequences.append((name, width, rows))
    assert len(sequences) == 40, len(sequences)
    fields = []
    for line in sec2.splitlines():
        m = re.match(r'^\| `(\w+)(?:\[(\w+)\])?` \| (.*?) \| (.*?) \| (.*?) \|$', line)
        if not m:
            continue
        name, dim = m.group(1), m.group(2)
        def value(text):
            text = text.strip()
            if text in ('true', 'false'):
                return text
            if text.startswith('{'):
                return [int(v, 0) for v in text.strip('{} ').split(',')]
            return int(text, 0)
        fields.append((name, dim, [value(m.group(k)) for k in (3, 4, 5)]))
    assert len(fields) == 65, len(fields)
    grid = [int(v) for _, v in re.findall(r'^\| (\d+) \| (\d+) \|$', sec3, re.M)]
    assert len(grid) == 40, len(grid)
    black = [(int(a), int(b)) for a, b in re.findall(r'^\| (\d+) \| (\d+) \| RADEON_SCLK_UP \|$', sec3, re.M)]
    assert len(black) == 4, black
    return sequences, fields, grid, black


def emit_power_tables(sequences, fields, grid, black):
    out = [LICENSE, '',
           '// The power-management tables of docs/Hardware/AMD/EvergreenNorthernIslands.PowerTables.md: the clock-gating sequences of',
           '// section 1, the Cayman CAC weight sets of section 2 and the BTC/Cayman engine-clock grid and blacklist of section 3. Generated by',
           '// generate_registers.py beside this file; do not edit this file.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_evergreen::power_tables {', '',
           '// A clock-gating entry: (register byte offset, value, mask); applied as a read-modify-write (the mask bits take the value\'s bits).',
           'struct CgEntry {', '  uint32_t offset;', '  uint32_t value;', '  uint32_t mask;', '};',
           '// A plain register write (Trinity\'s override_mgpg list).',
           'struct RegValue {', '  uint32_t offset;', '  uint32_t value;', '};', '']
    for name, width, rows in sequences:
        kind = 'CgEntry' if width == 3 else 'RegValue'
        out.append('inline constexpr %s k%s[%d] = {' % (kind, pascal(name), len(rows)))
        fmt = '{0x%05x, 0x%08x, 0x%08x},' if width == 3 else '{0x%05x, 0x%08x},'
        per = 3 if width == 3 else 4
        for k in range(0, len(rows), per):
            out.append('    ' + ' '.join(fmt % r for r in rows[k:k + per]))
        out.append('};')
    out += ['', '// Section 2: the Cayman CAC weight sets (XT, PRO, LE), fields in the order of the companion.', 'struct CacWeights {']
    for name, dim, values in fields:
        if dim:
            out.append('  uint32_t %s[%d];' % (name, len(values[0])))
        elif isinstance(values[0], str):
            out.append('  bool %s;' % name)
        else:
            out.append('  uint32_t %s;' % name)
    out.append('};')
    for col, label in enumerate(('Xt', 'Pro', 'Le')):
        items = []
        for name, dim, values in fields:
            v = values[col]
            if isinstance(v, list):
                items.append('{%s}' % ', '.join(str(x) for x in v))
            elif isinstance(v, str):
                items.append(v)
            else:
                items.append('0x%x' % v)
        out.append('inline constexpr CacWeights kCaymanCacWeights%s = {' % label)
        for k in range(0, len(items), 12):
            out.append('    ' + ', '.join(items[k:k + 12]) + ',')
        out.append('};')
    out += ['', '// Section 3: btc_valid_sclk (10 kHz, in the driver\'s order: entry 22 is 11500 as written) and btc_blacklist_clocks.',
            'inline constexpr uint32_t kBtcValidSclk[%d] = {' % len(grid)]
    for k in range(0, len(grid), 10):
        out.append('    ' + ' '.join('%d,' % v for v in grid[k:k + 10]))
    out += ['};', 'struct BlacklistEntry {', '  uint32_t sclk_10khz;', '  uint32_t mclk_10khz;', '};',
            'inline constexpr BlacklistEntry kBtcBlacklistClocks[%d] = {%s};' % (len(black), ', '.join('{%d, %d}' % b for b in black)),
            '', '}  // namespace hardware::amd_evergreen::power_tables', '']
    with open(os.path.join(HERE, 'AmdEvergreenPowerTables.hpp'), 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    return len(sequences)


if __name__ == '__main__':
    count = emit_registers(registers())
    emit_tables(*tables())
    eg_count, cm_count = emit_safe(*safe_registers())
    state_count = emit_state(state_registers())
    print('AmdEvergreenRegisters.hpp: %d constants; AmdEvergreenTables.hpp written; AmdEvergreenSafeRegisters.hpp: %d + %d registers'
          % (count, eg_count, cm_count))
    print('AmdEvergreenStateRegisters.hpp: %d constants' % state_count)
    print('AmdEvergreenOpcodes.hpp: %d ALU, %d fetch, %d control-flow opcodes' % emit_opcodes(*opcodes()))
    print('AmdEvergreenSmcLayout.hpp: %d structures, %d constants' % emit_smc_layout(*smc_layout()))
    print('AmdEvergreenRv7xxRegisters.hpp: %d constants' % emit_rv7xx(rv7xx_registers()))
    print('AmdEvergreenPowerTables.hpp: %d clock-gating sequences' % emit_power_tables(*power_tables()))

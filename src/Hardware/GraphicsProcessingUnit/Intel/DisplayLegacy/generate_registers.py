#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI operating system.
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
# Writes IntelDisplayLegacyRegisters.hpp from docs/Hardware/Intel/DisplayLegacy.Registers.md, IntelDisplayLegacyTables.hpp from
# docs/Hardware/Intel/DisplayLegacy.Tables.md (sections 1 to 3) and IntelDisplayLegacySidebandRegisters.hpp from
# docs/Hardware/Intel/DisplayLegacy.Sideband.md (the DPIO PHY, IOSF unit and MIPI DSI tables), and the companion headers
# IntelDisplayLegacy{Sdvo,Overlay,Tv,Dvo,Gpio}Tables.hpp and IntelDisplayLegacyByteLayout.hpp from Tables.md section 4, Sdvo.md,
# Overlay.md, Tv.md, Dvo.md and Gpio.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/generate_registers.py
# The headers are generated so that they cannot drift from the documents: change the document and run this again; never edit the output.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
REGISTERS_MD = os.path.join(repo, 'docs/Hardware/Intel/DisplayLegacy.Registers.md')
TABLES_MD = os.path.join(repo, 'docs/Hardware/Intel/DisplayLegacy.Tables.md')
SIDEBAND_MD = os.path.join(repo, 'docs/Hardware/Intel/DisplayLegacy.Sideband.md')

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

# Register families of later display engines that share a header with the legacy ones; their rows are left out of the output.
LATER = re.compile(r'^(XELPDP|XELPD|TGL|ICL|ADL|MTL|DG2|LNL|BMG|PTL|SKL|KBL|GLK|BXT|CNL|EHL|JSL|RKL|DG1|GEN9|GEN11|GEN12|BXT|LPT_TRANS)_')


def pascal(name):
    parts = [p for p in name.split('_') if p]
    out = ''
    for p in parts:
        out += p[0].upper() + p[1:].lower() if p[0].isalpha() else p
    return out


def ident(name):
    return 'k' + pascal(name)


def num(text):
    text = text.strip()
    return int(text, 16) if text.lower().startswith('0x') else int(text)


HEX = r'(0x[0-9A-Fa-f]+)'
IDX = r'[A-Za-z_]+'


def parse_offset(expr):
    """Returns (base, offset, stride, element, table) or None. `offset` is the instance-0 address without the base term."""
    e = expr.strip()
    e = re.sub(r'\s*\(pipe B sprites only\)$', '', e)
    m = re.fullmatch(HEX, e)
    if m:
        return ('Absolute', num(m.group(1)), 0, 0, None)
    m = re.fullmatch(r'DB ?\+ ?' + HEX, e)
    if m:
        return ('Display', num(m.group(1)), 0, 0, None)
    m = re.fullmatch(r'DB ?\+ ?' + HEX + r' \+ \(i\) \* (\d+)', e)
    if m:
        return ('Display', num(m.group(1)), 0, int(m.group(2)), None)
    m = re.fullmatch(HEX + r' \+ ' + IDX + r'\*' + HEX, e)
    if m:
        return ('Absolute', num(m.group(1)), num(m.group(2)), 0, None)
    m = re.fullmatch(HEX + r' \+ \(' + HEX + r' \* \(' + IDX + r'\)\)', e)
    if m:
        return ('Absolute', num(m.group(1)), num(m.group(2)), 0, None)
    m = re.fullmatch(HEX + r' \+ \(2\*pipe \+ sprite\)\*' + HEX, e)
    if m:   # index = 2 * pipe + sprite
        return ('Absolute', num(m.group(1)), num(m.group(2)), 0, None)
    m = re.fullmatch(HEX + r' \+ \(i\) \* (\d+)', e)
    if m:
        return ('Absolute', num(m.group(1)), 0, int(m.group(2)), None)
    m = re.fullmatch(r'([PTC])B\(\(?' + IDX + r'\)?\)\+' + HEX + r'(?: \+ \((?:i|index)\) \* (\d+))?', e)
    if m:
        base = {'P': 'Pipe', 'T': 'Transcoder', 'C': 'Cursor'}[m.group(1)]
        return (base, num(m.group(2)), 0, int(m.group(3)) if m.group(3) else 0, None)
    m = re.fullmatch(r'([PTC])B\(\(?' + IDX + r'\)?\)\+' + HEX + r' \+ \(5 - \(i\)\) \* 4', e)
    if m:
        base = {'P': 'Pipe', 'T': 'Transcoder', 'C': 'Cursor'}[m.group(1)]
        return (base, num(m.group(2)) + 20, 0, -4, None)
    m = re.fullmatch(r'DB \+ \{' + HEX + r', ' + HEX + r', ' + HEX + r'\}\[\(pipe\)\]', e)
    if m:
        return ('Display', 0, 0, 0, [num(m.group(i)) for i in (1, 2, 3)])
    m = re.fullmatch(r'\(' + IDX + r'\) == 0 \? ' + HEX + ' : ' + HEX, e)
    if m:
        a, b = num(m.group(1)), num(m.group(2))
        return ('Absolute', a, b - a, 0, None)
    m = re.fullmatch(r'_(?:PIPE|PORT)\(\(?' + IDX + r'\)?, ' + HEX + ', ' + HEX + r'\)(?: \+ \((?:i|level)\) \* (\d+))?(?: \+ (\d+))?', e)
    if m:
        a, b = num(m.group(1)), num(m.group(2))
        return ('Absolute', a + (int(m.group(4)) if m.group(4) else 0), b - a, int(m.group(3)) if m.group(3) else 0, None)
    m = re.fullmatch(r'_PIPE\(' + IDX + ', ' + HEX + ', ' + HEX + r'\) \+ \(5 - \(i\)\) \* 4', e)
    if m:
        a, b = num(m.group(1)), num(m.group(2))
        return ('Absolute', a + 20, b - a, -4, None)
    m = re.fullmatch(r'_VLV_SPR\(\(pipe\), \(plane_id\), ' + HEX + ', ' + HEX + r'\) \+ \(5 - \(i\)\) \* 4', e)
    if m:   # index = 2 * pipe + sprite, as SPCNTR
        a, b = num(m.group(1)), num(m.group(2))
        return ('Absolute', a + 20, b - a, -4, None)
    m = re.fullmatch(r'PPS \+ ' + HEX + r' \+ idx\*' + HEX, e)
    if m:
        return ('Pps', num(m.group(1)), num(m.group(2)), 0, None)
    m = re.fullmatch(r'__GMBUS_MMIO_BASE\(__display\) \+ ' + HEX + r'(?: \+ 4 \* \(gpio\))?', e)
    if m:
        return ('Gmbus', num(m.group(1)), 4 if 'gpio' in e else 0, 0, None)
    m = re.fullmatch(r'0x180000 \+ ' + HEX + r' \+ 4 \* \(pipe\)', e)
    if m:
        return ('Absolute', 0x180000 + num(m.group(1)), 4, 0, None)
    m = re.fullmatch(r'0x180000 \+ _PORT\(aux_ch, ' + HEX + ', ' + HEX + r'\)(?: \+ \(i\) \* 4)?', e)
    if m:
        a, b = num(m.group(1)), num(m.group(2))
        return ('Absolute', 0x180000 + a, b - a, 4 if '(i)' in e else 0, None)
    m = re.fullmatch(HEX + r' \+ \(aux_ch - 1\)\*' + HEX + r'.*?(\+ i\*4.*)?', e)
    if m:
        a, s = num(m.group(1)), num(m.group(2))
        return ('Absolute', a - s, s, 4 if m.group(3) else 0, None)
    m = re.fullmatch(r'DB\+_PICK_EVEN_2RANGES\(pipe, 2, ' + HEX + ', ' + HEX + ', ' + HEX + r', 0x[0-9A-F]+\) \+ \(i\) \* 4', e)
    if m:
        return ('Display', 0, 0, 4, [num(m.group(1)), num(m.group(2)), num(m.group(3))])
    m = re.fullmatch(r'_PICK\(\(trans\), \[TRANSCODER_EDP\] = ' + HEX + r', \[TRANSCODER_A\] = ' + HEX + r', \[TRANSCODER_B\] = ' + HEX +
                     r', \[TRANSCODER_C\] = ' + HEX + r'.*', e)
    if m:   # transcoders A, B, C, then EDP as index 3
        return ('Absolute', 0, 0, 0, [num(m.group(2)), num(m.group(3)), num(m.group(4)), num(m.group(1))])
    return None


def field_range(text):
    m = re.fullmatch(r'\[(\d+)(?::(\d+))?\]', text.strip())
    if not m:
        return None
    hi = int(m.group(1))
    lo = int(m.group(2)) if m.group(2) else hi
    return lo, hi - lo + 1


def generate_registers():
    rows = []
    section = None
    for line in open(REGISTERS_MD, encoding='utf-8').read().splitlines():
        if line.startswith('## '):
            section = line[3:].strip().strip('`')
            continue
        if not line.startswith('| `'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if len(cells) < 3:
            continue
        rows.append((section, cells[0], cells[1], cells[2]))

    registers = []      # (section, ident, c name, parsed)
    skipped = []        # (c name, expression)
    seen_registers = {}
    fields = {}         # ident -> (c name, kind, value)
    order = []
    conflicts = []
    unplaced = []    # 'v in MASK' values whose MASK the document does not define
    ranges = {}         # c name -> (lo, width) for 'v in MASK'

    for section, names_cell, offsets_cell, fields_cell in rows:
        names = [n.strip().strip('`') for n in names_cell.split('<br>')]
        offsets = [o.strip() for o in offsets_cell.split('<br>')]
        if len(offsets) == 1 and len(names) > 1:
            offsets = offsets * len(names)
        for name, expr in zip(names, offsets):
            cname = name.split('(')[0].lstrip('_')
            if LATER.match(cname):
                continue
            parsed = parse_offset(expr)
            if parsed is None:
                skipped.append((cname, expr))
                continue
            key = ident(cname)
            if key in seen_registers:
                if seen_registers[key] != parsed:
                    conflicts.append((cname, expr))
                continue
            seen_registers[key] = parsed
            registers.append((section, key, cname, parsed))
        for item in fields_cell.split('<br>'):
            item = item.strip()
            if not item:
                continue
            m = re.fullmatch(r'([A-Za-z][A-Za-z0-9_]*) (\[\d+(?::\d+)?\])', item)
            if m:
                r = field_range(m.group(2))
                ranges[m.group(1)] = r
                value = ('field', r) if r[1] > 1 else ('bits', 1 << r[0])
                add_field(fields, order, conflicts, m.group(1), value)
                continue
            m = re.fullmatch(r'([A-Za-z][A-Za-z0-9_]*) = (0x[0-9A-Fa-f]+|\d+)<<(\d+)', item)
            if m:
                add_field(fields, order, conflicts, m.group(1), ('bits', num(m.group(2)) << int(m.group(3))))
                continue
            m = re.fullmatch(r'([A-Za-z][A-Za-z0-9_]*) = (0x[0-9A-Fa-f]+|\d+) in ([A-Za-z0-9_]+)', item)
            if m:
                mask = ranges.get(m.group(3))
                v = num(m.group(2))
                if mask is None or v >= (1 << mask[1]):
                    unplaced.append((m.group(1), item))
                    continue
                add_field(fields, order, conflicts, m.group(1), ('bits', v << mask[0]))
                continue
            m = re.fullmatch(r'([A-Za-z][A-Za-z0-9_]*) = (0x[0-9A-Fa-f]+|\d+)', item)
            if m:
                add_field(fields, order, conflicts, m.group(1), ('value', num(m.group(2))))
                continue
            # Parameterised fields (NAME(x) = ...) and C expressions are computed by the hand-written code from the prose.

    out = [LICENSE, '',
           '// Every MMIO register and field of the Intel legacy display engine (Gen2 to Gen8) that docs/Hardware/Intel/DisplayLegacy.Registers.md lists.',
           '// Generated from that table by generate_registers.py beside this file, so that the two cannot drift: change the document and run the script',
           '// again; do not edit this file.',
           '//',
           '// A register is a Reg: the address of instance 0 (pipe A, transcoder A, port A, PLL 0, ...) without the base term, which base it is relative to,',
           '// the distance between instances, and the distance between the elements of an array register (palette entries, data words). Registers whose',
           '// instances are not evenly spaced carry a table of instance addresses. IntelDisplayLegacyRegisterMap.hpp turns a Reg, a platform and the',
           '// indices into an address. Fields: a one-bit field or an enumerated value is a uint32_t; a field of several bits is a driver::RegisterField;',
           '// a plain number is a uint32_t. Field names are global in the document (fields shared by several registers appear once).',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/Driver/RegisterSpace.hpp"',
           '',
           'namespace hardware::intel_display_legacy::reg {',
           '',
           'using Field = driver::RegisterField;',
           '',
           '// What a register address is relative to (section 4.1 of DisplayLegacy.md):',
           '//   Absolute    the number is the address (an index adds `stride`).',
           '//   Display     DB: 0x180000 on Valleyview and Cherryview, 0 elsewhere.',
           '//   Pipe        DB plus the pipe block displacement of the pipe (PB).',
           '//   Transcoder  DB plus the transcoder block displacement (TB).',
           '//   Cursor      DB plus the cursor block displacement (CB).',
           '//   Gmbus       the GMBUS/GPIO base: 0 on GMCH, 0x180000 on Valleyview/Cherryview, 0xC0000 on PCH platforms.',
           '//   Pps         the panel power sequencer base: 0x61200 GMCH, 0x1E1200 Valleyview/Cherryview, 0xC7200 PCH (the number is the offset in the block).',
           'enum class Base : uint8_t { Absolute, Display, Pipe, Transcoder, Cursor, Gmbus, Pps };',
           '',
           'struct Reg {',
           '  uint32_t offset;            // instance 0, without the base term',
           '  Base base;',
           '  uint32_t stride;            // between instances (0: a single instance or a Pipe/Transcoder/Cursor block register)',
           '  int32_t element;            // between array elements (0: not an array; negative: the array runs downwards)',
           '  uint8_t table_count;        // > 0: the instance addresses are table[index] (instead of offset + index * stride)',
           '  uint32_t table[4];',
           '};',
           '']
    current = None
    for section, key, cname, (base, offset, stride, element, table) in registers:
        if section != current:
            out.append('// --- ' + section)
            current = section
        if table:
            t = ', '.join('0x%X' % v for v in table)
            out.append('inline constexpr Reg %s{0x%X, Base::%s, 0x%X, %d, %d, {%s}};   // %s' % (key, offset, base, stride, element, len(table), t, cname))
        else:
            out.append('inline constexpr Reg %s{0x%X, Base::%s, 0x%X, %d, 0, {}};   // %s' % (key, offset, base, stride, element, cname))
    out.append('')
    out.append('inline constexpr uint32_t kRegisterCount = %d;' % len(registers))
    out.append('')
    out.append('// --- Fields')
    for key in order:
        cname, kind, value = fields[key]
        if kind == 'field':
            out.append('inline constexpr Field %s{%d, %d};   // %s' % (key, value[0], value[1], cname))
        else:
            out.append('inline constexpr uint32_t %s = 0x%Xu;   // %s' % (key, value & 0xFFFFFFFF, cname))
    out.append('')
    out.append('// Rows of the document the generator does not turn into a Reg (the hand-written code computes these from the prose of DisplayLegacy.md):')
    for cname, expr in skipped:
        out.append('//   %s: %s' % (cname, expr.replace('`', '')))
    out.append('// Enumerated values whose field mask the document does not give (the hand-written code places them):')
    for cname, expr in unplaced:
        out.append('//   %s: %s' % (cname, expr.replace('`', '')))
    out.append('// Names defined twice with different values in the document (the first definition is kept):')
    for cname, expr in conflicts:
        out.append('//   %s: %s' % (cname, expr.replace('`', '')))
    out.append('')
    out.append('}  // namespace hardware::intel_display_legacy::reg')
    out.append('')
    return '\n'.join(out), len(registers), len(order)


def add_field(fields, order, conflicts, cname, value):
    if cname.startswith('_') or LATER.match(cname):
        return
    key = ident(cname)
    kind, v = value
    if key in fields:
        if (fields[key][1], fields[key][2]) != (kind, v):
            conflicts.append((cname, '%s %s' % (kind, v)))
        return
    fields[key] = (cname, kind, v)
    order.append(key)


def generate_tables():
    text = open(TABLES_MD, encoding='utf-8').read()
    out = [LICENSE, '',
           '// The data tables of docs/Hardware/Intel/DisplayLegacy.Tables.md sections 1 to 3: the Haswell/Broadwell DDI buffer translations, the WRPLL',
           '// ppm budget and the Pineview self-refresh latency table. Generated by generate_registers.py beside this file; do not edit.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::intel_display_legacy::tables {',
           '',
           'struct DdiBufferTranslation {',
           '  uint32_t low;    // DDI_BUF_TRANS_LO(port, i)',
           '  uint32_t high;   // DDI_BUF_TRANS_HI(port, i)',
           '};',
           '']
    names = {'HSW DP': 'kHswDp', 'HSW FDI': 'kHswFdi', 'HSW HDMI': 'kHswHdmi', 'BDW EDP': 'kBdwEdp', 'BDW DP': 'kBdwDp', 'BDW FDI': 'kBdwFdi',
             'BDW HDMI': 'kBdwHdmi'}
    found = 0
    for title, key in names.items():
        m = re.search(r'### ' + title + r' \((\d+) entries\)\n(.*?)(?=\n### |\n## )', text, re.S)
        assert m, title
        count = int(m.group(1))
        body = m.group(2)
        entries = re.findall(r'^\| (\d+) \| (0x[0-9A-F]{8}) \| (0x[0-9A-F]{8}) \|', body, re.M)
        assert len(entries) == count, (title, len(entries))
        out.append('inline constexpr DdiBufferTranslation %s[%d] = {' % (key, count))
        for index, low, high in entries:
            out.append('    {%s, %s},   // %s' % (low, high, index))
        out.append('};')
        d = re.search(r'Default entry when the VBT gives no HDMI level: (\d+)\.', body)
        if d:
            out.append('inline constexpr uint8_t %sDefault = %s;' % (key, d.group(1)))
        found += 1
    out.append('')
    m = re.search(r'## 2\. HSW/BDW WRPLL ppm budget.*?\n(\|.*?)\n\n', text, re.S)
    assert m
    out.append('// WRPLL ppm budget (DisplayLegacy.md section 12.9): the budget of a pixel clock in Hz; every clock not listed has kWrpllDefaultBudget.')
    out.append('struct WrpllBudget {')
    out.append('  uint32_t clock_hz;')
    out.append('  uint16_t ppm;')
    out.append('};')
    entries = []
    default = None
    for budget, clocks in re.findall(r'^\| (\d+) \| ([^|]+) \|$', m.group(1), re.M):
        if 'every other' in clocks:
            default = int(budget)
            continue
        for c in clocks.split(','):
            entries.append((int(c.strip()), int(budget)))
    assert default is not None
    entries.sort()
    out.append('inline constexpr WrpllBudget kWrpllBudgets[%d] = {' % len(entries))
    for clock, budget in entries:
        out.append('    {%d, %d},' % (clock, budget))
    out.append('};')
    out.append('inline constexpr uint16_t kWrpllDefaultBudget = %d;' % default)
    out.append('')
    m = re.search(r'## 3\. Pineview CxSR latency table.*?\n(\| Desktop.*?)\n\n', text, re.S)
    assert m
    out.append('// Pineview CxSR latencies in ns (DisplayLegacy.md section 12.19).')
    out.append('struct PineviewLatency {')
    out.append('  bool desktop;')
    out.append('  bool ddr3;')
    out.append('  uint16_t fsb_mhz;')
    out.append('  uint16_t memory_mhz;')
    out.append('  uint32_t display_sr;')
    out.append('  uint32_t display_hpll_off;')
    out.append('  uint32_t cursor_sr;')
    out.append('  uint32_t cursor_hpll_off;')
    out.append('};')
    rows = re.findall(r'^\| (yes|no) \| (yes|no) \| (\d+) \| (\d+) \| (\d+) \| (\d+) \| (\d+) \| (\d+) \|', m.group(1), re.M)
    assert len(rows) == 30, len(rows)
    out.append('inline constexpr PineviewLatency kPineviewLatencies[%d] = {' % len(rows))
    for r in rows:
        out.append('    {%s, %s, %s, %s, %s, %s, %s, %s},' % ('true' if r[0] == 'yes' else 'false', 'true' if r[1] == 'yes' else 'false', *r[2:]))
    out.append('};')
    out.append('')
    out.append('}  // namespace hardware::intel_display_legacy::tables')
    out.append('')
    return '\n'.join(out)


def generate_sideband():
    """The three tables of DisplayLegacy.Sideband.md: DPIO PHY and IOSF unit registers (sideband addresses, namespace sb) and the MIPI DSI
    MMIO registers (reg::Reg relative to DB, namespace dsi)."""
    section = None
    rows = []
    for line in open(SIDEBAND_MD, encoding='utf-8').read().splitlines():
        if line.startswith('## '):
            section = line[3:].strip().strip('`')
            continue
        if not line.startswith('| `') and not line.startswith('| (constants)'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if len(cells) < 3:
            continue
        rows.append((section, cells[0].strip('`'), cells[1].strip('`').strip(), cells[2]))

    sb_regs = []        # (ident, c name, offset, channel stride, lane stride, table)
    sb_consts = []      # (ident, c name, value)
    sb_fields, sb_order, sb_conflicts, sb_unplaced, sb_ranges = {}, [], [], [], {}
    dsi_regs = []       # (ident, c name, base, offset, table)
    dsi_fields, dsi_order, dsi_conflicts, dsi_unplaced, dsi_ranges = {}, [], [], [], {}
    by_name = {}
    skipped = []
    for section, name, expr, fields_cell in rows:
        cname = name.split('(')[0].lstrip('_')
        dsi = section.startswith('vlv_dsi')
        if not dsi:
            m = re.fullmatch(HEX, expr)
            if m and re.search(r'(_SHIFT|_MASK)$|_IDX_', cname):
                sb_consts.append((ident(cname), cname, num(m.group(1))))
            elif m:
                by_name[cname] = num(m.group(1))
                sb_regs.append((ident(cname), cname, num(m.group(1)), 0, 0, None))
            else:
                m = re.fullmatch(HEX + r' \+ ch\*' + HEX + r'(?: \+ lane\*' + HEX + r')?', expr)
                p = re.fullmatch(r'\(_PICK_EVEN\(\(ch\), \(([A-Z0-9_]+)\), \(([A-Z0-9_]+)\)\)\)', expr)
                if m:
                    sb_regs.append((ident(cname), cname, num(m.group(1)), num(m.group(2)), num(m.group(3)) if m.group(3) else 0, None))
                elif p and p.group(1) in by_name and p.group(2) in by_name:
                    sb_regs.append((ident(cname), cname, 0, 0, 0, [by_name[p.group(1)], by_name[p.group(2)]]))
                else:
                    skipped.append((cname, expr))
            target = (sb_fields, sb_order, sb_conflicts, sb_unplaced, sb_ranges)
        else:
            target = (dsi_fields, dsi_order, dsi_conflicts, dsi_unplaced, dsi_ranges)
            if name == '(constants)':
                pass
            else:
                m = re.fullmatch(r'MB \+ \{A: ' + HEX + r', C: ' + HEX + r'\}', expr)
                t = re.fullmatch(r'\(_MIPI_MMIO_BASE\(display\) \+ ' + HEX + r'\)', expr)
                a = re.fullmatch(HEX, expr)
                if LATER.match(cname):
                    continue
                if m:
                    dsi_regs.append((ident(cname), cname, 'Display', 0, [num(m.group(1)), num(m.group(2))]))
                elif t:
                    dsi_regs.append((ident(cname), cname, 'Display', num(t.group(1)), None))
                elif a:
                    dsi_regs.append((ident(cname), cname, 'Absolute', num(a.group(1)), None))
                else:
                    skipped.append((cname, expr))
        fields, order, conflicts, unplaced, ranges = target
        for item in fields_cell.split('<br>'):
            item = item.strip()
            if not item:
                continue
            m = re.fullmatch(r'([A-Za-z][A-Za-z0-9_]*) (\[\d+(?::\d+)?\])', item)
            if m:
                r = field_range(m.group(2))
                ranges[m.group(1)] = r
                add_field(fields, order, conflicts, m.group(1), ('field', r) if r[1] > 1 else ('bits', 1 << r[0]))
                continue
            m = re.fullmatch(r'([A-Za-z][A-Za-z0-9_]*) = (0x[0-9A-Fa-f]+|\d+)<<(\d+)', item)
            if m:
                add_field(fields, order, conflicts, m.group(1), ('bits', num(m.group(2)) << int(m.group(3))))
                continue
            m = re.fullmatch(r'([A-Za-z][A-Za-z0-9_]*) = (0x[0-9A-Fa-f]+|\d+) in ([A-Za-z0-9_]+)', item)
            if m:
                mask = ranges.get(m.group(3))
                v = num(m.group(2))
                if mask is None or v >= (1 << mask[1]):
                    unplaced.append((m.group(1), item))
                    continue
                add_field(fields, order, conflicts, m.group(1), ('bits', v << mask[0]))
                continue
            m = re.fullmatch(r'([A-Za-z][A-Za-z0-9_]*) = (0x[0-9A-Fa-f]+|\d+)', item)
            if m:
                add_field(fields, order, conflicts, m.group(1), ('value', num(m.group(2))))
                continue

    def emit_fields(out, fields, order):
        for key in order:
            cname, kind, value = fields[key]
            if kind == 'field':
                out.append('inline constexpr Field %s{%d, %d};   // %s' % (key, value[0], value[1], cname))
            else:
                out.append('inline constexpr uint32_t %s = 0x%Xu;   // %s' % (key, value & 0xFFFFFFFF, cname))

    out = [LICENSE, '',
           '// The Valleyview/Cherryview sideband and MIPI DSI registers of docs/Hardware/Intel/DisplayLegacy.Sideband.md. Generated from that file by',
           '// generate_registers.py beside this file, so that the two cannot drift: change the document and run the script again; do not edit this file.',
           '//',
           '// namespace sb: registers reached through the IOSF mailbox (IntelDisplayLegacySideband.hpp), as an address inside the unit. A DPIO register',
           '// of a PHY channel and TX lane is offset + channel * channel_stride + lane * lane_stride; the CHV_CMN_DW13/14/19 registers have one address',
           '// per channel in `table`. Which unit (DPIO, Punit, CCK, ...) a register belongs to is in the name. Plain constants of the IOSF table',
           '// (power-well indices, shifts and masks) are uint32_t.',
           '// namespace dsi: the MIPI DSI MMIO registers, as IntelDisplayLegacyRegisters.hpp Reg descriptors (instance 0 port A, 1 port C).',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"',
           '#include "Utility/Bounds.hpp"',
           '',
           'namespace hardware::intel_display_legacy::sb {',
           '',
           'using Field = driver::RegisterField;',
           '',
           'struct SbReg {',
           '  uint32_t offset;           // channel 0, lane 0',
           '  uint32_t channel_stride;   // 0: not per channel',
           '  uint32_t lane_stride;      // 0: not per lane',
           '  uint8_t table_count;       // > 0: the channel addresses are table[channel]',
           '  uint32_t table[2];',
           '};',
           '',
           '// The sideband address of `r` for a PHY channel (0 or 1) and TX lane (0 to 3). A channel or lane the register does not have stops the OS',
           '// (as an out-of-bounds ArrayView access does), never a stray PHY write.',
           '[[nodiscard]] inline uint32_t address(const SbReg& r, uint32_t channel = 0, uint32_t lane = 0) {',
           '  if (r.table_count) {',
           '    if (channel >= r.table_count) [[unlikely]] bounds_violation("intel_display_legacy sideband channel", channel, r.table_count);',
           '    if (lane != 0) [[unlikely]] bounds_violation("intel_display_legacy sideband lane", lane, 1);',
           '    return r.table[channel];',
           '  }',
           '  if ((r.channel_stride == 0 && channel != 0) || channel > 1) [[unlikely]] bounds_violation("intel_display_legacy sideband channel", channel, r.channel_stride ? 2 : 1);',
           '  if ((r.lane_stride == 0 && lane != 0) || lane > 3) [[unlikely]] bounds_violation("intel_display_legacy sideband lane", lane, r.lane_stride ? 4 : 1);',
           '  return r.offset + channel * r.channel_stride + lane * r.lane_stride;',
           '}',
           '']
    for key, cname, offset, cstride, lstride, table in sb_regs:
        if table:
            out.append('inline constexpr SbReg %s{0, 0, 0, %d, {%s}};   // %s' % (key, len(table), ', '.join('0x%X' % v for v in table), cname))
        else:
            out.append('inline constexpr SbReg %s{0x%X, 0x%X, 0x%X, 0, {}};   // %s' % (key, offset, cstride, lstride, cname))
    out.append('')
    out.append('// --- Constants of the IOSF unit table')
    for key, cname, value in sb_consts:
        out.append('inline constexpr uint32_t %s = 0x%Xu;   // %s' % (key, value, cname))
    out.append('')
    out.append('// --- Fields')
    emit_fields(out, sb_fields, sb_order)
    out.append('// Enumerated values whose field mask the document does not give:')
    for cname, expr in sb_unplaced:
        out.append('//   %s: %s' % (cname, expr.replace('`', '')))
    out.append('// Names defined twice with different values in the document (the first definition is kept):')
    for cname, expr in sb_conflicts:
        out.append('//   %s: %s' % (cname, expr.replace('`', '')))
    out.append('')
    out.append('inline constexpr uint32_t kRegisterCount = %d;' % len(sb_regs))
    out.append('')
    out.append('}  // namespace hardware::intel_display_legacy::sb')
    out.append('')
    out.append('namespace hardware::intel_display_legacy::dsi {')
    out.append('')
    out.append('using reg::Base;')
    out.append('using reg::Field;')
    out.append('using reg::Reg;')
    out.append('')
    for key, cname, base, offset, table in dsi_regs:
        if table:
            out.append('inline constexpr Reg %s{0x0, Base::%s, 0x0, 0, %d, {%s}};   // %s' % (key, base, len(table), ', '.join('0x%X' % v for v in table), cname))
        else:
            out.append('inline constexpr Reg %s{0x%X, Base::%s, 0x0, 0, 0, {}};   // %s' % (key, offset, base, cname))
    out.append('')
    out.append('// --- Fields')
    emit_fields(out, dsi_fields, dsi_order)
    out.append('// Enumerated values whose field mask the document does not give:')
    for cname, expr in dsi_unplaced:
        out.append('//   %s: %s' % (cname, expr.replace('`', '')))
    out.append('// Names defined twice with different values in the document (the first definition is kept):')
    for cname, expr in dsi_conflicts:
        out.append('//   %s: %s' % (cname, expr.replace('`', '')))
    out.append('// Rows the generator does not turn into a register:')
    for cname, expr in skipped:
        out.append('//   %s: %s' % (cname, expr.replace('`', '')))
    out.append('')
    out.append('inline constexpr uint32_t kRegisterCount = %d;' % len(dsi_regs))
    out.append('')
    out.append('}  // namespace hardware::intel_display_legacy::dsi')
    out.append('')
    return '\n'.join(out), len(sb_regs), len(dsi_regs)



# --- Companion tables: SDVO (Tables.md section 4, Sdvo.md), overlay (Overlay.md), TV encoder (Tv.md), DVO chips (Dvo.md) and the
# Valleyview/Cherryview SoC GPIO pads (Gpio.md).

DOCS = os.path.join(repo, 'docs/Hardware/Intel')


def read_doc(name):
    return open(os.path.join(DOCS, name), encoding='utf-8').read()


def sections(text):
    """Splits a document into (number, title, body) for every '## n.' section."""
    parts = re.split(r'^## (\d+)\. (.*)$', text, flags=re.M)
    out = []
    for i in range(1, len(parts), 3):
        out.append((int(parts[i]), parts[i + 1].strip(), parts[i + 2]))
    return out


def table_rows(body):
    """The data rows of the markdown tables in body (header and separator rows dropped), cells stripped, `\\|` kept as '|'."""
    rows = []
    lines = body.splitlines()
    for i, line in enumerate(lines):
        if not line.startswith('|'):
            continue
        if re.match(r'^\|[-|]+\|$', line):
            continue
        if i + 1 < len(lines) and re.match(r'^\|[-|]+\|$', lines[i + 1]):
            continue   # header row
        cells = re.split(r'(?<!\\)\|', line)[1:-1]
        rows.append([c.strip().replace('\\|', '|') for c in cells])
    return rows


def header_rows(body):
    """The header rows of the tables in body (the row before each separator)."""
    lines = body.splitlines()
    out = []
    for i, line in enumerate(lines):
        if i + 1 < len(lines) and re.match(r'^\|[-|]+\|$', lines[i + 1]) and line.startswith('|'):
            out.append([c.strip() for c in line.split('|')[1:-1]])
    return out


def untick(text):
    return text.strip().strip('`').strip()


def genmask(high, low):
    return ((1 << (high - low + 1)) - 1) << low


def field_prep(mask, value):
    shift = (mask & -mask).bit_length() - 1
    return (value << shift) & mask


class ConstantSet:
    """Name/value constants of one namespace. Values are C expressions over earlier names, evaluated here so the header holds numbers."""

    def __init__(self, strip_prefix=''):
        self.values = {}
        self.order = []
        self.conflicts = []
        self.strip_prefix = strip_prefix
        self.outside = {}

    def evaluate(self, expr):
        e = expr.replace('\\|', '|')
        e = re.sub(r'\b(0x[0-9A-Fa-f]+|\d+)[uUlL]+\b', r'\1', e)
        e = re.sub(r'\b_MMIO\(', '(', e)
        names = dict(self.outside)
        names.update(self.values)
        names.update({'REG_BIT': lambda n: 1 << n, 'REG_GENMASK': genmask, 'REG_FIELD_PREP': field_prep})
        for token in re.findall(r'\b[A-Za-z_][A-Za-z0-9_]*\b', e):
            if token not in names:
                raise KeyError('unknown name %s in %s' % (token, expr))
        value = eval(e, {'__builtins__': {}}, names)
        assert isinstance(value, int) and 0 <= value <= 0xFFFFFFFF, expr
        return value

    def add(self, name, expr):
        value = self.evaluate(expr)
        if name in self.values:
            if self.values[name] != value:
                self.conflicts.append((name, expr))
            return
        self.values[name] = value
        self.order.append((name, expr))

    def key(self, name):
        stripped = name
        if self.strip_prefix and name.startswith(self.strip_prefix) and len(name) > len(self.strip_prefix) and \
                name[len(self.strip_prefix)].isalpha():
            stripped = name[len(self.strip_prefix):]
        return ident(stripped)

    def emit(self, out):
        used = {}
        for name, expr in self.order:
            key = self.key(name)
            assert key not in used, (name, used.get(key))
            used[key] = name
            out.append('inline constexpr uint32_t %s = 0x%Xu;   // %s = %s' % (key, self.values[name], name, expr.replace('`', '')))
        if self.conflicts:
            out.append('// Names defined twice with different values in the document (the first definition is kept):')
            for name, expr in self.conflicts:
                out.append('//   %s: %s' % (name, expr))


def layout_namespace(out, name, rows):
    """A byte layout table (Field | Byte offset | Bits | Size) as ByteField constants and kSize."""
    out.append('namespace %s {' % name)
    total = None
    keys = set()
    for row in rows:
        field, offset, bits, size = row[0], row[1], row[2], row[3]
        if field == '(total)':
            total = num(offset)
            continue
        fname = untick(field)
        array = re.match(r'^([A-Za-z0-9_.]+)\[(\d+)\]$', fname)
        count = int(array.group(2)) if array else 1
        if array:
            fname = array.group(1)
        key = ident(fname.replace('.', '_'))
        assert key not in keys, (name, fname)
        keys.add(key)
        byte = num(offset)
        sm = re.match(r'^(\d+) (bits?|bytes?)$', size)
        assert sm, (name, size)
        width = int(sm.group(1)) * (8 if sm.group(2).startswith('byte') else 1)
        if bits == '-':
            low = 0
        else:
            bm = re.match(r'^(\d+)(?::(\d+))?$', bits)
            assert bm, bits
            high = int(bm.group(1))
            low = int(bm.group(2)) if bm.group(2) else high
            assert high - low + 1 == width, (name, fname, bits, size)
        assert width < 65536 and count >= 1
        out.append('inline constexpr ByteField %s{%d, %d, %d};   // %s%s' % (key, byte, low, width, untick(field), '' if count == 1 else ' (%d elements)' % count))
    assert total is not None, name
    out.append('inline constexpr uint32_t kSize = %d;' % total)
    out.append('}  // namespace %s' % name)
    out.append('')


def companion_header(title_lines, namespace, body):
    out = [LICENSE, '']
    out += ['// ' + t for t in title_lines]
    out.append('// Generated by generate_registers.py beside this file; do not edit.')
    out += ['#pragma once', '#include <stdint.h>', '']
    if 'ByteField' in '\n'.join(body):
        out += ['#include "IntelDisplayLegacyByteLayout.hpp"', '']
    out.append('namespace hardware::intel_display_legacy::%s {' % namespace)
    out.append('')
    out += body
    out.append('}  // namespace hardware::intel_display_legacy::%s' % namespace)
    out.append('')
    return '\n'.join(out)


def generate_byte_layout():
    out = [LICENSE, '',
           '// A field of a byte image (an SDVO argument or reply, the overlay register page): the byte it starts in, its lowest bit in that',
           '// byte, and its width in bits (a field wider than the bits left in its byte continues into the following bytes, little-endian).',
           '// Generated by generate_registers.py beside this file; do not edit.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::intel_display_legacy {',
           '',
           'struct ByteField {',
           '  uint16_t byte;',
           '  uint8_t bit;',
           '  uint16_t bits;',
           '};',
           '',
           '}  // namespace hardware::intel_display_legacy',
           '']
    return '\n'.join(out)


def generate_sdvo():
    body = []
    tables = read_doc('DisplayLegacy.Tables.md')
    section = [s for s in sections(tables) if s[0] == 4]
    assert section
    consts = ConstantSet('SDVO_')
    kinds = {}
    for row in table_rows(section[0][2]):
        name, value, kind = row
        consts.add(name, value)
        kinds[kind] = kinds.get(kind, 0) + 1
    body.append('// SDVO I2C registers, command status codes, opcodes and argument/reply values (DisplayLegacy.Tables.md section 4).')
    consts.emit(body)
    body.append('inline constexpr uint32_t kConstantCount = %d;' % len(consts.order))
    body.append('')
    body.append('// Argument and reply byte images (DisplayLegacy.Sdvo.md). Argument byte 0 goes to SDVO register 0x07, reply byte 0 comes from 0x0A.')
    count = 0
    for number, title, text in sections(read_doc('DisplayLegacy.Sdvo.md')):
        name = untick(title)
        short = name[len('intel_sdvo_'):] if name.startswith('intel_sdvo_') else name[len('sdvo_'):] if name.startswith('sdvo_') else name
        layout_namespace(body, 'layout_' + short, table_rows(text))
        count += 1
    body.append('inline constexpr uint32_t kLayoutCount = %d;' % count)
    body.append('')
    return companion_header(['The SDVO command interface: DisplayLegacy.Tables.md section 4 and DisplayLegacy.Sdvo.md (section 12.13 of the document).'],
                            'sdvo', body), len(consts.order), count


def matrix(rows, columns):
    out = []
    for row in rows:
        assert len(row) == columns + 1, row
        out.append([num(v) for v in row[1:]])
    return out


def generate_overlay():
    body = []
    secs = sections(read_doc('DisplayLegacy.Overlay.md'))
    by_number = {s[0]: s for s in secs}
    body.append('// The overlay register image in graphics memory (OVADD, MI_OVERLAY_FLIP point at it). Byte offsets.')
    layout_namespace(body, 'image', table_rows(by_number[1][2]))
    y = matrix(table_rows(by_number[2][2]), 5)
    uv = matrix(table_rows(by_number[3][2]), 3)
    assert len(y) == 17 and len(uv) == 17
    body.append('// Fixed horizontal filter coefficients, phase by phase: Y_HCOEFS u16 index phase * 5 + tap, UV_HCOEFS phase * 3 + tap.')
    body.append('inline constexpr uint16_t kYStaticHorizontalCoefficients[17][5] = {')
    for r in y:
        body.append('    {%s},' % ', '.join('0x%04X' % v for v in r))
    body.append('};')
    body.append('inline constexpr uint16_t kUvStaticHorizontalCoefficients[17][3] = {')
    for r in uv:
        body.append('    {%s},' % ', '.join('0x%04X' % v for v in r))
    body.append('};')
    body.append('')
    consts = ConstantSet()
    for name, value in table_rows(by_number[4][2]):
        consts.add(untick(name), untick(value))
    body.append('// Overlay command, configuration and size constants (DisplayLegacy.Overlay.md section 4).')
    consts.emit(body)
    body.append('')
    return companion_header(['The video overlay of Gen2 to i965 (DisplayLegacy.Overlay.md; section 5.3.1 of the document).'], 'overlay', body)


def generate_tv():
    body = []
    text = read_doc('DisplayLegacy.Tv.md')
    secs = {s[0]: s for s in sections(text)}
    # Section 4 first: the register constants are needed to resolve nothing else, but they belong at the top of the header.
    consts = ConstantSet('TV_')
    for name, value in table_rows(secs[4][2]):
        consts.add(untick(name), untick(value))
    body.append('// TV encoder registers and fields (DisplayLegacy.Tv.md section 4).')
    consts.emit(body)
    body.append('')
    # Section 2: colour conversion and level tables.
    csc_names = []
    level_names = []
    body.append('struct TvCsc {')
    body.append('  uint16_t ry, gy, by, ay, ru, gu, bu, au, rv, gv, bv, av;')
    body.append('};')
    body.append('struct TvLevels {')
    body.append('  uint16_t blank, black, burst;')
    body.append('};')
    for row in table_rows(secs[2][2]):
        name = untick(row[0])
        if len(row) == 13:
            csc_names.append(name)
            body.append('inline constexpr TvCsc %s{%s};' % (ident(name), ', '.join('0x%04X' % num(v) for v in row[1:])))
        else:
            assert len(row) == 4, row
            level_names.append(name)
            body.append('inline constexpr TvLevels %s{%s};' % (ident(name), ', '.join(str(num(v)) for v in row[1:])))
    assert len(csc_names) == 12 and len(level_names) == 11, (len(csc_names), len(level_names))
    body.append('')
    # Section 3: the filter table.
    filt = []
    for row in table_rows(secs[3][2]):
        start = num(row[0])
        assert start == len(filt), start
        filt += [num(v) for v in row[1:] if v]
    m = re.search(r'^(\d+) dwords, written in order: (\d+) to .*?the next (\d+) to .*?the next (\d+) to .*?the last (\d+) to', secs[3][2], re.S | re.M)
    assert m and int(m.group(1)) == len(filt) == 206, len(filt)
    parts = [int(m.group(i)) for i in range(2, 6)]
    assert sum(parts) == 206
    body.append('// The filter table (section 3): written in order to TV_H_LUMA, TV_H_CHROMA, TV_V_LUMA and TV_V_CHROMA.')
    body.append('inline constexpr uint32_t kFilterTable[%d] = {' % len(filt))
    for i in range(0, len(filt), 8):
        body.append('    %s,' % ', '.join('0x%08X' % v for v in filt[i:i + 8]))
    body.append('};')
    body.append('inline constexpr uint32_t kFilterHorizontalLuma = %d;' % parts[0])
    body.append('inline constexpr uint32_t kFilterHorizontalChroma = %d;' % parts[1])
    body.append('inline constexpr uint32_t kFilterVerticalLuma = %d;' % parts[2])
    body.append('inline constexpr uint32_t kFilterVerticalChroma = %d;' % parts[3])
    body.append('')
    # Section 1: the modes, one column per mode over several tables.
    sc_reset = {}
    for name, value in re.findall(r'`(_[A-Z0-9_]+|TV_SC_RESET_[A-Z0-9_]+)` = (\d)', secs[1][2]):
        full = name if name.startswith('TV_') else 'TV_SC_RESET' + name
        sc_reset[full] = int(value)
    assert len(sc_reset) == 4, sc_reset
    modes = []
    fields = []
    kinds = {}
    for header, block in zip(header_rows(secs[1][2]), re.split(r'^\| Field .*$', secs[1][2], flags=re.M)[1:]):
        names = header[1:]
        columns = [dict(name=n, values={}) for n in names]
        for row in table_rows(block):
            fname = untick(row[0])
            if fname not in fields:
                fields.append(fname)
            for col, value in zip(columns, row[1:]):
                col['values'][fname] = value
                if value in ('true', 'false'):
                    kinds[fname] = 'bool'
                elif value in sc_reset:
                    kinds[fname] = 'sc_reset'
                elif value in csc_names:
                    kinds[fname] = 'csc'
                elif value in level_names:
                    kinds[fname] = 'levels'
                elif value == 'filter_table':
                    kinds[fname] = 'filter'
                elif value != '-':
                    num(value)
                    kinds.setdefault(fname, 'int')
        modes += columns
    assert len(modes) == 15, len(modes)
    body.append('// The TV modes (section 1). Absent values are 0, false or nullptr.')
    body.append('struct TvMode {')
    body.append('  const char* name;')
    for f in fields:
        k = kinds.get(f, 'int')
        ctype = {'bool': 'bool', 'sc_reset': 'uint8_t', 'csc': 'const TvCsc*', 'levels': 'const TvLevels*', 'filter': 'const uint32_t*',
                 'int': 'uint32_t'}[k]
        body.append('  %s %s;' % (ctype, f))
    body.append('};')
    body.append('inline constexpr TvMode kTvModes[%d] = {' % len(modes))
    for mode in modes:
        vals = ['"%s"' % mode['name']]
        for f in fields:
            k = kinds.get(f, 'int')
            v = mode['values'].get(f, '-')
            if v == '-':
                vals.append({'bool': 'false', 'csc': 'nullptr', 'levels': 'nullptr', 'filter': 'nullptr'}.get(k, '0'))
            elif k == 'bool':
                vals.append(v)
            elif k == 'sc_reset':
                vals.append(str(sc_reset[v]))
            elif k in ('csc', 'levels'):
                vals.append('&' + ident(v))
            elif k == 'filter':
                vals.append('kFilterTable')
            else:
                vals.append(str(num(v)))
        body.append('    {%s},' % ', '.join(vals))
    body.append('};')
    body.append('')
    return companion_header(['The TV encoder of i915GM, i945GM, i965GM and GM45 (DisplayLegacy.Tv.md; section 12.13.4 of the document).'], 'tv', body), len(modes)


def generate_dvo():
    body = []
    secs = sections(read_doc('DisplayLegacy.Dvo.md'))
    chip_names = {1: ('port', ''), 2: ('sil164', ''), 3: ('ch7xxx', ''), 4: ('tfp410', ''), 5: ('ivch', ''), 6: ('ch7017', ''),
                  7: ('ns2501', '')}
    sets = {}
    for number, title, text in secs:
        if number in chip_names:
            ns, prefix = chip_names[number]
            consts = ConstantSet(prefix)
            for row in table_rows(text):
                consts.add(untick(row[0]), untick(row[1]))
            sets[number] = consts
            body.append('// %s' % title.replace('`', ''))
            body.append('namespace %s {' % ns)
            consts.emit(body)
            body.append('}  // namespace %s' % ns)
            body.append('')
    ns2501 = sets[7]
    by_number = {s[0]: s for s in secs}
    # NS2501 modes (section 8): one column per mode.
    header = header_rows(by_number[8][2])[0]
    rows = table_rows(by_number[8][2])
    fields = [untick(r[0]) for r in rows]
    body.append('namespace ns2501 {')
    body.append('// Per-mode configuration (section 8).')
    body.append('struct Mode {')
    body.append('  uint16_t width;')
    body.append('  uint16_t height;')
    for f in fields:
        body.append('  uint32_t %s;' % f)
    body.append('};')
    body.append('inline constexpr Mode kModes[%d] = {' % (len(header) - 1))
    for col, name in enumerate(header[1:]):
        w, h = name.split('x')
        vals = [w, h]
        for r in rows:
            vals.append('0x%X' % ns2501.evaluate(r[col + 1]))
        body.append('    {%s},   // %s' % (', '.join(vals), name))
    body.append('};')
    for number, key in ((9, 'kInitialWrites'), (10, 'kModeAgnosticWrites')):
        pairs = table_rows(by_number[number][2])
        body.append('// %s, in this order.' % by_number[number][1].replace('`', ''))
        body.append('inline constexpr uint8_t %s[%d][2] = {' % (key, len(pairs)))
        for index, (order, register, value) in enumerate(pairs):
            assert int(order) == index
            body.append('    {0x%02X, 0x%02X},' % (num(register), num(value)))
        body.append('};')
    body.append('}  // namespace ns2501')
    body.append('')
    addresses = re.findall(r'0x[0-9a-fA-F]+', by_number[11][2].split(':', 1)[1])
    body.append('namespace ivch {')
    body.append('// Registers saved at init and restored on reset, in restore order (section 11); the last one is VR10.')
    body.append('inline constexpr uint8_t kBackupAddresses[%d] = {%s};' % (len(addresses), ', '.join('0x%02X' % num(a) for a in addresses)))
    body.append('}  // namespace ivch')
    body.append('')
    return companion_header(['The DVO port and its encoder chips SiI164, CH7xxx, TFP410, IVCH, CH7017 and NS2501 (DisplayLegacy.Dvo.md;',
                             'section 12.13.3 of the document).'], 'dvo', body)


def generate_gpio():
    body = []
    secs = sections(read_doc('DisplayLegacy.Gpio.md'))
    body.append('// Valleyview: the VBT GPIO number is the pin; pad registers at community base + pad * 16 (CONF0 +0, CONF1 +4, VAL +8).')
    body.append('struct ValleyviewPad {')
    body.append('  uint8_t pin;')
    body.append('  uint8_t pad;')
    body.append('  const char* name;')
    body.append('};')
    body.append('// Cherryview: PADCTRL0 at community base + offset, PADCTRL1 at + 4. The VBT v3+ index is the community base index + pin.')
    body.append('struct CherryviewPad {')
    body.append('  uint8_t pin;')
    body.append('  uint16_t vbt_index;')
    body.append('  uint16_t padctrl0;')
    body.append('  const char* name;')
    body.append('};')
    body.append('struct CherryviewCommunity {')
    body.append('  uint8_t acpi_uid;')
    body.append('  uint16_t vbt_base;')
    body.append('  const CherryviewPad* pads;')
    body.append('  uint8_t pad_count;')
    body.append('};')
    body.append('')
    communities = []
    for number, title, text in secs:
        rows = table_rows(text)
        if number == 1:
            m = re.search(r'`(INT33FC)`, `_UID` (\d+)', title)
            assert m
            body.append('inline constexpr uint8_t kValleyviewNorthCoreUid = %s;   // ACPI %s' % (m.group(2), m.group(1)))
            body.append('inline constexpr ValleyviewPad kValleyviewNorthCore[%d] = {' % len(rows))
            for index, (pin, name, pad) in enumerate(rows):
                pm = re.match(r'^(\d+) \(byte (0x[0-9A-F]+)\)$', pad)
                assert pm and int(pin) == index and int(pm.group(1)) * 16 == num(pm.group(2)), pad
                body.append('    {%s, %s, "%s"},' % (pin, pm.group(1), name))
            body.append('};')
            continue
        m = re.search(r'^Cherryview (\w+) community \(ACPI `INT33FF`, `_UID` (\d+); VBT v3\+ index = (\d+) \+ pin\)$', title)
        assert m, title
        key = 'kCherryview' + m.group(1)
        uid, base = int(m.group(2)), int(m.group(3))
        body.append('inline constexpr CherryviewPad %s[%d] = {' % (key, len(rows)))
        for pin, index, name, offset in rows:
            p = int(pin)
            assert int(index) == base + p, (pin, index)
            assert num(offset) == 0x4400 + 0x400 * (p // 15) + 8 * (p % 15), (pin, offset)
            body.append('    {%d, %d, 0x%04X, "%s"},' % (p, int(index), num(offset), name))
        body.append('};')
        communities.append((uid, base, key, len(rows), m.group(1)))
    body.append('// Ordered by VBT base index.')
    communities.sort(key=lambda c: c[1])
    body.append('inline constexpr CherryviewCommunity kCherryviewCommunities[%d] = {' % len(communities))
    for uid, base, key, count, name in communities:
        body.append('    {%d, %d, %s, %d},   // %s' % (uid, base, key, count, name))
    body.append('};')
    body.append('')
    return companion_header(['The Valleyview/Cherryview SoC GPIO pads that VBT MIPI sequences name (DisplayLegacy.Gpio.md; section 12.22.2 of',
                             'the document).'], 'gpio', body)


def generate_audio():
    """HDMI audio: the AUD_CONFIG pixel clock index and the N/CTS tables (DisplaySkylakeAndLater.md 12.16.7, which DisplayLegacy.md
    section 12.25 refers to)."""
    text = read_doc('DisplaySkylakeAndLater.md')
    start = text.index('#### 12.16.7 Audio')
    end = text.index('\n#### ', start + 1)
    body_text = text[start:end]
    # Split into the tables: each starts at a header row followed by a separator.
    lines = body_text.splitlines()
    tables = []
    for i, line in enumerate(lines):
        if i + 1 < len(lines) and line.startswith('|') and re.match(r'^\|[-|]+\|$', lines[i + 1]):
            header = [c.strip() for c in line.split('|')[1:-1]]
            rows = []
            j = i + 2
            while j < len(lines) and lines[j].startswith('|'):
                rows.append([c.strip() for c in lines[j].split('|')[1:-1]])
                j += 1
            # The paragraph before the table names its colour depth.
            k = i - 1
            while k >= 0 and not lines[k].strip():
                k -= 1
            tables.append((lines[k] if k >= 0 else '', header, rows))
    index_tables = [t for t in tables if t[1] == ['Index', 'Pixel clock (kHz)']]
    assert len(index_tables) == 1
    clocks = [(int(r[1]), int(r[0])) for r in index_tables[0][2]]
    assert [c[1] for c in clocks] == list(range(len(clocks)))
    n_tables = [t for t in tables if t[1] and t[1][0] == 'Sample rate (Hz)']
    assert len(n_tables) == 3
    entries = []
    for title, header, rows in n_tables:
        m = re.match(r'^(\d+) bpc \((\d+) bpp\)', title)
        assert m, title
        bpp = int(m.group(2))
        tmds = [int(h) for h in header[1:]]
        for row in rows:
            rate = int(row[0])
            assert len(row) == len(tmds) + 1, row
            for clock, cell in zip(tmds, row[1:]):
                n, cts = [int(v.strip()) for v in cell.split('/')]
                entries.append((bpp, clock, rate, n, cts))
    body = []
    body.append('// AUD_CONFIG bits 19:16: the index of an exact HDMI pixel clock (kHz). A clock not listed uses index 1 (25200).')
    body.append('struct PixelClockIndex {')
    body.append('  uint32_t khz;')
    body.append('  uint8_t index;')
    body.append('};')
    body.append('inline constexpr PixelClockIndex kPixelClocks[%d] = {' % len(clocks))
    for khz, index in clocks:
        body.append('    {%d, %d},' % (khz, index))
    body.append('};')
    body.append('inline constexpr uint8_t kDefaultPixelClockIndex = 1;')
    body.append('')
    body.append('// HDMI audio N (and the CTS the sink measures, for reference) by pipe depth, TMDS clock and sample rate. Other clocks: the')
    body.append('// hardware chooses N from the pixel clock index.')
    body.append('struct HdmiN {')
    body.append('  uint8_t bpp;')
    body.append('  uint32_t tmds_khz;')
    body.append('  uint32_t sample_rate_hz;')
    body.append('  uint32_t n;')
    body.append('  uint32_t cts;')
    body.append('};')
    body.append('inline constexpr HdmiN kHdmiN[%d] = {' % len(entries))
    for e in entries:
        body.append('    {%d, %d, %d, %d, %d},' % e)
    body.append('};')
    body.append('')
    return companion_header(['HDMI audio clock recovery for AUD_CONFIG (DisplayLegacy.md section 12.25, tables of DisplaySkylakeAndLater.md 12.16.7).'],
                            'audio', body), len(clocks), len(entries)


def generate_vbt():
    """The VBT byte layouts and constants (DisplaySkylakeAndLater.Vbt.md, which DisplayLegacy.md section 8 points to): every
    structure as VbtField constants (byte, lowest bit, width, element count and stride, first and last BDB version), every
    constant and enumeration value."""
    text = read_doc('DisplaySkylakeAndLater.Vbt.md')
    top = re.split(r'^## (.*)$', text, flags=re.M)
    parts = {top[i].strip(): top[i + 1] for i in range(1, len(top), 2)}
    body = []
    body.append('// A field of a VBT structure. `bits` is the width of one element (0 for an element wider than 64 bits, read as bytes);')
    body.append('// `count` elements follow each other `stride` bytes apart. `min_bdb`/`max_bdb` are the BDB versions that define it (0 = any).')
    body.append('struct VbtField {')
    body.append('  uint16_t byte;')
    body.append('  uint8_t bit;')
    body.append('  uint8_t bits;')
    body.append('  uint16_t count;')
    body.append('  uint16_t stride;')
    body.append('  uint16_t min_bdb;')
    body.append('  uint16_t max_bdb;')
    body.append('};')
    body.append('')
    consts = ConstantSet()
    consts.outside = {'BIT_U32': lambda n: 1 << n}
    for row in table_rows(parts['Constants']):
        consts.add(untick(row[0]), untick(row[1]))
    for sub in re.split(r'^#### ', parts['Enumerations'], flags=re.M)[1:]:
        for row in table_rows(sub):
            consts.add(untick(row[0]), untick(row[1]))
    body.append('// Constants and enumeration values.')
    consts.emit(body)
    body.append('')
    struct_count = 0
    field_count = 0
    for sub in re.split(r'^#### ', parts['Structures'], flags=re.M)[1:]:
        name = sub.splitlines()[0].strip()
        m = re.search(r'^(struct|union), (\d+) bytes\.', sub, flags=re.M)
        assert m, name
        total = int(m.group(2))
        out = ['namespace %s {' % name, 'inline constexpr uint32_t kSize = %d;' % total]
        keys = set()
        for row in table_rows(sub):
            off, size, field, ftype, bdb = row[0], row[1], untick(row[2]), untick(row[3]), row[4].strip()
            if field.startswith('(') or ftype in ('struct', 'union'):
                continue
            key = ident(field)
            if key in keys:
                out.append('// %s: a second field of this name in a union, left out' % field)
                continue
            keys.add(key)
            lo_v, hi_v = 0, 0
            if bdb:
                bm = re.match(r'^(\d+)(?:\+|-(\d+))$', bdb)
                assert bm, (name, bdb)
                lo_v = int(bm.group(1))
                hi_v = int(bm.group(2)) if bm.group(2) else 0
            base = num(off)
            sm = re.match(r'^bits? (\d+)(?::(\d+))?$', size)
            if sm:
                high = int(sm.group(1))
                low = int(sm.group(2)) if sm.group(2) else high
                width = high - low + 1
                assert width <= 32, (name, field)
                out.append('inline constexpr VbtField %s{%d, %d, %d, 1, 0, %d, %d};' % (key, base + low // 8, low % 8, width, lo_v, hi_v))
            else:
                nbytes = int(size)
                am = re.match(r'^[A-Za-z0-9_]+\[(?:[A-Z_]+ = )?(\d*)\]$', ftype)
                count = 1
                if am:
                    count = int(am.group(1)) if am.group(1) else 0
                if count == 0:   # variable tail
                    out.append('inline constexpr VbtField %s{%d, 0, 0, 0, 0, %d, %d};   // variable-length tail' % (key, base, lo_v, hi_v))
                    field_count += 1
                    continue
                assert nbytes % count == 0, (name, field)
                stride = nbytes // count
                bits = stride * 8 if stride <= 8 and re.match(r'^u(8|16|32|64)', ftype) else 0
                if bits == 64:
                    bits = 0
                out.append('inline constexpr VbtField %s{%d, 0, %d, %d, %d, %d, %d};   // %s' % (key, base, bits, count, stride, lo_v, hi_v, ftype))
            field_count += 1
        out.append('}  // namespace %s' % name)
        out.append('')
        body += out
        struct_count += 1
    return companion_header(['The Video BIOS Table layout: DisplaySkylakeAndLater.Vbt.md (DisplayLegacy.md section 8 refers to it).'],
                            'vbt', body), len(consts.order), struct_count, field_count


def generate_dsi():
    """The DSI PLL M-divider LFSR codes of section 12.22 (the table after "9-bit LFSR code"), index M - 62."""
    text = read_doc('DisplayLegacy.md')
    start = text.index('9-bit LFSR code')
    body = text[start:text.index('6. Resulting pixel clock', start)]
    codes = []
    first = None
    for row in table_rows(body):
        low, high = [int(x) for x in re.match(r'^(\d+) to (\d+)$', row[0]).groups()]
        values = [int(v) for v in row[1].split(',')]
        assert len(values) == high - low + 1, row
        if first is None:
            first = low
        assert low == first + len(codes), row
        codes += values
    assert first == 62 and len(codes) == 39 and all(0 < c < 512 for c in codes) and len(set(codes)) == len(codes)
    out = ['// The DSI PLL M divider as a 9-bit LFSR code (DisplayLegacy.md section 12.22, DSI PLL step 5), index M - kLfsrFirstM.',
           'inline constexpr uint32_t kLfsrFirstM = %d;' % first,
           'inline constexpr uint16_t kLfsr[%d] = {' % len(codes)]
    for i in range(0, len(codes), 10):
        out.append('    ' + ', '.join(str(c) for c in codes[i:i + 10]) + ',')
    out += ['};', '']
    return companion_header(['The DSI PLL tables of DisplayLegacy.md section 12.22.'], 'dsi_tables', out), len(codes)


def write_companions():
    vbt, vbt_consts, vbt_structs, vbt_fields = generate_vbt()
    open(os.path.join(here, 'IntelDisplayLegacyVbtTables.hpp'), 'w', encoding='utf-8').write(vbt)
    print('IntelDisplayLegacyVbtTables.hpp: %d constants, %d structures, %d fields' % (vbt_consts, vbt_structs, vbt_fields))
    open(os.path.join(here, 'IntelDisplayLegacyByteLayout.hpp'), 'w', encoding='utf-8').write(generate_byte_layout())
    sdvo, sdvo_consts, sdvo_layouts = generate_sdvo()
    open(os.path.join(here, 'IntelDisplayLegacySdvoTables.hpp'), 'w', encoding='utf-8').write(sdvo)
    open(os.path.join(here, 'IntelDisplayLegacyOverlayTables.hpp'), 'w', encoding='utf-8').write(generate_overlay())
    tv, tv_modes = generate_tv()
    open(os.path.join(here, 'IntelDisplayLegacyTvTables.hpp'), 'w', encoding='utf-8').write(tv)
    open(os.path.join(here, 'IntelDisplayLegacyDvoTables.hpp'), 'w', encoding='utf-8').write(generate_dvo())
    open(os.path.join(here, 'IntelDisplayLegacyGpioTables.hpp'), 'w', encoding='utf-8').write(generate_gpio())
    audio, audio_clocks, audio_n = generate_audio()
    open(os.path.join(here, 'IntelDisplayLegacyAudioTables.hpp'), 'w', encoding='utf-8').write(audio)
    print('IntelDisplayLegacyAudioTables.hpp: %d pixel clocks, %d N values' % (audio_clocks, audio_n))
    dsi, dsi_codes = generate_dsi()
    open(os.path.join(here, 'IntelDisplayLegacyDsiTables.hpp'), 'w', encoding='utf-8').write(dsi)
    print('IntelDisplayLegacyDsiTables.hpp: %d LFSR codes' % dsi_codes)
    print('IntelDisplayLegacySdvoTables.hpp: %d constants, %d layouts; IntelDisplayLegacyTvTables.hpp: %d modes' % (sdvo_consts, sdvo_layouts, tv_modes))


def main():
    registers, register_count, field_count = generate_registers()
    open(os.path.join(here, 'IntelDisplayLegacyRegisters.hpp'), 'w', encoding='utf-8').write(registers)
    open(os.path.join(here, 'IntelDisplayLegacyTables.hpp'), 'w', encoding='utf-8').write(generate_tables())
    sideband, sb_count, dsi_count = generate_sideband()
    open(os.path.join(here, 'IntelDisplayLegacySidebandRegisters.hpp'), 'w', encoding='utf-8').write(sideband)
    print('IntelDisplayLegacyRegisters.hpp: %d registers, %d fields' % (register_count, field_count))
    print('IntelDisplayLegacySidebandRegisters.hpp: %d sideband registers, %d DSI registers' % (sb_count, dsi_count))
    write_companions()
    return 0


if __name__ == '__main__':
    sys.exit(main())

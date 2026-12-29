#!/usr/bin/env python3
# Writes AmdGfx9RasTables.hpp from docs/Hardware/AMD/Vega.Ras.md: the GFX RAS (EDC) counter registers and counter fields of Vega 20,
# Arcturus and Aldebaran (sections 1-3), the translation-cache (UTC) index/count groups (section 4) and the Aldebaran MMHUB 1.7 counters
# (section 6). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_ras.py
# The companion is the specification: change it and run this again; never edit the generated header by hand. The script fails when a
# table's row count disagrees with its heading, a field names a register its chip does not list, two fields of one register overlap,
# a bit range leaves the 32-bit register, or a UTC row cannot be read.
import os
import re
import sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
SOURCE = os.path.join(repo, 'docs', 'Hardware', 'AMD', 'Vega.Ras.md')
OUTPUT = os.path.join(root, 'AmdGfx9RasTables.hpp')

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

CHIPS = [('1. Vega 20 (GC 9.4.0)', 'vega20'), ('2. Arcturus (GC 9.4.1)', 'arcturus'), ('3. Aldebaran (GC 9.4.2)', 'aldebaran')]


def fail(message):
    sys.stderr.write('generate_ras.py: ' + message + '\n')
    sys.exit(1)


def cells(line):
    return [c.strip() for c in line.strip().strip('|').split('|')]


def sections(text):
    # '## ' headings -> list of lines; '### ' sub-headings -> (title, lines) inside.
    out = {}
    current = None
    for line in text.splitlines():
        if line.startswith('## '):
            current = line[3:].strip()
            out[current] = []
        elif current is not None:
            out[current].append(line)
    return out


def tables(lines):
    # Every table under a '### Title (N)' heading or, without one, under the section: list of (title, count, rows).
    result = []
    title, count, rows, in_table = None, None, [], False
    for line in lines:
        if line.startswith('### '):
            if rows:
                result.append((title, count, rows))
            m = re.match(r'### (.*?) \((\d+)\)$', line)
            title, count = (m.group(1), int(m.group(2))) if m else (line[4:].strip(), None)
            rows, in_table = [], False
            continue
        if line.startswith('|'):
            c = cells(line)
            if not in_table:
                in_table = True
                header = c
                continue
            if all(re.fullmatch(r'-+:?|:?-+:?', x) for x in c):
                continue
            rows.append((header, c))
        else:
            if in_table and rows:
                result.append((title, count, rows))
                rows, count = [], None
                title = None
            in_table = False
    if rows:
        result.append((title, count, rows))
    return result


def bits(text, where):
    # 'NAME (hi:lo)' or 'NAME (n)' -> (name, shift, width); '' -> None.
    if text == '' or text == '(none read)':
        return None
    m = re.fullmatch(r'([A-Z0-9_]+) \((\d+)(?::(\d+))?\)', text)
    if not m:
        fail('%s: cannot read the field "%s"' % (where, text))
    hi = int(m.group(2))
    lo = int(m.group(3)) if m.group(3) is not None else hi
    if lo > hi or hi > 31:
        fail('%s: bad bit range in "%s"' % (where, text))
    return (m.group(1), lo, hi - lo + 1)


def range_bits(text, where):
    if text in ('', '(none read)'):
        return None
    m = re.fullmatch(r'(\d+):(\d+)', text)
    if not m:
        fail('%s: cannot read the bit range "%s"' % (where, text))
    hi, lo = int(m.group(1)), int(m.group(2))
    if lo > hi or hi > 31:
        fail('%s: bad bit range "%s"' % (where, text))
    return (lo, hi - lo + 1)


def reg_cell(text, where):
    m = re.fullmatch(r'`([A-Z0-9_]+)` (0x[0-9A-F]{4})', text)
    if not m:
        fail('%s: cannot read the register "%s"' % (where, text))
    return m.group(1), int(m.group(2), 16)


def name_cell(text, where):
    m = re.fullmatch(r'`([A-Z0-9_]+)`', text)
    if not m:
        fail('%s: cannot read the register name "%s"' % (where, text))
    return m.group(1)


def check_overlap(fields, where):
    used = {}
    for f in fields:
        for part in (f['sec'], f['ded']):
            if part is None:
                continue
            for b in range(part[1], part[1] + part[2]):
                key = (f['reg'], b)
                if key in used:
                    fail('%s: bit %d of %s is in two fields (%s, %s)' % (where, b, f['reg'], used[key], f['name']))
                used[key] = f['name']


def parse_chip(lines, chip):
    regs, fields = None, None
    for title, count, rows in tables(lines):
        if title == 'Counter registers':
            regs = []
            for header, c in rows:
                if len(c) != 5:
                    fail('%s: register row %s' % (chip, c))
                regs.append({'name': name_cell(c[0], chip), 'segment': int(c[1]), 'offset': int(c[2], 16), 'ses': int(c[3]),
                             'instances': int(c[4])})
            if len(regs) != count:
                fail('%s: %d register rows, heading says %d' % (chip, len(regs), count))
        elif title == 'Counter fields':
            fields = []
            for header, c in rows:
                if len(c) != 4:
                    fail('%s: field row %s' % (chip, c))
                sec = bits(c[2], chip)
                ded = bits(c[3], chip)
                if sec is None and ded is None:
                    fail('%s: field row with neither column: %s' % (chip, c))
                fields.append({'name': c[0], 'reg': name_cell(c[1], chip), 'sec': sec, 'ded': ded})
            if len(fields) != count:
                fail('%s: %d field rows, heading says %d' % (chip, len(fields), count))
    if regs is None or fields is None:
        fail('%s: missing a table' % chip)
    names = [r['name'] for r in regs]
    if len(set(names)) != len(names):
        fail('%s: a register is listed twice' % chip)
    for r in regs:
        if r['segment'] not in (0, 1) or r['ses'] < 1 or r['ses'] > 8 or r['instances'] < 1 or r['instances'] > 255:
            fail('%s: bad register row %s' % (chip, r['name']))
    for f in fields:
        if f['reg'] not in names:
            fail('%s: field %s names %s, which the register table does not list' % (chip, f['name'], f['reg']))
    check_overlap(fields, chip)
    return regs, fields


def parse_utc(lines):
    legacy, aldebaran = [], []
    for title, count, rows in tables(lines):
        for header, c in rows:
            if header[0] == 'Chip':
                if len(c) != 7:
                    fail('UTC row %s' % c)
                index_name, index = reg_cell(c[2], 'UTC')
                count_name, cnt = reg_cell(c[3], 'UTC')
                legacy.append({'chip': c[0], 'group': c[1], 'index': index, 'count': cnt, 'memories': int(c[4]),
                               'sec': range_bits(c[5], 'UTC'), 'ded': range_bits(c[6], 'UTC'), 'index_name': index_name,
                               'count_name': count_name})
            elif header[0] == 'Group':
                if len(c) != 9:
                    fail('UTC row %s' % c)
                index_name, index = reg_cell(c[4], 'UTC')
                count_name, cnt = reg_cell(c[5], 'UTC')
                m = re.fullmatch(r'bit (\d+)', c[8])
                if not m:
                    fail('UTC WRITE_COUNTERS "%s"' % c[8])
                aldebaran.append({'group': c[0], 'banks': int(c[1]), 'ways': int(c[2]), 'blocks': int(c[3]), 'index': index,
                                  'count': cnt, 'sec': range_bits(c[6], 'UTC'), 'ded': range_bits(c[7], 'UTC'),
                                  'write': int(m.group(1)), 'index_name': index_name, 'count_name': count_name})
    if not legacy or not aldebaran:
        fail('UTC: missing a table')
    for g in legacy:
        if g['chip'] not in ('Vega 20', 'Arcturus') or g['sec'] is None or g['memories'] < 1 or g['memories'] > 255:
            fail('UTC: bad row %s' % g['group'])
    for g in aldebaran:
        total = g['banks'] * g['ways'] * g['blocks']
        if total < 1 or total > 255 or g['sec'] is None or g['ded'] is None or g['write'] > 31:
            fail('UTC: bad Aldebaran row %s' % g['group'])
    return legacy, aldebaran


def parse_mmhub(lines):
    regs, fields = [], []
    for title, count, rows in tables(lines):
        for header, c in rows:
            if header[0] == 'Register':
                regs.append({'name': name_cell(c[0], 'MMHUB'), 'segment': int(c[1]), 'offset': int(c[2], 16)})
            elif header[0] == 'Sub-block':
                fields.append({'name': c[0], 'reg': name_cell(c[1], 'MMHUB'), 'sec': bits(c[2], 'MMHUB'), 'ded': bits(c[3], 'MMHUB')})
    names = [r['name'] for r in regs]
    if not regs or not fields or len(set(names)) != len(names):
        fail('MMHUB: bad tables')
    for r in regs:
        if r['segment'] != 0:
            fail('MMHUB: %s is not in segment 0' % r['name'])
    for f in fields:
        if f['reg'] not in names:
            fail('MMHUB: field %s names an unlisted register %s' % (f['name'], f['reg']))
        if f['sec'] is None and f['ded'] is None:
            fail('MMHUB: field %s has neither column' % f['name'])
    check_overlap(fields, 'MMHUB')
    return regs, fields


def part(p):
    return '0, 0' if p is None else '%d, %d' % (p[1], p[2])


def rpart(p):
    return '0, 0' if p is None else '%d, %d' % (p[0], p[1])


def emit_fields(out, ns, regs, fields, with_segment=True):
    names = [r['name'] for r in regs]
    out.append('inline constexpr CounterRegister kRegisters[] = {')
    for r in regs:
        if with_segment:
            out.append('    {%d, 0x%04X, %d, %d},   // %s' % (r['segment'], r['offset'], r['ses'], r['instances'], r['name']))
        else:
            out.append('    {%d, 0x%04X, 1, 1},   // %s' % (r['segment'], r['offset'], r['name']))
    out.append('};')
    out.append('inline constexpr const char* kRegisterNames[] = {')
    for r in regs:
        out.append('    "%s",' % r['name'])
    out.append('};')
    out.append('inline constexpr CounterField kFields[] = {')
    for f in fields:
        out.append('    {%d, %s, %s},   // %s' % (names.index(f['reg']), part(f['sec']), part(f['ded']), f['name']))
    out.append('};')
    out.append('inline constexpr const char* kFieldNames[] = {')
    for f in fields:
        out.append('    "%s",' % f['name'])
    out.append('};')
    out.append('static_assert(sizeof(kRegisters) / sizeof(kRegisters[0]) == %d);' % len(regs))
    out.append('static_assert(sizeof(kFields) / sizeof(kFields[0]) == %d);' % len(fields))


def main():
    text = open(SOURCE, encoding='utf-8').read()
    secs = sections(text)
    out = [LICENSE, '',
           '// Generated by generate_ras.py from docs/Hardware/AMD/Vega.Ras.md. Do not edit: change the companion and run the script.',
           '// Register offsets are dword offsets in the block segment the row names; bit fields are (shift, width), width 0 = none.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_gfx9::ras {', '',
           '// One counter register: read for every SE below `ses` and every instance below `instances` (Vega.Ras.md reading rule).',
           'struct CounterRegister {',
           '  uint8_t segment;', '  uint16_t offset;', '  uint8_t ses;', '  uint8_t instances;', '};',
           '// One SEC/DED (or SED) field of a counter register (`reg` indexes the chip\'s register table).',
           'struct CounterField {',
           '  uint8_t reg;', '  uint8_t sec_shift, sec_width;', '  uint8_t ded_shift, ded_width;', '};',
           '// Vega 20 / Arcturus UTC group: index register, count register (both GC segment 0), memories, SEC and DED bits.',
           'struct UtcGroup {',
           '  uint16_t index_reg, count_reg;', '  uint8_t memories;', '  uint8_t sec_shift, sec_width;', '  uint8_t ded_shift, ded_width;',
           '};',
           '// Aldebaran UTC group: instance j = (bank x ways + way) x blocks + block; WRITE_COUNTERS clears after a read.',
           'struct UtcGroupBanked {',
           '  uint16_t index_reg, count_reg;', '  uint8_t banks, ways, blocks;', '  uint8_t sec_shift, sec_width;',
           '  uint8_t ded_shift, ded_width;', '  uint8_t write_counters_bit;', '};', '']
    for heading, ns in CHIPS:
        if heading not in secs:
            fail('missing section "%s"' % heading)
        regs, fields = parse_chip(secs[heading], ns)
        out.append('namespace %s {' % ns)
        emit_fields(out, ns, regs, fields)
        out.append('}  // namespace %s' % ns)
        out.append('')
    utc_heading = [h for h in secs if h.startswith('4. ')]
    if not utc_heading:
        fail('missing the UTC section')
    legacy, banked = parse_utc(secs[utc_heading[0]])
    for chip, ns in (('Vega 20', 'vega20'), ('Arcturus', 'arcturus')):
        groups = [g for g in legacy if g['chip'] == chip]
        out.append('namespace %s {' % ns)
        out.append('inline constexpr UtcGroup kUtcGroups[] = {')
        for g in groups:
            out.append('    {0x%04X, 0x%04X, %d, %s, %s},   // %s / %s: %s' % (g['index'], g['count'], g['memories'], rpart(g['sec']),
                                                                       rpart(g['ded']), g['index_name'], g['count_name'], g['group']))
        out.append('};')
        out.append('}  // namespace %s' % ns)
        out.append('')
    out.append('namespace aldebaran {')
    out.append('inline constexpr UtcGroupBanked kUtcGroups[] = {')
    for g in banked:
        out.append('    {0x%04X, 0x%04X, %d, %d, %d, %s, %s, %d},   // %s / %s: %s' % (
            g['index'], g['count'], g['banks'], g['ways'], g['blocks'], rpart(g['sec']), rpart(g['ded']), g['write'],
            g['index_name'], g['count_name'], g['group']))
    out.append('};')
    out.append('}  // namespace aldebaran')
    out.append('')
    mm_heading = [h for h in secs if h.startswith('6. ')]
    if not mm_heading:
        fail('missing the MMHUB section')
    mregs, mfields = parse_mmhub(secs[mm_heading[0]])
    out.append('// Aldebaran MMHUB 1.7 (MMHUB segment 0): read once each, not per SE.')
    out.append('namespace mmhub17 {')
    emit_fields(out, 'mmhub17', mregs, mfields, with_segment=False)
    out.append('}  // namespace mmhub17')
    out.append('')
    out.append('}  // namespace hardware::amd_gfx9::ras')
    out.append('')
    with open(OUTPUT, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))


main()

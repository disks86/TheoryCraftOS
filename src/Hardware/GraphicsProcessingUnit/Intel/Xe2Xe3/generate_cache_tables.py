#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify it under the terms of the GNU Affero General Public License as
# published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version. See
# <https://www.gnu.org/licenses/>.
#
# Writes IntelXe2CacheTables.hpp from the PAT tables of docs/Hardware/Intel/Xe2Xe3.md 9.5 and the MOCS table of 9.6. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/generate_cache_tables.py
#
# PAT, versions 20.xx/30.xx (and 35.10, whose extra rows say so): one row per index, or a row "a, b, c, d" whose cells are either one
# value for all or a list of one value per index. "(30.xx and 35.10 only)" or "(35.10 only)" after an index limits the row.
# PAT, version 35.11: the same with the columns CLOS, L3 policy, L4 policy, coherency.
# MOCS: the hex value in parentheses; "same" and "copy of entry 4" are resolved.
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
SOURCE = os.path.join(REPO, 'docs/Hardware/Intel/Xe2Xe3.md')
TARGET = os.path.join(HERE, 'IntelXe2CacheTables.hpp')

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

# Version groups a PAT row of the first table applies to.
V20, V30, V3510 = 1, 2, 4


def fail(message):
    sys.stderr.write('generate_cache_tables.py: ' + message + '\n')
    sys.exit(1)


def table_after(lines, marker):
    """The rows (lists of cells) of the first markdown table after the line starting with `marker`."""
    start = next((i for i, line in enumerate(lines) if line.startswith(marker)), None)
    if start is None:
        fail('marker not found: ' + marker)
    i = start + 1
    while i < len(lines) and not lines[i].startswith('|'):
        i += 1
    rows = []
    header = True
    while i < len(lines) and lines[i].startswith('|'):
        cells = [c.strip() for c in lines[i].strip().strip('|').split('|')]
        if header:
            header = False
        elif not set(''.join(cells)) <= set('-: '):
            rows.append(cells)
        i += 1
    if not rows:
        fail('empty table after ' + marker)
    return rows


def values(cell, count):
    parts = [p.strip() for p in cell.split(',')]
    if len(parts) == 1:
        return [int(parts[0], 0)] * count
    if len(parts) != count:
        fail('cell %r does not have %d values' % (cell, count))
    return [int(p, 0) for p in parts]


def indices(cell):
    m = re.match(r'^([\d, ]+?)\s*(\((.*)\))?$', cell)
    if not m:
        fail('bad index cell %r' % cell)
    numbers = [int(x) for x in m.group(1).replace(' ', '').split(',') if x]
    note = m.group(3) or ''
    if note == '':
        versions = V20 | V30 | V3510
    elif note == '30.xx and 35.10 only':
        versions = V30 | V3510
    elif note == '35.10 only':
        versions = V3510
    else:
        fail('unknown version note %r' % note)
    return numbers, versions


def main():
    with open(SOURCE, encoding='utf-8') as f:
        lines = f.read().split('\n')

    xe2 = []
    for cells in table_after(lines, 'Values for graphics versions 20.xx and 30.xx'):
        numbers, versions = indices(cells[0])
        n = len(numbers)
        cols = [values(cells[c], n) for c in range(1, 7)]
        for k, index in enumerate(numbers):
            xe2.append((index, versions) + tuple(col[k] for col in cols) + (cells[7] if len(cells) > 7 else '',))
    seen = {}
    for row in xe2:
        if row[0] in seen and seen[row[0]] & row[1]:
            fail('PAT index %d listed twice' % row[0])
        seen[row[0]] = seen.get(row[0], 0) | row[1]

    xpc = []
    for cells in table_after(lines, 'Version 35.11 (Crescent Island) has no compression bit'):
        numbers, _ = indices(cells[0])
        n = len(numbers)
        cols = [values(cells[c], n) for c in range(1, 5)]
        for k, index in enumerate(numbers):
            xpc.append((index,) + tuple(col[k] for col in cols))

    mocs_rows = table_after(lines, '| Index | Lunar Lake, Battlemage, Panther Lake, Nova Lake | Crescent Island |')
    mocs = {}
    for cells in mocs_rows:
        idx = cells[0]
        m = re.match(r'^(\d+)( to (\d+))?$', idx)
        if not m:
            fail('bad MOCS index %r' % idx)
        first = int(m.group(1))
        last = int(m.group(3) or first)
        for col, name in ((1, 'xe2'), (2, 'cri')):
            text = cells[col]
            hexes = re.findall(r'\((0x[0-9A-Fa-f]+)\)', text)
            for i in range(first, last + 1):
                if hexes:
                    mocs[(name, i)] = int(hexes[0], 16)
                elif text == 'same':
                    mocs[(name, i)] = mocs[('xe2', i)]
                elif text.startswith('copy of entry '):
                    mocs[(name, i)] = mocs[(name, int(text.split()[-1]))]
                else:
                    fail('bad MOCS cell %r' % text)
    for name in ('xe2', 'cri'):
        for i in range(16):
            if (name, i) not in mocs:
                fail('MOCS %s entry %d missing' % (name, i))

    out = [LICENSE, '',
           '// The PAT tables of docs/Hardware/Intel/Xe2Xe3.md 9.5 and the MOCS tables of 9.6. Generated by generate_cache_tables.py beside',
           '// this file: change the document and generate again; do not edit this file.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_xe2::cache {', '',
           'enum : uint8_t { kPatV20 = 1, kPatV30 = 2, kPatV3510 = 4 };', '',
           'struct PatRow {',
           '  uint8_t index;',
           '  uint8_t versions;      // kPatV20 | kPatV30 | kPatV3510: the graphics versions that have the entry',
           '  uint8_t no_promote, compression, l3_class, l3_policy, l4_policy, coherency;',
           '};', '',
           '// Graphics 20.xx, 30.xx and 35.10 (rows marked for later versions only carry their version bits). Indices not listed are reserved.',
           'inline constexpr PatRow kXe2Pat[] = {']
    for r in xe2:
        out.append('    {%d, %d, %d, %d, %d, %d, %d, %d},%s' % (r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], ('   // ' + r[8]) if r[8] else ''))
    out += ['};', '', 'struct PatRowXpc {', '  uint8_t index;', '  uint8_t l3_class, l3_policy, l4_policy, coherency;', '};', '',
            '// Graphics 35.11 (no compression bit). Indices not listed are reserved.', 'inline constexpr PatRowXpc kXe3pXpcPat[] = {']
    for r in xpc:
        out.append('    {%d, %d, %d, %d, %d},' % r)
    out += ['};', '', '// MOCS entries 0 to 15 (9.6).']
    for name, cname, what in (('xe2', 'kXe2Mocs', 'Lunar Lake, Battlemage, Panther Lake, Nova Lake'), ('cri', 'kCrescentIslandMocs', 'Crescent Island')):
        out.append('inline constexpr uint16_t %s[16] = {   // %s' % (cname, what))
        out.append('    ' + ', '.join('0x%03X' % mocs[(name, i)] for i in range(16)) + ',')
        out.append('};')
    out += ['', '}  // namespace hardware::intel_xe2::cache', '']
    text = '\n'.join(out)
    with open(TARGET, 'w', encoding='utf-8') as f:
        f.write(text)
    print('wrote %s: %d PAT rows (Xe2), %d (35.11), 2 MOCS tables' % (os.path.relpath(TARGET, REPO), len(xe2), len(xpc)))


if __name__ == '__main__':
    main()

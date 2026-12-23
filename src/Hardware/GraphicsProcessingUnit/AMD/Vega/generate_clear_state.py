#!/usr/bin/env python3
# Writes AmdGfx9ClearStateTable.hpp from the "Clear-state context register defaults" section of docs/Hardware/AMD/Vega.GoldenRegisters.md
# (Vega.md 7.9). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_clear_state.py
# The companion is the specification: change it and run this again; never edit the generated header by hand.
#
# Checks (any failure stops the script without writing): every extent of the summary table has its section; every row of a section
# lies inside the extent; the rows cover the extent's dwords exactly once, in order, with no hole; a run row's register count matches
# its byte range; every dword is in the context register range 0xA000-0xA3FF.
import os
import re
import sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))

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

CONTEXT_START, CONTEXT_END = 0xA000, 0xA400


def fail(message):
    sys.stderr.write('generate_clear_state.py: ' + message + '\n')
    sys.exit(1)


text = open(os.path.join(repo, 'docs/Hardware/AMD/Vega.GoldenRegisters.md')).read()
start = text.find('## Clear-state context register defaults')
if start < 0:
    fail('no clear-state section')
section = text[start:]

SUMMARY = re.compile(r'^\| (\d+) \| 0x([0-9A-Fa-f]+) \| (\d+) \|$')
HEADING = re.compile(r'^### Extent (\d+): dwords 0x([0-9A-Fa-f]+)-0x([0-9A-Fa-f]+)$')
RUN = re.compile(r'^\| 0x([0-9A-Fa-f]+)-0x([0-9A-Fa-f]+) \| (\d+) registers \((.*)\) \| (0x[0-9A-Fa-f]+|0) \|$')
ONE = re.compile(r'^\| 0x([0-9A-Fa-f]+) \| ([\w()]+(?: \w+)*) \| (0x[0-9A-Fa-f]+|0) \|$')

summary = []
extents = {}
current = None
for line in section.splitlines():
    m = SUMMARY.match(line)
    if m and current is None:
        summary.append((int(m.group(1)), int(m.group(2), 16), int(m.group(3))))
        continue
    m = HEADING.match(line)
    if m:
        current = int(m.group(1))
        if current in extents:
            fail('extent %d twice' % current)
        extents[current] = {'first': int(m.group(2), 16), 'last': int(m.group(3), 16), 'rows': []}
        continue
    if current is None or not line.startswith('| 0x'):
        continue
    m = RUN.match(line)
    if m:
        lo, hi, count, value = int(m.group(1), 16), int(m.group(2), 16), int(m.group(3)), int(m.group(5), 16)
        if lo % 4 or hi % 4 or hi < lo or (hi - lo) // 4 + 1 != count:
            fail('extent %d: run row %s does not hold %d registers' % (current, line, count))
        extents[current]['rows'].append((lo // 4, count, value, line))
        continue
    m = ONE.match(line)
    if m:
        address, value = int(m.group(1), 16), int(m.group(3), 16)
        if address % 4:
            fail('extent %d: unaligned row %s' % (current, line))
        extents[current]['rows'].append((address // 4, 1, value, line))
        continue
    fail('extent %d: row not understood: %s' % (current, line))

if not summary:
    fail('no extent summary table')
if sorted(extents) != [n for n, _, _ in summary]:
    fail('the summary lists extents %s, the sections %s' % ([n for n, _, _ in summary], sorted(extents)))

tables = []
for number, first, count in summary:
    extent = extents[number]
    if extent['first'] != first or extent['last'] != first + count - 1:
        fail('extent %d: heading 0x%X-0x%X does not match the summary (0x%X, %d)' % (number, extent['first'], extent['last'], first, count))
    if first < CONTEXT_START or first + count > CONTEXT_END:
        fail('extent %d lies outside the context register range' % number)
    values = []
    expected = first
    for dword, n, value, line in extent['rows']:
        if dword != expected:
            fail('extent %d: row %s starts at dword 0x%X, expected 0x%X (hole or overlap)' % (number, line, dword, expected))
        values.extend([value] * n)
        expected += n
    if expected != first + count:
        fail('extent %d: the rows end at dword 0x%X, the extent at 0x%X' % (number, expected, first + count))
    tables.append((number, first, values))

out = [LICENSE, '',
       '// The clear-state context register defaults of docs/Hardware/AMD/Vega.GoldenRegisters.md ("Clear-state context register defaults",',
       '// Vega.md 7.9): one array of values per extent, and the extent table (first context register as a dword index, the values).',
       '// Generated by generate_clear_state.py beside this file, which checks that the rows of each extent cover it without a hole;',
       '// do not edit this file.',
       '#pragma once',
       '#include <stdint.h>',
       '#include "Utility/ArrayView.hpp"',
       '',
       'namespace hardware::amd_gfx9::clear_state {',
       '',
       'inline constexpr uint32_t kContextStart = 0x%X;   // the context register range starts here (dword index)' % CONTEXT_START,
       'inline constexpr uint32_t kContextEnd = 0x%X;' % CONTEXT_END,
       '']
total = 0
for number, first, values in tables:
    out.append('inline constexpr uint32_t kExtent%dValues[%d] = {' % (number, len(values)))
    for i in range(0, len(values), 8):
        out.append('    ' + ', '.join('0x%08X' % v for v in values[i:i + 8]) + ',')
    out.append('};')
    total += len(values)
out.append('')
out.append('struct Extent {')
out.append('  uint32_t first;               // dword index of the first register (0xA000 and up)')
out.append('  ArrayView<const uint32_t> values;')
out.append('};')
out.append('inline constexpr uint32_t kExtentCount = %d;' % len(tables))
out.append('inline constexpr uint32_t kRegisterCount = %d;   // values in all extents' % total)
out.append('inline constexpr uint32_t kExtentSizes[kExtentCount] = {%s};   // values per extent, for constant sizes' % ', '.join(str(len(v)) for _, _, v in tables))
out.append('inline const Extent kExtents[kExtentCount] = {')
for number, first, values in tables:
    out.append('    {0x%X, ArrayView<const uint32_t>(kExtent%dValues, %d)},' % (first, number, len(values)))
out.append('};')
out.append('')
out.append('}  // namespace hardware::amd_gfx9::clear_state')
out.append('')
open(os.path.join(root, 'AmdGfx9ClearStateTable.hpp'), 'w').write('\n'.join(out))
print('AmdGfx9ClearStateTable.hpp: %d extents, %d registers' % (len(tables), total))

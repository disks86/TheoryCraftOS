#!/usr/bin/env python3
# Writes IntelDisplaySklBufTransTables.hpp from the BufferTranslations companion of docs/Hardware/Intel/DisplaySkylakeAndLater.md
# (section 12.5.3): every DDI buffer translation table, one row per signal level, with its default HDMI entry. The selection rules of
# the companion's first table are code (IntelDisplaySklBufTrans.cpp), not data: they are conditions, not values.
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/generate_buffer_translations.py
#
# The column layout of a table is recognised from its header row; a header this script does not know is an error, so a new table
# kind in the document cannot be read as the wrong one.
import os, re, sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
SOURCE = os.path.join(repo, 'docs', 'Hardware', 'Intel', 'DisplaySkylakeAndLater.BufferTranslations.md')
OUTPUT = os.path.join(root, 'IntelDisplaySklBufTransTables.hpp')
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

# Header columns after "Level" -> (kind, C++ comment naming the columns).
KINDS = {
    ('trans1 (`DDI_BUF_TRANS_LO`)', 'trans2 (`DDI_BUF_TRANS_HI`)', 'I-boost'): ('Hsw', 'trans1 (LO), trans2 (HI), I-boost'),
    ('margin', 'scale', 'enable', 'de-emphasis'): ('Bxt', 'margin, unique transition scale, scale enable, de-emphasis'),
    ('DW2 swing sel', 'DW7 N scalar', 'DW4 cursor coeff', 'DW4 post-cursor 2', 'DW4 post-cursor 1'):
        ('Combo', 'DW2 swing select, DW7 N scalar, DW4 cursor coefficient, DW4 post-cursor 2, DW4 post-cursor 1'),
    ('override 11:6', 'override 5:0', 'override 17:12'): ('Mg', 'TX_DRVCTRL override [11:6], [5:0], TX_SWINGCTRL override [17:12]'),
    ('vswing', 'preshoot', 'de-emphasis'): ('Dekel', 'vswing, preshoot, de-emphasis'),
    ('vswing', 'pre-cursor', 'post-cursor'): ('Snps', 'vswing (main), pre-cursor, post-cursor'),
    ('txswing', 'txswing level', 'pre-cursor', 'main cursor', 'post-cursor'):
        ('Lt', 'txswing, txswing level, pre-cursor, main cursor, post-cursor'),
}


def fail(message):
    sys.exit('generate_buffer_translations.py: ' + message)


def cells(line):
    return [c.strip() for c in line.strip().strip('|').split('|')]


def parse():
    with open(SOURCE, encoding='utf-8') as f:
        lines = [l.rstrip('\n') for l in f]
    try:
        start = lines.index('## Tables')
    except ValueError:
        fail('no "## Tables" section')
    tables, current = [], None
    for number, line in enumerate(lines[start + 1:], start + 2):
        heading = re.match(r'^### `([a-z0-9_]+)`$', line)
        if heading:
            current = {'name': heading.group(1), 'default_hdmi': None, 'kind': None, 'rows': [], 'line': number}
            tables.append(current)
            continue
        if current is None:
            continue
        default = re.match(r'^Default HDMI entry: (\d+)\.$', line)
        if default:
            current['default_hdmi'] = int(default.group(1))
            continue
        if not line.startswith('|') or line.startswith('|---'):
            continue
        row = cells(line)
        if row[0] == 'Level':
            key = tuple(row[1:])
            if key not in KINDS:
                fail('line %d: unknown column layout %r' % (number, key))
            current['kind'] = KINDS[key][0]
            current['columns'] = len(key)
            continue
        if current['kind'] is None:
            fail('line %d: a row before the header of %s' % (number, current['name']))
        if int(row[0]) != len(current['rows']):
            fail('line %d: level %s out of order in %s' % (number, row[0], current['name']))
        if len(row) - 1 != current['columns']:
            fail('line %d: %d values, header has %d' % (number, len(row) - 1, current['columns']))
        values = [int(v, 0) for v in row[1:]]
        for v in values:
            if v < 0 or v > 0xFFFFFFFF:
                fail('line %d: value out of range' % number)
        current['rows'].append(values)
    for t in tables:
        if not t['rows']:
            fail('table %s has no rows' % t['name'])
        if t['default_hdmi'] is not None and t['default_hdmi'] >= len(t['rows']):
            fail('table %s: default HDMI entry beyond the table' % t['name'])
    return tables


def camel(name):
    return 'k' + ''.join(part.capitalize() for part in name.split('_'))


def main():
    tables = parse()
    out = [LICENSE, '',
           '// The DDI buffer translation tables of the Intel display engine (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.5.3).',
           '// Generated from DisplaySkylakeAndLater.BufferTranslations.md by generate_buffer_translations.py beside this file: change',
           '// the document and generate again; do not edit this file.',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::intel_display_skl::buf_trans_tables {', '',
           '// The column layout of a table (the meaning of BufTransEntry::v[] per kind):']
    for key, (kind, comment) in KINDS.items():
        out.append('//   %-6s %s' % (kind, comment))
    out += ['enum class BufTransKind : uint8_t { %s };' % ', '.join(k for k, _ in KINDS.values()), '',
            'struct BufTransEntry {', '  uint32_t v[5];', '};',
            '// One table: `count` rows from kEntries[first]; default_hdmi is 0xFF for a table without a default HDMI entry.',
            'struct BufTransTableInfo {', '  BufTransKind kind;', '  uint8_t count;', '  uint8_t default_hdmi;', '  uint16_t first;',
            '  const char* name;', '};', '',
            'enum class BufTransTable : uint8_t {']
    for t in tables:
        out.append('  %s,' % camel(t['name'])[1:])
    out += ['};', 'inline constexpr uint32_t kTableCount = %d;' % len(tables), '', 'inline constexpr BufTransEntry kEntries[] = {']
    first = 0
    for t in tables:
        t['first'] = first
        for level, row in enumerate(t['rows']):
            padded = row + [0] * (5 - len(row))
            out.append('    {{%s}},   // %s level %d' % (', '.join('0x%X' % v for v in padded), t['name'], level))
            first += 1
    out += ['};', '', 'inline constexpr BufTransTableInfo kTables[kTableCount] = {']
    for t in tables:
        default = t['default_hdmi'] if t['default_hdmi'] is not None else 0xFF
        out.append('    {BufTransKind::%s, %d, %d, %d, "%s"},' % (t['kind'], len(t['rows']), default, t['first'], t['name']))
    out += ['};', '', 'static_assert(sizeof(kEntries) / sizeof(kEntries[0]) == %d);' % first, '',
            '}  // namespace hardware::intel_display_skl::buf_trans_tables', '']
    with open(OUTPUT, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))
    print('wrote %s: %d tables, %d rows' % (os.path.relpath(OUTPUT, repo), len(tables), first))


if __name__ == '__main__':
    main()

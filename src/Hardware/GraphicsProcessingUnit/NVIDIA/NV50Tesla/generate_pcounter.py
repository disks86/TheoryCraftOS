#!/usr/bin/env python3
# Writes Nv50PcounterSignals.hpp from section 7 of docs/Hardware/Nvidia/NV50Tesla.Pcounter.md (the PCOUNTER signal tables). Run from
# anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/generate_pcounter.py
# Generated, so that the table and the document cannot drift: change the document and generate again; do not edit the header.
#
# Every table of section 7 becomes rows of (name, one entry per chip). An entry is a range first-last, "absent" (`--`, and every chip
# the table has no column for) or "unknown" (`??`). The G96 entry `r28` of PVP2.CG_IFACE_DISABLE is taken as unknown: the document says
# only that it is "most likely 28". The memory-clock row spelled `PCOUNTER,USER` is the PCOUNTER.USER row (a typo in the source table).
# The shader-clock domain is a list (Signals | Chips | Meaning); its "MPC groups 0, 1, 2, 3" become the rows MPC0 to MPC3.
import os
import re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
doc = open(os.path.join(repo, 'docs', 'Hardware', 'Nvidia', 'NV50Tesla.Pcounter.md'), encoding='utf-8').read().splitlines()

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

# The chip columns, in the order of the generated entry arrays (Nv50PcounterColumn).
CHIPS = ['G80', 'G84', 'G86', 'G92', 'G94', 'G96', 'G98', 'G200', 'MCP77', 'MCP79', 'GT215', 'GT216', 'GT218', 'MCP89']
GT215_PLUS = ['GT215', 'GT216', 'GT218', 'MCP89']
# The tables of section 7, by heading, and the enumerator of Nv50PcounterTable each becomes.
TABLES = [
    ('### Host clock', 'Host'),
    ('### Core clock A', 'CoreA'),
    ('### Core clock B', 'CoreB'),
    ('### Shader clock', 'Shader'),
    ('### Memory clock', 'Memory'),
    ('### Core clock C', 'CoreC'),
    ('### Vdec clock (VP2)', 'VdecVp2'),
    ('### Vdec clock (VP3/VP4)', 'VdecVp3'),
    ('### Core clock D', 'CoreD'),
]
ABSENT = 0xffff
UNKNOWN = 0xfffe


def section_lines(title):
    start = None
    for i, line in enumerate(doc):
        if line.strip() == title:
            start = i + 1
            break
    if start is None:
        raise SystemExit('section not found: ' + title)
    out = []
    for line in doc[start:]:
        if line.startswith('#'):
            break
        out.append(line)
    return out


def cells(line):
    return [c.strip() for c in line.strip().strip('|').split('|')]


def entry(text, where):
    if text == '--':
        return ABSENT
    if text == '??' or text == 'r28':
        return UNKNOWN
    m = re.fullmatch(r'([0-9a-f]{2})(?:-([0-9a-f]{2}))?', text)
    if not m:
        raise SystemExit('%s: cannot read the signal entry %r' % (where, text))
    first = int(m.group(1), 16)
    last = int(m.group(2), 16) if m.group(2) else first
    if last < first:
        raise SystemExit('%s: range %r runs backwards' % (where, text))
    return first | (last << 8)


def table_rows(title):
    lines = [l for l in section_lines(title) if l.startswith('|')]
    if len(lines) < 3:
        raise SystemExit('no table under ' + title)
    header = cells(lines[0])
    rows = []
    unnamed = 0
    for l in section_lines(title):
        m = re.match(r'Unnamed signals listed by envytools in this domain: (\d+)\.', l.strip())
        if m:
            unnamed = int(m.group(1))
    if header[0] == 'Signals':
        # The shader clock's list form.
        for l in lines[2:]:
            signals, chips, meaning = cells(l)
            parts = [p.strip() for p in signals.split(',')]
            if chips == 'all':
                columns = CHIPS
            elif chips == 'GT215+':
                columns = GT215_PLUS
            elif chips == 'G80':
                columns = ['G80']
            elif chips == 'G84+':
                columns = [c for c in CHIPS if c != 'G80']
            else:
                raise SystemExit('%s: unknown chip list %r' % (title, chips))
            if meaning.startswith('MPC groups'):
                names = ['MPC%d' % i for i in range(len(parts))]
            else:
                names = [meaning] * len(parts)
            for name, part in zip(names, parts):
                value = entry(part, title)
                found = [r for r in rows if r[0] == name]
                if found:
                    row = found[0]
                else:
                    row = [name, [ABSENT] * len(CHIPS)]
                    rows.append(row)
                for c in columns:
                    row[1][CHIPS.index(c)] = value
        return [(n, e) for n, e in rows], unnamed
    if header[0] != 'Signal':
        raise SystemExit('%s: unexpected header %r' % (title, header))
    columns = header[1:]
    for c in columns:
        if c not in CHIPS:
            raise SystemExit('%s: unknown chip column %r' % (title, c))
    for l in lines[2:]:
        row = cells(l)
        if len(row) != len(header):
            raise SystemExit('%s: row %r has %d cells, header %d' % (title, row[0], len(row), len(header)))
        name = row[0].replace('PCOUNTER,USER', 'PCOUNTER.USER')
        entries = [ABSENT] * len(CHIPS)
        for c, text in zip(columns, row[1:]):
            entries[CHIPS.index(c)] = entry(text, title + ' ' + name)
        rows.append((name, entries))
    return rows, unnamed


out = [LICENSE, '',
       '// GENERATED by generate_pcounter.py from section 7 of docs/Hardware/Nvidia/NV50Tesla.Pcounter.md. Do not edit: change the',
       '// document and run the script again.',
       '#pragma once', '#include <stdint.h>', '',
       'namespace hardware::nv_nv50 {', '',
       '// The chip columns of the signal tables.',
       'enum class Nv50PcounterColumn : uint8_t { ' + ', '.join('%s = %d' % (c.capitalize() if not c[0].isdigit() else c, i) for i, c in enumerate(CHIPS)) + ' };',
       'inline constexpr uint32_t kNv50PcounterColumns = %d;' % len(CHIPS), '',
       '// The tables of section 7: one per clock, two for the video decoder clock (VP2 chips and VP3/VP4 chips).',
       'enum class Nv50PcounterTable : uint8_t { ' + ', '.join('%s = %d' % (t[1], i) for i, t in enumerate(TABLES)) + ' };',
       'inline constexpr uint32_t kNv50PcounterTables = %d;' % len(TABLES), '',
       '// An entry: first | last << 8, or one of these two.',
       'inline constexpr uint16_t kNv50PcounterAbsent = 0x%04x;    // `--` or no column: the chip has no such signal' % ABSENT,
       'inline constexpr uint16_t kNv50PcounterUnknown = 0x%04x;   // `??`: envytools did not find it on that chip' % UNKNOWN, '',
       'struct Nv50PcounterSignalRow {',
       '  Nv50PcounterTable table;',
       '  const char* name;',
       '  uint16_t at[kNv50PcounterColumns];',
       '};', '',
       'inline constexpr Nv50PcounterSignalRow kNv50PcounterSignals[] = {']
counts = []
unnamed_counts = []
total = 0
for title, enum in TABLES:
    rows, unnamed = table_rows(title)
    if not any(n == 'PCOUNTER.TRAILER' for n, _ in rows):
        raise SystemExit(title + ': no PCOUNTER.TRAILER row')
    counts.append((enum, total, len(rows)))
    unnamed_counts.append(unnamed)
    total += len(rows)
    for name, entries in rows:
        out.append('    {Nv50PcounterTable::%s, "%s", {%s}},' % (enum, name, ', '.join('0x%04x' % e for e in entries)))
out.append('};')
out.append('inline constexpr uint32_t kNv50PcounterSignalRows = %d;' % total)
out.append('')
out.append('// Where each table\'s rows start in kNv50PcounterSignals and how many it has, by Nv50PcounterTable.')
out.append('struct Nv50PcounterTableSpan {')
out.append('  uint16_t first, count;')
out.append('  uint16_t unnamed;   // signals envytools lists without a name (counted, not listed)')
out.append('};')
out.append('inline constexpr Nv50PcounterTableSpan kNv50PcounterTableSpans[kNv50PcounterTables] = {')
for (enum, first, count), unnamed in zip(counts, unnamed_counts):
    out.append('    {%d, %d, %d},   // %s' % (first, count, unnamed, enum))
out.append('};')
out.append('')
out.append('}  // namespace hardware::nv_nv50')
out.append('')

target = os.path.join(here, 'Nv50PcounterSignals.hpp')
with open(target, 'w', encoding='utf-8') as f:
    f.write('\n'.join(out))
print('wrote %s: %d rows in %d tables' % (target, total, len(TABLES)))

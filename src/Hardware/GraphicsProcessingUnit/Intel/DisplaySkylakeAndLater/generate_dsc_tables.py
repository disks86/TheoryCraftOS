#!/usr/bin/env python3
# Writes IntelDisplaySklDscTables.hpp from the DscTables companion of docs/Hardware/Intel/DisplaySkylakeAndLater.md (12.10.3): the
# range QP tables of version 13+ (minimum and maximum QP per range for 4:4:4 and native 4:2:0 at 8, 10 and 12 bpc), the RC buffer
# thresholds, and the recommended rate-control sets used below version 13 (the DSC 1.1 pre-SCR table and the DSC 1.2 4:4:4 table).
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/generate_dsc_tables.py
#
# Every table is checked for shape (15 ranges, the column headings the companion states) so a damaged companion is an error here.
import os, re, sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
SOURCE = os.path.join(repo, 'docs', 'Hardware', 'Intel', 'DisplaySkylakeAndLater.DscTables.md')
OUTPUT = os.path.join(root, 'IntelDisplaySklDscTables.hpp')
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


def fail(message):
    sys.exit('generate_dsc_tables.py: ' + message)


def cells(line):
    return [c.strip() for c in line.strip().strip('|').split('|')]


def read_sections(text):
    """Heading -> list of table rows (each a list of cells), the separator row dropped."""
    sections, heading, rows = {}, None, []
    for line in text.splitlines():
        if line.startswith('#'):
            if heading is not None:
                sections[heading] = rows
            heading, rows = line.lstrip('#').strip(), []
        elif line.startswith('|') and heading is not None:
            row = cells(line)
            if all(re.fullmatch(r'-+', c) for c in row):
                continue
            rows.append(row)
    if heading is not None:
        sections[heading] = rows
    return sections


def qp_table(sections, kind, fmt, bpc):
    heading = '%s QP, %s, %d bpc' % (kind, fmt, bpc)
    rows = sections.get(heading)
    if not rows:
        fail('missing table "%s"' % heading)
    header, body = rows[0], rows[1:]
    if header[0] != 'range' or len(body) != 15:
        fail('"%s": expected a range column and 15 rows' % heading)
    columns = header[1:]
    if fmt == '4:4:4':
        expect = [('%g' % (6 + 0.5 * i)) for i in range(len(columns))]
    else:
        expect = [str(8 + i) for i in range(len(columns))]
    if columns != expect:
        fail('"%s": unexpected columns %s' % (heading, columns))
    table = []
    for n, row in enumerate(body):
        if row[0] != str(n) or len(row) != len(columns) + 1:
            fail('"%s": bad row %d' % (heading, n))
        values = [int(v) for v in row[1:]]
        if any(v < 0 or v > 31 for v in values):
            fail('"%s": QP out of range in row %d' % (heading, n))
        table.append(values)
    return table


def thresholds(sections):
    rows = sections.get('2. RC buffer thresholds')
    if not rows or len(rows) != 3 or rows[1][0] != 'Bits' or rows[2][0] != 'Value / 64':
        fail('RC buffer threshold table not as expected')
    bits = [int(v) for v in rows[1][1:]]
    scaled = [int(v) for v in rows[2][1:]]
    if len(bits) != 14 or any(b // 64 != s for b, s in zip(bits, scaled)):
        fail('RC buffer thresholds: 14 values whose /64 column agrees expected')
    return bits


def presets(sections, prefix):
    heading = next((h for h in sections if h.startswith(prefix)), None)
    if heading is None:
        fail('missing section "%s"' % prefix)
    rows = sections[heading]
    if rows[0][0] != 'bpp':
        fail('"%s": unexpected header' % heading)
    out = []
    for row in rows[1:]:
        if len(row) != 10:
            fail('"%s": bad row %s' % (heading, row))
        bpp, bpc, xmit, flbpg, init_off, fmin, fmax, l0, l1 = (int(v) for v in row[:9])
        ranges = []
        for r in row[9].split(','):
            parts = r.strip().split('/')
            if len(parts) != 3:
                fail('"%s": bad range "%s"' % (heading, r))
            lo, hi, off = (int(p) for p in parts)
            if not (0 <= lo <= hi <= 31 and -32 <= off <= 31):
                fail('"%s": range out of bounds "%s"' % (heading, r))
            ranges.append((lo, hi, off))
        if len(ranges) != 15:
            fail('"%s": %d ranges in bpp %d bpc %d' % (heading, len(ranges), bpp, bpc))
        out.append((bpp, bpc, xmit, flbpg, init_off, fmin, fmax, l0, l1, ranges))
    return out


def emit_qp(name, table):
    cols = len(table[0])
    lines = ['inline constexpr uint8_t %s[15][%d] = {' % (name, cols)]
    for row in table:
        lines.append('    {' + ', '.join(str(v) for v in row) + '},')
    lines.append('};')
    return lines


def emit_presets(name, rows):
    lines = ['inline constexpr DscRcPreset %s[] = {' % name]
    for bpp, bpc, xmit, flbpg, init_off, fmin, fmax, l0, l1, ranges in rows:
        r = ', '.join('{%d, %d, %d}' % x for x in ranges)
        lines.append('    {%d, %d, %d, %d, %d, %d, %d, %d, %d, {%s}},' % (bpp, bpc, xmit, flbpg, init_off, fmin, fmax, l0, l1, r))
    lines.append('};')
    return lines


def main():
    with open(SOURCE, encoding='utf-8') as f:
        sections = read_sections(f.read())
    out = [LICENSE, '',
           '// Generated by generate_dsc_tables.py from docs/Hardware/Intel/DisplaySkylakeAndLater.DscTables.md. Do not edit.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_display_skl::dsc {', '',
           'struct DscRangeEntry {', '  uint8_t min_qp, max_qp;', '  int8_t bpg_offset;', '};',
           'struct DscRcPreset {', '  uint8_t bpp, bpc;', '  uint16_t initial_xmit_delay;', '  uint8_t first_line_bpg_offset;',
           '  uint16_t initial_offset;', '  uint8_t flatness_min_qp, flatness_max_qp, quant_incr_limit0, quant_incr_limit1;',
           '  DscRangeEntry ranges[15];', '};', '',
           '// Section 1: QP tables. 4:4:4 columns start at 6.0 bpp in steps of 0.5; native 4:2:0 columns at 8 (doubled) bpp in steps of 1.']
    for fmt, tag in (('4:4:4', '444'), ('4:2:0', '420')):
        for bpc in (8, 10, 12):
            for kind in ('Minimum', 'Maximum'):
                name = 'k%sQp%sBpc%d' % ('Min' if kind == 'Minimum' else 'Max', tag, bpc)
                out += emit_qp(name, qp_table(sections, kind, fmt, bpc))
    bits = thresholds(sections)
    out += ['', '// Section 2: the RC buffer thresholds in bits (the registers and the PPS carry bits / 64).',
            'inline constexpr uint16_t kRcBufThreshBits[14] = {' + ', '.join(str(b) for b in bits) + '};', '']
    out += ['// Section 3: DSC 1.1 values before the fractional-bpp underflow SCR (below version 13, 8 and 12 bpp at 8/10/12 bpc).']
    out += emit_presets('kRcPresetsDsc11PreScr', presets(sections, '3. '))
    out += ['', '// Section 4: DSC 1.2 4:4:4 values (below version 13 otherwise, and DSI panels with DSC 1.1).']
    out += emit_presets('kRcPresetsDsc12', presets(sections, '4. '))
    out += ['', '}  // namespace hardware::intel_display_skl::dsc', '']
    with open(OUTPUT, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))


if __name__ == '__main__':
    main()

#!/usr/bin/env python3
# Writes IntelXeHpgVideoTables.hpp from docs/Hardware/Intel/XeHPG.VideoProgramming.md:
#  - section 1: the VDBOX registers (offset from the engine base and name; GPR0-GPR15 as one entry of 16 dwords; the AV1 encode block
#    of eight registers one entry each), and the VDENC block offset;
#  - section 4.1: the per-CTB cache-line counts `c` of the HEVC intra and SAO buffers ([buffer][chroma row][a][b]) and the SAO
#    tile-column counts given in the text;
#  - section 5.1: the VP9 cache-line multipliers per chroma format and bit depth;
#  - section 6.1: the 38 AVP buffers in AvpBufferType order with their W and E columns and the size class of their formula.
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_video.py
# The generator stops on anything it cannot read.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
source = os.path.join(repo, 'docs/Hardware/Intel/XeHPG.VideoProgramming.md')
target = os.path.join(here, 'IntelXeHpgVideoTables.hpp')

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
    sys.stderr.write('generate_video.py: %s\n' % message)
    sys.exit(1)


def section(text, heading):
    m = re.search(r'^(#+) %s\s.*?$(.*?)(?=^#{2,3} \d)' % re.escape(heading), text, re.M | re.S)
    if not m:
        fail('no section %s' % heading)
    return m.group(2)


def table_rows(block):
    rows = []
    for line in block.splitlines():
        if not line.startswith('| ') or line.startswith('|---'):
            continue
        rows.append([c.strip() for c in line.strip().strip('|').split('|')])
    return rows


def registers(text):
    body = section(text, '1.')
    out = []
    for cells in table_rows(body):
        if len(cells) != 3 or cells[0].startswith('Offset'):
            continue
        offsets = re.findall(r'0x[0-9a-fA-F]+', cells[0])
        names = cells[1]
        if not offsets:
            fail('register row without offset: %r' % cells)
        if '-' in cells[0] and ',' not in cells[0] and len(offsets) == 2:
            first, last = int(offsets[0], 16), int(offsets[1], 16)
            if names.startswith('GPR0-GPR15'):
                if last - first != 16 * 8 - 4 or first % 4:
                    fail('GPR range %x-%x is not 16 qwords' % (first, last))
                out.append(('GPR0', first, 32))
                continue
            parts = [p.strip() for p in names.split(',')]
            parts[-1] = parts[-1].split(' ')[-1] if parts[-1].startswith('and ') else parts[-1]
            full = []
            prefix = parts[0].split('_BITSTREAM')[0] + '_'   # AVP_ENC_
            for p in parts:
                if p.startswith('_'):
                    full.append(full[-1] + p)
                elif not p.startswith(prefix):
                    full.append(prefix + p)
                else:
                    full.append(p)
            if (last - first) // 4 + 1 != len(full):
                fail('range %s holds %d dwords but names %d registers' % (cells[0], (last - first) // 4 + 1, len(full)))
            for i, n in enumerate(full):
                out.append((n, first + 4 * i, 1))
            continue
        m = re.match(r'^(\S+) \(and (\S+)\)$', names)
        if m:
            parts = [m.group(1), m.group(1) + '_' + m.group(2)]
        else:
            parts = [p.strip() for p in names.split(',')]
            for i in range(1, len(parts)):
                if parts[i].startswith('_'):
                    base = parts[0].rsplit('_', 1)[0]
                    parts[i] = base + parts[i]
        if len(parts) != len(offsets):
            fail('register row %r: %d offsets, %d names' % (cells, len(offsets), len(parts)))
        for n, o in zip(parts, offsets):
            if not re.match(r'^[A-Z0-9_]+$', n):
                fail('register name %r' % n)
            out.append((n, int(o, 16), 1))
    m = re.search(r'VDENC registers start at `(0x[0-9a-f]+)` from the VDBOX base', body)
    if not m:
        fail('no VDENC base')
    return out, int(m.group(1), 16)


def hevc_tables(text):
    body = section(text, '4.1')
    rows = []
    for cells in table_rows(body):
        if len(cells) == 8 and cells[0] not in ('Buffer',):
            values = [int(c) for c in cells[2:]]
            rows.append((cells[0], cells[1], values))
    wanted = [('intra up-right column', '4:2:0, 4:2:2'), ('intra up-right column', '4:4:4'),
              ('intra left recon column', '4:2:0'), ('intra left recon column', '4:2:2, 4:4:4'),
              ('SAO line', '4:2:0, 4:2:2'), ('SAO line', '4:4:4'),
              ('SAO tile line', '4:2:0, 4:2:2'), ('SAO tile line', '4:4:4')]
    if [(r[0], r[1]) for r in rows] != wanted:
        fail('the 4.1 cache-line table has other rows: %r' % [(r[0], r[1]) for r in rows])
    m = re.search(r'c = \{(\d+), (\d+), (\d+)\} for 4:2:0 and \{(\d+), (\d+), (\d+)\} for 4:2:2 and 4:4:4', body)
    if not m:
        fail('no SAO tile column counts')
    sao_col = [[int(m.group(i)) for i in (1, 2, 3)], [int(m.group(i)) for i in (4, 5, 6)]]
    return rows, sao_col


def vp9_table(text):
    body = section(text, '5.1')
    rows = []
    for cells in table_rows(body):
        if len(cells) == 5 and cells[0] in ('4:2:0', '4:4:4'):
            rows.append((cells[0], cells[1], [int(c) for c in cells[2:]]))
    if [(r[0], r[1]) for r in rows] != [('4:2:0', '8'), ('4:2:0', '10, 12'), ('4:4:4', '8'), ('4:4:4', '10, 12')]:
        fail('the 5.1 multiplier table has other rows')
    return rows


CLASSES = [
    (r'^\(SB128 \? 8 : 2\) \* F \* H$', 'SegmentId'),
    (r'^\(SB128 \? 16 : 4\) \* F \* H$', 'MvTemporal'),
    (r'^T \* W$', 'RowStore'),
    (r'^T \* W \+ E$', 'RowStoreExtra'),
    (r'^F \* W$', 'TileLine'),
    (r'^F \* W \+ E$', 'TileLineExtra'),
    (r'^H \* W$', 'TileColumn'),
    (r'^H \* W \+ E$', 'TileColumnExtra'),
    (r'^tiles in frame \* W$', 'PerTile'),
    (r'^tile columns$', 'PerTileColumn'),
    (r'^tile columns \* 7$', 'PerTileColumn7'),
    (r'^tile columns \* 5$', 'PerTileColumn5'),
    (r'^1$', 'Fixed1'),
    (r'^W \+ E$', 'FixedExtra'),
]


def av1_table(text):
    body = section(text, '6.1')
    rows = []
    for cells in table_rows(body):
        if len(cells) == 11 and re.match(r'^\d+$', cells[0]):
            index = int(cells[0])
            if index != len(rows):
                fail('AVP buffer %d out of order' % index)
            cls = None
            for pattern, name in CLASSES:
                if re.match(pattern, cells[10]):
                    cls = name
            if cls is None:
                fail('AVP buffer %s: cannot read the size %r' % (cells[1], cells[10]))
            rows.append((cells[1], [int(c) for c in cells[2:6]], [int(c) for c in cells[6:10]], cls))
    if len(rows) != 38:
        fail('%d AVP buffers, 38 expected' % len(rows))
    return rows


def main():
    text = open(source, encoding='utf-8').read()
    regs, vdenc = registers(text)
    hevc_rows, sao_col = hevc_tables(text)
    vp9_rows = vp9_table(text)
    av1_rows = av1_table(text)

    out = [LICENSE, '',
           '// The tables of docs/Hardware/Intel/XeHPG.VideoProgramming.md: the VDBOX registers of section 1, the HEVC cache-line counts of',
           '// 4.1, the VP9 multipliers of 5.1 and the AVP buffers of 6.1. Generated by generate_video.py beside this file; do not edit:',
           '// change the document and generate again.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::intel_xehpg::video_tables {',
           '',
           '// Section 1: offsets from the VDBOX base (dwords: the registers the entry covers).',
           'struct VdboxRegister {', '  const char* name;', '  uint32_t offset;', '  uint8_t dwords;', '};',
           'inline constexpr VdboxRegister kVdboxRegisters[] = {']
    for n, o, d in regs:
        out.append('    {"%s", 0x%04x, %d},' % (n, o, d))
    out += ['};', 'inline constexpr uint32_t kVdboxRegisterCount = %d;' % len(regs)]
    for n, o, d in regs:
        out.append('inline constexpr uint32_t k%s = 0x%04x;' % (''.join(p.capitalize() for p in n.split('_')), o))
    out += ['inline constexpr uint32_t kVdencBlock = 0x%04x;' % vdenc, '']

    out += ['// Section 4.1: per-CTB cache lines c[a][b] (a: 0 for 8-bit, for SAO below 12-bit; b: CTB 16, 32, 64).',
            '// Rows: intra up-right (4:2:0/4:2:2, 4:4:4), intra left recon (4:2:0, 4:2:2/4:4:4), SAO line (4:2:0/4:2:2, 4:4:4),',
            '// SAO tile line (4:2:0/4:2:2, 4:4:4).',
            'inline constexpr uint8_t kHevcCacheLines[8][2][3] = {']
    for name, chroma, v in hevc_rows:
        out.append('    {{%d, %d, %d}, {%d, %d, %d}},   // %s, %s' % tuple(v + [name, chroma]))
    out += ['};',
            '// SAO tile column c per CTB size: [0] 4:2:0, [1] 4:2:2 and 4:4:4.',
            'inline constexpr uint8_t kHevcSaoTileColumn[2][3] = {{%d, %d, %d}, {%d, %d, %d}};' % tuple(sao_col[0] + sao_col[1]), '']

    out += ['// Section 5.1: cache lines per superblock [row]: deblock row, deblock column, intra prediction. Rows: 4:2:0 8-bit,',
            '// 4:2:0 10/12-bit, 4:4:4 8-bit, 4:4:4 10/12-bit.',
            'inline constexpr uint8_t kVp9Multipliers[4][3] = {']
    for chroma, depth, v in vp9_rows:
        out.append('    {%d, %d, %d},   // %s, %s' % tuple(v + [chroma, depth]))
    out += ['};', '']

    out += ['// Section 6.1: the size class of each AVP buffer\'s formula (T, F, H as in the document; results in 64-byte cache lines).',
            'enum class AvpSizeClass : uint8_t {']
    out += ['  %s,' % name for _, name in CLASSES]
    out += ['};',
            'struct AvpBufferRow {', '  const char* name;', '  uint16_t w[4];   // 8-bit SB64, 8-bit SB128, 10-bit SB64, 10-bit SB128',
            '  uint16_t e[4];', '  AvpSizeClass size_class;', '};',
            'inline constexpr AvpBufferRow kAvpBuffers[] = {']
    for name, w, e, cls in av1_rows:
        out.append('    {"%s", {%d, %d, %d, %d}, {%d, %d, %d, %d}, AvpSizeClass::%s},' % tuple([name] + w + e + [cls]))
    out += ['};', 'inline constexpr uint32_t kAvpBufferCount = %d;' % len(av1_rows), '',
            '}  // namespace hardware::intel_xehpg::video_tables', '']
    with open(target, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))
    print('generate_video.py: %d registers, %d HEVC rows, %d VP9 rows, %d AVP buffers -> %s' %
          (len(regs), len(hevc_rows), len(vp9_rows), len(av1_rows), os.path.relpath(target, repo)))


if __name__ == '__main__':
    main()

#!/usr/bin/env python3
# Writes IntelXeHpgSurfaceTables.hpp from section 11.6 of docs/Hardware/Intel/XeHPG.md: the Tile4 and Tile64 address-bit layouts and
# the Tile64 mip-tail slot offsets of 2D and 3D surfaces.
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_surfaces.py
#
# A layout is a list of 16 (or 12 for Tile4) address bits from bit 0 up, each naming the coordinate bit it takes: u (byte column),
# v (row), s (sample) or r (depth slice) and its index. A Tile64 row's label ("2D, 128/64 bpp, 4x/8x/16x MSAA") becomes the dimension,
# the bits-per-element it applies to (a mask over 8, 16, 32, 64, 128) and the sample counts (a mask over 1, 2, 4, 8, 16). The mip-tail
# tables become [slot][column] with the columns in the order 8, 16, 32, 64, 128 bpp. The generator stops on anything it cannot read.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
source = os.path.join(repo, 'docs/Hardware/Intel/XeHPG.md')
target = os.path.join(here, 'IntelXeHpgSurfaceTables.hpp')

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

COORDINATES = {'u': 0, 'v': 1, 's': 2, 'r': 3}
BPP_COLUMNS = [8, 16, 32, 64, 128]
SAMPLES = [1, 2, 4, 8, 16]


def fail(message):
    sys.stderr.write('generate_surfaces.py: %s\n' % message)
    sys.exit(1)


def bits_of(text, count):
    names = text.split()
    if len(names) != count:
        fail('a layout of %d bits, expected %d: %r' % (len(names), count, text))
    out = []
    for name in reversed(names):   # the document lists the highest bit first
        m = re.match(r'^([uvsr])(\d+)$', name)
        if not m:
            fail('cannot read the layout bit %r' % name)
        out.append((COORDINATES[m.group(1)], int(m.group(2))))
    seen = set(out)
    if len(seen) != len(out):
        fail('a layout names a coordinate bit twice: %r' % text)
    return out


def label_of(label):
    m = re.match(r'^(2D|3D), (.*?) bpp(?:, (.*) MSAA)?$', label)
    if not m:
        fail('cannot read the Tile64 row %r' % label)
    dims = 2 if m.group(1) == '2D' else 3
    bpp = [int(n) for n in re.findall(r'\d+', m.group(2))]
    samples = [int(n) for n in re.findall(r'(\d+)x', m.group(3))] if m.group(3) else [1]
    bpp_mask = 0
    for b in bpp:
        if b not in BPP_COLUMNS:
            fail('row %r: %d bpp' % (label, b))
        bpp_mask |= 1 << BPP_COLUMNS.index(b)
    sample_mask = 0
    for s in samples:
        if s not in SAMPLES:
            fail('row %r: %d samples' % (label, s))
        sample_mask |= 1 << SAMPLES.index(s)
    return dims, bpp_mask, sample_mask


def mip_table(lines, start, dims):
    header = None
    rows = {}
    for line in lines[start:]:
        if line.startswith('| Slot |'):
            header = [c.strip() for c in line.strip().strip('|').split('|')][1:]
            continue
        if header is None:
            continue
        if line.startswith('|---'):
            continue
        if not line.startswith('| '):
            if rows:
                break
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        slot = int(cells[0])
        values = []
        for cell in cells[1:]:
            nums = [int(n) for n in re.findall(r'\d+', cell)]
            if len(nums) != dims:
                fail('mip tail slot %d: %r is not a %d-tuple' % (slot, cell, dims))
            values.append(nums + [0] * (3 - dims))
        rows[slot] = values
    if header is None or len(rows) != 15 or sorted(rows) != list(range(15)):
        fail('the %dD mip tail table has %d slots' % (dims, len(rows)))
    columns = [int(re.match(r'^(\d+) bpp$', h).group(1)) for h in header]
    if sorted(columns) != BPP_COLUMNS:
        fail('the %dD mip tail columns are %r' % (dims, columns))
    # [slot][column in BPP_COLUMNS order]
    return [[rows[s][columns.index(b)] for b in BPP_COLUMNS] for s in range(15)]


def main():
    text = open(source, encoding='utf-8').read()
    m = re.search(r'^### 11\.6 .*?$(.*?)^### 11\.7 ', text, re.M | re.S)
    if not m:
        fail('XeHPG.md has no section 11.6')
    section = m.group(1)
    lines = section.splitlines()

    tm = re.search(r'from\s+bit 11 down to bit 0:\s*`([^`]+)`', section)
    if not tm:
        fail('no Tile4 layout')
    tile4 = bits_of(tm.group(1), 12)

    tile64 = []
    for line in lines:
        rm = re.match(r'^\| ((?:2D|3D), [^|]*?) \| `([^`]+)` \|$', line)
        if rm:
            tile64.append((rm.group(1), label_of(rm.group(1)), bits_of(rm.group(2), 16)))
    if len(tile64) != 13:
        fail('%d Tile64 layouts, expected 13' % len(tile64))

    start2 = next((i for i, l in enumerate(lines) if l.startswith('2D surfaces, (x, y)')), None)
    start3 = next((i for i, l in enumerate(lines) if l.startswith('3D surfaces, (x, y, z)')), None)
    if start2 is None or start3 is None:
        fail('no mip tail tables')
    mip2 = mip_table(lines, start2, 2)
    mip3 = mip_table(lines, start3, 3)

    out = [LICENSE, '',
           '// The surface layouts of docs/Hardware/Intel/XeHPG.md section 11.6. Generated by generate_surfaces.py beside this file; do not',
           '// edit: change the document and generate again. IntelXeHpgSurface.hpp uses them.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::intel_xehpg::surface_tables {',
           '',
           '// The coordinate an address bit takes a bit of.',
           'enum Coordinate : uint8_t { kU = 0, kV = 1, kS = 2, kR = 3 };',
           'struct LayoutBit {',
           '  uint8_t coordinate;',
           '  uint8_t index;',
           '};',
           '// Tile4: address bits 0 to 11 of a 4 KiB tile.',
           'inline constexpr LayoutBit kTile4[12] = {']
    out.append('    ' + ', '.join('{%d, %d}' % b for b in tile4) + ',')
    out += ['};', '',
            '// Tile64: one layout per row of the table. `bpp_mask` bit i: 8 << i bits per element; `sample_mask` bit i: 1 << i samples.',
            'struct Tile64Layout {',
            '  const char* name;',
            '  uint8_t dimensions;',
            '  uint8_t bpp_mask;',
            '  uint8_t sample_mask;',
            '  LayoutBit bits[16];   // address bits 0 to 15',
            '};',
            'inline constexpr Tile64Layout kTile64[] = {']
    for label, (dims, bpp_mask, sample_mask), bits in tile64:
        out.append('    {"%s", %d, 0x%02x, 0x%02x, {%s}},' % (label, dims, bpp_mask, sample_mask, ', '.join('{%d, %d}' % b for b in bits)))
    out += ['};', 'inline constexpr uint32_t kTile64Count = %d;' % len(tile64), '',
            '// Mip tail slot offsets in elements: [slot][column], columns 8, 16, 32, 64, 128 bpp; z is 0 for 2D.',
            'struct MipTailOffset {',
            '  uint8_t x, y, z;',
            '};']
    for name, table in (('kMipTail2d', mip2), ('kMipTail3d', mip3)):
        out.append('inline constexpr MipTailOffset %s[15][5] = {' % name)
        for slot in table:
            out.append('    {' + ', '.join('{%d, %d, %d}' % tuple(v) for v in slot) + '},')
        out.append('};')
    out += ['', '}  // namespace hardware::intel_xehpg::surface_tables', '']
    with open(target, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))
    print('generate_surfaces.py: Tile4, %d Tile64 layouts, 2 x 15 mip tail slots -> %s' % (len(tile64), os.path.relpath(target, repo)))


if __name__ == '__main__':
    main()

#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify it under the terms of the GNU Affero General Public License as
# published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version. See
# <https://www.gnu.org/licenses/>.
#
# Writes IntelXe2SurfaceTables.hpp from two tables of docs/Hardware/Intel/Xe2Xe3.md 11.1: the tile swizzles ("| Layout | Offset bits")
# and the Tile64 mip-tail offsets ("| Tail level |"). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/generate_surface_tables.py
#
# Swizzle rows: "Tile4 (12 bits)"; "Tile64 2D, <n> sample(s) ..., <bpp list> bpp"; "same, <bpp list> bpp" (the samples of the row
# above); "<n> samples, <bpp list> bpp"; "Tile64 3D, <bpp list> bpp". The offset bits are listed most significant first.
# Mip-tail rows: tail level, then five 2D cells (128, 64, 32, 16, 8 bpp) of "x, y" and five 3D cells of "x, y, z".
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
SOURCE = os.path.join(REPO, 'docs/Hardware/Intel/Xe2Xe3.md')
TARGET = os.path.join(HERE, 'IntelXe2SurfaceTables.hpp')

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

BPP_BIT = {8: 1, 16: 2, 32: 4, 64: 8, 128: 16}


def fail(message):
    sys.stderr.write('generate_surface_tables.py: ' + message + '\n')
    sys.exit(1)


def table_after(lines, marker):
    start = next((i for i, line in enumerate(lines) if line.startswith(marker)), None)
    if start is None:
        fail('marker not found: ' + marker)
    rows = []
    i = start + 2   # skip the header and the separator
    while i < len(lines) and lines[i].startswith('|'):
        rows.append([c.strip() for c in lines[i].strip().strip('|').split('|')])
        i += 1
    return rows


def parse_bits(text):
    bits = text.split()
    out = []
    for token in reversed(bits):   # least significant first
        m = re.fullmatch(r'([uvrs])(\d+)', token)
        if not m:
            fail('bad offset bit: ' + token)
        out.append((m.group(1), int(m.group(2))))
    # Every coordinate's bits must be 0..n-1 with no gaps or repeats.
    for coord in 'uvrs':
        got = sorted(b for c, b in out if c == coord)
        if got != list(range(len(got))):
            fail('coordinate %s bits not contiguous in %s' % (coord, text))
    return out


def swizzles(lines):
    rows = table_after(lines, '| Layout | Offset bits')
    tile4 = None
    tile64 = []
    samples = None
    dim3d = False
    for label, bits_text in rows:
        bits = parse_bits(bits_text)
        if label.startswith('Tile4'):
            if len(bits) != 12:
                fail('Tile4 is not 12 bits')
            tile4 = bits
            continue
        if len(bits) != 16:
            fail('Tile64 row is not 16 bits: ' + label)
        if label.startswith('Tile64 3D'):
            dim3d, samples = True, 1
        elif label.startswith('Tile64 2D'):
            dim3d = False
            m = re.search(r'(\d+) samples?', label)
            samples = int(m.group(1)) if m else fail('no sample count: ' + label)
        elif label.startswith('same'):
            if samples is None:
                fail('"same" without a row above')
        else:
            m = re.match(r'(\d+) samples', label)
            if not m:
                fail('unknown row: ' + label)
            dim3d, samples = False, int(m.group(1))
        m = re.search(r',\s*([\d ,and]+) bpp', label)
        if not m:
            fail('no bpp list: ' + label)
        bpps = [int(x) for x in re.findall(r'\d+', m.group(1))]
        mask = 0
        for b in bpps:
            if b not in BPP_BIT:
                fail('bad bpp %d in %s' % (b, label))
            mask |= BPP_BIT[b]
        s_bits = sum(1 for c, _ in bits if c == 's')
        if (1 << s_bits) != samples and not (samples == 1 and s_bits == 0):
            fail('sample bits do not match the count: ' + label)
        tile64.append((dim3d, samples, mask, bits, label))
    if tile4 is None:
        fail('no Tile4 row')
    # Every (dimension, samples, bpp) is covered once.
    seen = set()
    for dim3d, samples, mask, _, label in tile64:
        for b, bit in BPP_BIT.items():
            if mask & bit:
                key = (dim3d, samples, b)
                if key in seen:
                    fail('two rows for ' + str(key))
                seen.add(key)
    for s in (1, 2, 4, 8, 16):
        for b in BPP_BIT:
            if (False, s, b) not in seen:
                fail('no 2D row for %d samples %d bpp' % (s, b))
    for b in BPP_BIT:
        if (True, 1, b) not in seen:
            fail('no 3D row for %d bpp' % b)
    return tile4, tile64


def miptail(lines):
    rows = table_after(lines, '| Tail level |')
    if len(rows) != 15:
        fail('the mip-tail table has %d rows, not 15' % len(rows))
    out2d, out3d = [], []
    for n, row in enumerate(rows):
        if int(row[0]) != n or len(row) != 11:
            fail('bad mip-tail row %d' % n)
        r2, r3 = [], []
        for cell in row[1:6]:
            v = [int(x) for x in cell.split(',')]
            if len(v) != 2:
                fail('2D cell is not x, y: ' + cell)
            r2.append((v[0], v[1], 0))
        for cell in row[6:11]:
            v = [int(x) for x in cell.split(',')]
            if len(v) != 3:
                fail('3D cell is not x, y, z: ' + cell)
            r3.append(tuple(v))
        out2d.append(r2)
        out3d.append(r3)
    return out2d, out3d


def bits_cpp(bits):
    return '{' + ', '.join("{'%s', %d}" % (c, b) for c, b in bits) + '}'


def main():
    with open(SOURCE, encoding='utf-8') as f:
        lines = f.read().split('\n')
    tile4, tile64 = swizzles(lines)
    tail2d, tail3d = miptail(lines)
    out = [LICENSE,
           '// Generated by generate_surface_tables.py from docs/Hardware/Intel/Xe2Xe3.md 11.1 (tile swizzles, Tile64 mip-tail offsets).',
           '// Do not edit by hand.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::intel_xe2::surface_tables {',
           '',
           "// One offset bit: its source coordinate ('u' bytes across, 'v' rows, 'r' depth slices, 's' samples) and bit.",
           'struct SwizzleBit {',
           '  char coord;',
           '  uint8_t bit;',
           '};',
           '// The offset bits of a tile, least significant first.',
           'struct Swizzle {',
           '  bool dim3d;',
           '  uint8_t samples;',
           '  uint8_t bpp_mask;   // bit 0: 8 bpp, 1: 16, 2: 32, 3: 64, 4: 128',
           '  uint8_t bits;',
           '  SwizzleBit lsb_first[16];',
           '};',
           '',
           'inline constexpr Swizzle kTile4 = {false, 1, 0x1F, 12, %s};' % bits_cpp(tile4),
           '',
           'inline constexpr Swizzle kTile64[] = {']
    for dim3d, samples, mask, bits, label in tile64:
        out.append('    {%s, %d, 0x%02X, 16, %s},   // %s' % ('true' if dim3d else 'false', samples, mask, bits_cpp(bits), label))
    out.append('};')
    out.append('')
    out.append('// Tile64 mip-tail slot offsets in elements, by tail level and bpp (index 0: 128, 1: 64, 2: 32, 3: 16, 4: 8).')
    out.append('struct TailOffset {')
    out.append('  uint8_t x, y, z;')
    out.append('};')
    for name, table in (('kMipTail2d', tail2d), ('kMipTail3d', tail3d)):
        out.append('inline constexpr TailOffset %s[15][5] = {' % name)
        for row in table:
            out.append('    {' + ', '.join('{%d, %d, %d}' % c for c in row) + '},')
        out.append('};')
    out.append('')
    out.append('}  // namespace hardware::intel_xe2::surface_tables')
    out.append('')
    with open(TARGET, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))
    print('wrote %s: Tile4, %d Tile64 swizzles, mip tails' % (os.path.relpath(TARGET, REPO), len(tile64)))


if __name__ == '__main__':
    main()

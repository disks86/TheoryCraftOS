#!/usr/bin/env python3
# Writes AmdGfx9MetaEquations.hpp (the metadata equations of section 4) and tests/data/AmdGfx9/AmdGfx9DataEquations.inc (the data
# swizzle equations of section 3 and the configurations of section 2, used by AmdGfx9SwizzleTest as the oracle for the address rules
# of Vega.md 11.6) from docs/Hardware/AMD/Vega.SwizzleEquations.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_swizzle.py
# The companion is the specification: change it and run this again; never edit the generated files by hand.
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


def fail(message):
    sys.stderr.write('generate_swizzle.py: ' + message + '\n')
    sys.exit(1)


md = open(os.path.join(repo, 'docs/Hardware/AMD/Vega.SwizzleEquations.md')).read()
lines = md.split('\n')

# The configurations, by GC version, in the order of MetaConfig (AmdGfx9Swizzle.hpp).
GC_ORDER = ['9.0.1', '9.2.1', '9.4.0', '9.1.0', '9.2.2', '9.3.0']
CONFIG_ENUM = {'9.0.1': 'kGc9_0_1', '9.2.1': 'kGc9_2_1', '9.4.0': 'kGc9_4_0', '9.1.0': 'kGc9_1_0', '9.2.2': 'kGc9_2_2',
               '9.3.0': 'kGc9_3_0'}
MODES = {'256B_S': 1, '256B_D': 2, '256B_R': 3, '4KB_Z': 4, '4KB_S': 5, '4KB_D': 6, '4KB_R': 7, '64KB_Z': 8, '64KB_S': 9,
         '64KB_D': 10, '64KB_R': 11, '64KB_Z_T': 16, '64KB_S_T': 17, '64KB_D_T': 18, '64KB_R_T': 19, '4KB_Z_X': 20, '4KB_S_X': 21,
         '4KB_D_X': 22, '4KB_R_X': 23, '64KB_Z_X': 24, '64KB_S_X': 25, '64KB_D_X': 26, '64KB_R_X': 27}
KIND = {'x': 1, 'y': 2, 'z': 3, 's': 4, 'm': 5, 'e': 6}
MAX_TERMS = 4


def log2_exact(value, what):
    if value <= 0 or value & (value - 1):
        fail('%s: %d is not a power of two' % (what, value))
    return value.bit_length() - 1


def element_log2(text):
    m = re.match(r'^(\d+) B$', text.strip())
    if not m:
        fail('bad element size %r' % text)
    return log2_exact(int(m.group(1)), 'element size')


def encode_bit(text, where, allow_rest):
    """One address bit: '0', a term or an XOR of terms. Returns the packed word (MAX_TERMS bytes, low byte first)."""
    if text == '0':
        return 0
    terms = text.split('^')
    if len(terms) > MAX_TERMS:
        fail('%s: %d terms in %r' % (where, len(terms), text))
    word = 0
    for i, term in enumerate(terms):
        m = re.match(r'^([xyzsme])(\d+)$', term)
        if not m:
            fail('%s: bad term %r' % (where, term))
        index = int(m.group(2))
        if index >= 32:
            fail('%s: index %d too large' % (where, index))
        if m.group(1) == 'm' and len(terms) != 1:
            fail('%s: block-index bit inside an XOR' % where)
        word |= ((KIND[m.group(1)] << 5) | index) << (8 * i)
    return word


def parse_equation(text, where, metadata):
    bits = text.strip().strip('`').split()
    if not bits:
        fail('%s: empty equation' % where)
    words = [encode_bit(b, where, metadata) for b in bits]
    if metadata:
        last = bits[-1]
        if not re.match(r'^m\d+$', last):
            fail('%s: a metadata equation must end with the block index' % where)
    if len(words) > 40:
        fail('%s: %d bits' % (where, len(words)))
    return words


def table_rows(start):
    """The rows of the markdown table that starts at or after line `start`; returns (rows, next line)."""
    i = start
    while i < len(lines) and not lines[i].startswith('|'):
        i += 1
    if i + 1 >= len(lines):
        fail('no table after line %d' % (start + 1))
    header = [c.strip() for c in lines[i].strip().strip('|').split('|')]
    i += 2
    rows = []
    while i < len(lines) and lines[i].startswith('|'):
        rows.append(([c.strip() for c in lines[i].strip().strip('|').split('|')], i + 1))
        i += 1
    return header, rows, i


# --- section 2: configurations -------------------------------------------------------------------------------------------------
configs = {}
start = next(i for i, l in enumerate(lines) if l.startswith('## 2. Configurations'))
header, rows, _ = table_rows(start)
if header[:9] != ['Chip', 'GB_ADDR_CONFIG', 'Source of the value', 'Pipes', 'SEs', 'RBs per SE', 'Banks',
                  'Max compressed frags', 'Alias fix']:
    fail('configuration table header changed: %r' % header)
for cells, line in rows:
    m = re.search(r'GC (\d+\.\d+\.\d+)', cells[0])
    if not m:
        fail('line %d: no GC version' % line)
    configs[m.group(1)] = {'gb': int(cells[1], 16), 'pipes': int(cells[3]), 'ses': int(cells[4]), 'rbs': int(cells[5]),
                           'banks': int(cells[6]), 'frags': int(cells[7]), 'alias': cells[8] == 'yes'}
    gb = int(cells[1], 16)
    if (1 << (gb & 7)) != int(cells[3]) or (1 << ((gb >> 19) & 3)) != int(cells[4]) or \
            (1 << ((gb >> 26) & 3)) != int(cells[5]) or (1 << ((gb >> 12) & 7)) != int(cells[6]):
        fail('line %d: the counts do not decode from GB_ADDR_CONFIG' % line)
if sorted(configs) != sorted(GC_ORDER):
    fail('configurations %r' % sorted(configs))

# --- section 3: data equations -------------------------------------------------------------------------------------------------
data_rows = []     # (configs mask, mode, thick, log2 bpe, words)
xor_bits = {}      # gc -> (pipe 4K, pipe 64K, bank 4K, bank 64K)
i = next(i for i, l in enumerate(lines) if l.startswith('## 3. Data swizzle equations'))
end3 = next(i for i, l in enumerate(lines) if l.startswith('## 4. Metadata equations'))
while i < end3:
    l = lines[i]
    if l.startswith('### 3.'):
        gcs = re.findall(r'GC (\d+\.\d+\.\d+)', l)
        if '(all chips)' in l:
            gcs = list(GC_ORDER)
        if not gcs:
            fail('line %d: no GC version in %r' % (i + 1, l))
        mask = 0
        for gc in gcs:
            mask |= 1 << GC_ORDER.index(gc)
        if '(all chips)' not in l:
            j = i + 1
            while not lines[j].startswith('Pipe XOR bits'):
                j += 1
            m = re.search(r'= (\d+) for 4 KiB / (\d+) for 64 KiB blocks; bank XOR bits = (\d+) / (\d+)\.', lines[j])
            if not m:
                fail('line %d: XOR bit counts not found' % (j + 1))
            for gc in gcs:
                xor_bits[gc] = tuple(int(g) for g in m.groups())
        header, rows, i = table_rows(i + 1)
        if header != ['Mode', 'Type', 'Element', 'Address bits 0 upward']:
            fail('data table header changed: %r' % header)
        for cells, line in rows:
            if cells[0] not in MODES:
                fail('line %d: unknown mode %r' % (line, cells[0]))
            if cells[1] not in ('2D', '3D thick', '3D thin'):
                fail('line %d: unknown type %r' % (line, cells[1]))
            words = parse_equation(cells[3], 'line %d' % line, False)
            b = element_log2(cells[2])
            for k in range(b):
                if words[k] != (KIND['e'] << 5) | k:
                    fail('line %d: the low %d bits must be e0..e%d' % (line, b, b - 1))
            data_rows.append((mask, MODES[cells[0]], cells[1], b, words, line))
        continue
    i += 1
if sorted(xor_bits) != sorted(GC_ORDER):
    fail('XOR bit counts for %r' % sorted(xor_bits))

# --- section 4: metadata equations ----------------------------------------------------------------------------------------------
meta_rows = []     # (gc, kind, mode, log2 bpe, log2 samples, aligned, mips, lw, lh, ld, P, words)
i = end3
current_gc = None
seen = set()
while i < len(lines):
    l = lines[i]
    if l.startswith('### 4.'):
        m = re.search(r'GC (\d+\.\d+\.\d+)', l)
        if not m:
            fail('line %d: no GC version' % (i + 1))
        current_gc = m.group(1)
        i += 1
        continue
    kind = None
    if l.startswith('DCC, 2D'):
        kind = 'kDcc2d'
    elif l.startswith('DCC, 3D thick'):
        kind = 'kDcc3d'
    elif l.startswith('HTILE'):
        kind = 'kHtile'
    elif l.startswith('CMASK'):
        kind = 'kCmask'
    if kind is None:
        i += 1
        continue
    if current_gc is None:
        fail('line %d: table before a chip section' % (i + 1))
    header, rows, i = table_rows(i + 1)
    for cells, line in rows:
        where = 'line %d' % line
        if kind in ('kDcc2d', 'kHtile'):
            if header != ['Element', 'Samples', 'Alignment', 'Mips', 'Block Wm x Hm', 'P', 'Nibble address bits 0 upward']:
                fail('%s: header changed: %r' % (where, header))
            mode = 0
            b = element_log2(cells[0])
            s = log2_exact(int(cells[1]), where)
            align, mips, block, p, eq = cells[2], cells[3], cells[4], cells[5], cells[6]
        elif kind == 'kDcc3d':
            if header != ['Mode', 'Element', 'Alignment', 'Mips', 'Block Wm x Hm x Dm', 'P', 'Nibble address bits 0 upward']:
                fail('%s: header changed: %r' % (where, header))
            if cells[0] not in ('64KB_S_X', '64KB_Z_X'):
                fail('%s: 3D DCC mode %r' % (where, cells[0]))
            mode = MODES[cells[0]]
            b = element_log2(cells[1])
            s = 0
            align, mips, block, p, eq = cells[2], cells[3], cells[4], cells[5], cells[6]
        else:
            if header != ['Alignment', 'Block Wm x Hm', 'P', 'Nibble address bits 0 upward']:
                fail('%s: header changed: %r' % (where, header))
            mode = 0
            b = 0
            s = 0
            mips = 'no'
            align, block, p, eq = cells[0], cells[1], cells[2], cells[3]
        if align not in ('aligned', 'unaligned') or mips not in ('yes', 'no'):
            fail('%s: alignment %r / mips %r' % (where, align, mips))
        dims = [log2_exact(int(v), where) for v in block.split('x')]
        if len(dims) == 2:
            dims.append(0)
        if (kind == 'kDcc3d') != (block.count('x') == 2):
            fail('%s: block %r' % (where, block))
        key = (current_gc, kind, mode, b, s, align, mips)
        if key in seen:
            fail('%s: duplicate row' % where)
        seen.add(key)
        words = parse_equation(eq, where, True)
        meta_rows.append((current_gc, kind, mode, b, s, align == 'aligned', mips == 'yes', dims[0], dims[1], dims[2], int(p),
                          words))

# Every chip has every table, complete.
for gc in GC_ORDER:
    count = {}
    for r in meta_rows:
        if r[0] == gc:
            count[r[1]] = count.get(r[1], 0) + 1
    if count.get('kDcc2d') != 80 or count.get('kHtile') != 32 or count.get('kCmask') != 2 or count.get('kDcc3d', 0) == 0:
        fail('GC %s: metadata tables %r' % (gc, count))

# --- AmdGfx9MetaEquations.hpp ---------------------------------------------------------------------------------------------------
pool = []
out = [LICENSE, '',
       '// GENERATED by generate_swizzle.py from docs/Hardware/AMD/Vega.SwizzleEquations.md section 4. Do not edit.',
       '//',
       '// The GFX9 metadata equations (DCC 2D and 3D, HTILE, CMASK) of every graphics configuration (Vega.md 11.7). Each equation is',
       '// `bits` packed words in kMetaTerms starting at `first`, one per nibble-address bit from bit 0 upward. A word holds up to four',
       '// terms, one byte each from the low byte up, XORed together: (kind << 5) | index with kind 1 = x, 2 = y, 3 = z, 4 = sample,',
       '// 5 = metadata block index; a word of 0 is a bit that is always zero. The last bit is always a block-index term m<K>, which',
       '// stands for bits K and up of the block index.',
       '#pragma once',
       '#include <stdint.h>',
       '',
       'namespace hardware::amd_gfx9 {',
       '',
       'enum class MetaConfig : uint8_t { kGc9_0_1, kGc9_2_1, kGc9_4_0, kGc9_1_0, kGc9_2_2, kGc9_3_0 };',
       'inline constexpr uint32_t kMetaConfigCount = %d;' % len(GC_ORDER),
       'enum class MetaKind : uint8_t { kDcc2d, kDcc3d, kHtile, kCmask };',
       '',
       '// The GB_ADDR_CONFIG each configuration\'s equations were generated for (section 2), and whether it has the alias fix.',
       'inline constexpr uint32_t kMetaConfigGbAddrConfig[%d] = {%s};' % (
           len(GC_ORDER), ', '.join('0x%08Xu' % configs[gc]['gb'] for gc in GC_ORDER)),
       'inline constexpr bool kMetaConfigAliasFix[%d] = {%s};' % (
           len(GC_ORDER), ', '.join('true' if configs[gc]['alias'] else 'false' for gc in GC_ORDER)),
       '',
       'struct MetaEquation {',
       '  MetaConfig config;',
       '  MetaKind kind;',
       '  uint8_t mode;             // the swizzle mode of a 3D DCC row (64KB_S_X or 64KB_Z_X), else 0',
       '  uint8_t log2_bpe;         // data element (DCC), depth element (HTILE); 0 for CMASK',
       '  uint8_t log2_samples;',
       '  bool aligned;             // pipe- and RB-aligned',
       '  bool mips;                // the surface has more than one mip level',
       '  uint8_t log2_block_width, log2_block_height, log2_block_depth;   // the metadata block Wm x Hm x Dm in pixels',
       '  uint8_t pipe_bits;        // P: the pipe-bank XOR bits of the data surface that the byte address takes',
       '  uint8_t bits;',
       '  uint16_t first;',
       '};',
       '']
rows_out = []
for r in meta_rows:
    gc, kind, mode, b, s, aligned, mips, lw, lh, ld, p, words = r
    first = len(pool)
    pool.extend(words)
    rows_out.append('    {MetaConfig::%s, MetaKind::%s, %d, %d, %d, %s, %s, %d, %d, %d, %d, %d, %d},' % (
        CONFIG_ENUM[gc], kind, mode, b, s, 'true' if aligned else 'false', 'true' if mips else 'false', lw, lh, ld, p, len(words),
        first))
if len(pool) >= 65536:
    fail('term pool too large')
out.append('inline constexpr uint32_t kMetaTerms[%d] = {' % len(pool))
for k in range(0, len(pool), 10):
    out.append('    ' + ' '.join('0x%08X,' % w for w in pool[k:k + 10]))
out.append('};')
out.append('')
out.append('inline constexpr MetaEquation kMetaEquations[%d] = {' % len(rows_out))
out.extend(rows_out)
out.append('};')
out.append('')
out.append('}  // namespace hardware::amd_gfx9')
out.append('')
open(os.path.join(root, 'AmdGfx9MetaEquations.hpp'), 'w').write('\n'.join(out))

# --- tests/data/AmdGfx9/AmdGfx9DataEquations.inc ------------------------------------------------------------------------------
pool = []
out = [LICENSE, '',
       '// GENERATED by src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_swizzle.py from docs/Hardware/AMD/Vega.SwizzleEquations.md',
       '// sections 2 and 3. Do not edit. Included by tests/AmdGfx9SwizzleTest.cpp inside its namespace; the term words are packed as in',
       '// AmdGfx9MetaEquations.hpp, with kind 6 = byte-in-element bit.',
       '']
out.append('struct EquationConfig {')
out.append('  const char* gc;')
out.append('  uint32_t gb_addr_config;')
out.append('  uint32_t pipes, shader_engines, rbs_per_se, banks, max_compressed_frags;')
out.append('  bool alias_fix;')
out.append('  uint32_t pipe_xor_4k, pipe_xor_64k, bank_xor_4k, bank_xor_64k;')
out.append('};')
out.append('inline constexpr EquationConfig kEquationConfigs[%d] = {' % len(GC_ORDER))
for gc in GC_ORDER:
    c = configs[gc]
    x = xor_bits[gc]
    out.append('    {"%s", 0x%08Xu, %d, %d, %d, %d, %d, %s, %d, %d, %d, %d},' % (
        gc, c['gb'], c['pipes'], c['ses'], c['rbs'], c['banks'], c['frags'], 'true' if c['alias'] else 'false', x[0], x[1], x[2],
        x[3]))
out.append('};')
out.append('')
out.append('struct DataEquation {')
out.append('  uint8_t config_mask;     // bit i: kEquationConfigs[i]')
out.append('  uint8_t mode;')
out.append('  uint8_t type;            // 0 2D, 1 3D thin, 2 3D thick')
out.append('  uint8_t log2_bpe;')
out.append('  uint8_t bits;')
out.append('  uint16_t first;')
out.append('  uint16_t line;           // in Vega.SwizzleEquations.md')
out.append('};')
rows_out = []
for mask, mode, typ, b, words, line in data_rows:
    first = len(pool)
    pool.extend(words)
    rows_out.append('    {0x%02X, %d, %d, %d, %d, %d, %d},' % (mask, mode, {'2D': 0, '3D thin': 1, '3D thick': 2}[typ], b, len(words),
                                                            first, line))
out.append('inline constexpr uint32_t kDataTerms[%d] = {' % len(pool))
for k in range(0, len(pool), 10):
    out.append('    ' + ' '.join('0x%08X,' % w for w in pool[k:k + 10]))
out.append('};')
out.append('inline constexpr DataEquation kDataEquations[%d] = {' % len(rows_out))
out.extend(rows_out)
out.append('};')
out.append('')
os.makedirs(os.path.join(repo, 'tests/data/AmdGfx9'), exist_ok=True)
open(os.path.join(repo, 'tests/data/AmdGfx9/AmdGfx9DataEquations.inc'), 'w').write('\n'.join(out))
print('generate_swizzle.py: %d data equations, %d metadata equations' % (len(data_rows), len(meta_rows)))

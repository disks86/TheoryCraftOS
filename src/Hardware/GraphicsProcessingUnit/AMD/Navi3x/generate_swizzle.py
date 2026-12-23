#!/usr/bin/env python3
# Writes AmdNavi3xSwizzleTables.hpp beside this script from docs/Hardware/AMD/Navi3x.Swizzle.md: the in-block address equations of every
# GFX11 swizzle table (Navi3x.md 11.3), the DCC key equations of 64KB_R_X / 256KB_R_X and the HTILE equations, each as one 64-bit XOR mask
# per offset bit, deduplicated, with the row-to-equation index of every table. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Navi3x/generate_swizzle.py
#
# Mask layout of one offset bit (the bit is the parity of mask & coordinates): x bits 0..15, y bits 16..31, z bits 32..47 and the sample
# index bits 48..55. A "0" term of the companion (byte inside the element, or a constant 0) is mask 0.
# The configuration label of every row (pipes, packers, element size or sample count, pipe-aligned or not) is kept as the row's key, so
# the host test can check the index formulas of the companion against the labels the tables carry.
import os, re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.normpath(os.path.join(root, '../../../../..'))
md = open(os.path.join(repo, 'docs/Hardware/AMD/Navi3x.Swizzle.md')).read()
LICENCE = open(os.path.join(root, 'AmdNavi3xGc.hpp')).read().split('*/', 1)[0] + '*/'

SHIFT = {'X': 0, 'Y': 16, 'Z': 32, 'S': 48}
LIMIT = {'X': 16, 'Y': 16, 'Z': 16, 'S': 8}


def term_mask(term):
    if term == '0':
        return 0
    mask = 0
    for part in term.split('^'):
        m = re.fullmatch(r'([XYZS])(\d+)', part)
        assert m, term
        bit = int(m.group(2))
        assert bit < LIMIT[m.group(1)], term
        assert not (mask >> (SHIFT[m.group(1)] + bit)) & 1, term
        mask |= 1 << (SHIFT[m.group(1)] + bit)
    return mask


def parse_label(label):
    # "4 pipes (1-2 PKRs) 8 bpe", "2 pipes (4 PKRs) 2xaa pa", "16 bpe ua", "1xaa ua"
    m = re.fullmatch(r'(?:(\d+) pipes \((\d+)(?:-(\d+))? PKRs\) )?(\d+) ?(bpe|xaa)(?: (ua|pa))?', label.strip())
    assert m, label
    pipes = int(m.group(1)) if m.group(1) else 0
    pk_lo = int(m.group(2)) if m.group(2) else 0
    pk_hi = int(m.group(3)) if m.group(3) else pk_lo
    return pipes, pk_lo, pk_hi, int(m.group(4)), m.group(6) == 'pa'


sections = []
parts = re.split(r'^(##+) (.*)$', md, flags=re.M)
for i in range(1, len(parts), 3):
    title, body = parts[i + 1].strip(), parts[i + 2]
    rows = []
    for line in body.split('\n'):
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if not line.startswith('| ') or len(cells) != 2 or cells[0] in ('Configuration', 'Equation') or cells[0].startswith('---'):
            continue
        rows.append(cells)
    sections.append((title, rows))

equations = []
equation_ids = {}


def intern(masks):
    masks = tuple(masks + [0] * (18 - len(masks)))
    if masks not in equation_ids:
        equation_ids[masks] = len(equations)
        equations.append(masks)
    return equation_ids[masks]


TABLES = ['256_D', '4K_D', '4K_D_X', '64K_D', '64K_D_X', '64K_D_T', '256K_D_X', '64K_ZR_X_1xaa', '64K_ZR_X_2xaa', '64K_ZR_X_4xaa',
          '64K_ZR_X_8xaa', '256K_ZR_X_1xaa', '256K_ZR_X_2xaa', '256K_ZR_X_4xaa', '256K_ZR_X_8xaa', '4K_S3', '4K_S3_X', '64K_S3',
          '64K_S3_X', '64K_S3_T', '256K_S3_X', '64K_D3_X']
BITS = {'256': 8, '4K': 12, '64K': 16, '256K': 18}
swizzle = {}
labels = {}
for title, rows in sections:
    if title in TABLES:
        assert len(rows) == 75, title
        bits = BITS[title.split('_')[0]]
        ids = []
        keys = []
        for label, eq in rows:
            terms = eq.split()
            assert len(terms) == bits, (title, label)
            ids.append(intern([term_mask(t) for t in terms]))
            keys.append(parse_label(label))
        swizzle[title] = ids
        labels[title] = keys
assert sorted(swizzle) == sorted(TABLES)
# Every swizzle table carries the same 75 configuration labels in the same order.
for t in TABLES:
    assert labels[t] == labels[TABLES[0]], t
swizzle_labels = labels[TABLES[0]]


def meta_tables(index_title, eq_title, eq_bits):
    index = dict(sections)[index_title]
    eqs = dict(sections)[eq_title] if eq_title else None
    return index, eqs


sec = dict(sections)
dcc_eq_rows = sec['DCC equations']
dcc_eqs = []
for n, (num, eq) in enumerate(dcc_eq_rows):
    assert int(num) == n
    terms = eq.split()
    assert len(terms) == 17
    dcc_eqs.append([term_mask(t) for t in terms])
dcc_index = {}
dcc_labels = None
for t in ('DCC_64K_R_X', 'DCC_256K_R_X'):
    rows = sec[t]
    assert len(rows) == 80, t
    dcc_index[t] = [int(eq) for _, eq in rows]
    keys = [parse_label(label) for label, _ in rows]
    assert dcc_labels is None or keys == dcc_labels
    dcc_labels = keys
    assert all(0 <= v < len(dcc_eqs) for v in dcc_index[t])

htile_rows = sec['HTILE metadata equations']
htile_index_rows = [r for r in htile_rows if not r[0].isdigit()]
htile_eq_rows = [r for r in htile_rows if r[0].isdigit()]
htile_eqs = []
for n, (num, eq) in enumerate(htile_eq_rows):
    assert int(num) == n
    terms = eq.split()
    assert len(terms) == 18
    htile_eqs.append([term_mask(t) for t in terms])
assert len(htile_index_rows) == 80
htile_index = [int(eq) for _, eq in htile_index_rows]
htile_labels = [parse_label(label) for label, _ in htile_index_rows]
assert all(0 <= v < len(htile_eqs) for v in htile_index)


def ident(title):
    return 'k' + ''.join(p.capitalize() if not p[0].isdigit() else p for p in title.split('_'))


def label_rows(keys, name):
    out = ['inline constexpr RowLabel %s[%d] = {' % (name, len(keys))]
    for pipes, lo, hi, size, pa in keys:
        out.append('    {%d, %d, %d, %d, %s},' % (pipes, lo, hi, size, 'true' if pa else 'false'))
    out.append('};')
    return out


masks = [0]
mask_ids = {0: 0}


def mask_id(m):
    if m not in mask_ids:
        mask_ids[m] = len(masks)
        masks.append(m)
    return mask_ids[m]


def eq_rows(eqs, name, width):
    # Each equation as indices into kMasks (the distinct XOR masks), which keeps the tables a quarter of their 64-bit size.
    out = ['inline constexpr uint16_t %s[%d][%d] = {' % (name, len(eqs), width)]
    for e in eqs:
        out.append('    {' + ', '.join(str(mask_id(m)) for m in e[:width]) + '},')
    out.append('};')
    return out


lines = [LICENCE, '',
         '// The GFX11 swizzle, DCC and HTILE address equations of docs/Hardware/AMD/Navi3x.Swizzle.md (Navi3x.md 11.3). Generated by',
         '// generate_swizzle.py beside this file; do not edit. One offset bit is the parity of (mask & coordinates) with x in bits 0..15,',
         '// y in 16..31, z in 32..47 and the sample index in 48..55 of the coordinate word.',
         '#pragma once', '#include <stdint.h>', '', 'namespace hardware::amd_navi3x::swizzle_tables {', '',
         '// The configuration a row is labelled with: pipes (0 for the rows that do not depend on it), the packer range, the element size in',
         '// bytes (swizzle and DCC rows) or the sample count (HTILE rows), and pipe-aligned (DCC and HTILE rows).',
         'struct RowLabel {', '  uint8_t pipes, packers_low, packers_high, size;', '  bool pipe_aligned;', '};', '',
         'enum class Table : uint8_t {']
for t in TABLES:
    lines.append('  %s,  // %s' % (ident(t), t))
lines += ['  kCount,', '};', 'inline constexpr uint32_t kTableCount = %d;' % len(TABLES),
          'inline constexpr uint32_t kRowsPerTable = 75;', 'inline constexpr uint32_t kEquationBits = 18;', '']
lines.append('// Offset bits of each table (8 for 256 B blocks, 12 for 4 KiB, 16 for 64 KiB, 18 for 256 KiB).')
lines.append('inline constexpr uint8_t kTableBits[%d] = {%s};' % (len(TABLES), ', '.join(str(BITS[t.split('_')[0]]) for t in TABLES)))
lines.append('inline constexpr const char* kTableNames[%d] = {%s};' % (len(TABLES), ', '.join('"%s"' % t for t in TABLES)))
lines.append('')
lines.append('MASKS')
lines += eq_rows([list(e) for e in equations], 'kEquations', 18)
lines.append('inline constexpr uint32_t kEquationCount = %d;' % len(equations))
lines.append('')
lines.append('inline constexpr uint16_t kRows[%d][75] = {' % len(TABLES))
for t in TABLES:
    lines.append('    {' + ', '.join(str(v) for v in swizzle[t]) + '},  // ' + t)
lines.append('};')
lines += label_rows(swizzle_labels, 'kRowLabels')
lines.append('')
lines.append('// DCC: index rows 0..4 are the not pipe-aligned rows by element size, 5..79 the pipe-aligned rows; equations in nibbles.')
lines += eq_rows(dcc_eqs, 'kDccEquations', 17)
lines.append('inline constexpr uint8_t kDcc64KRows[80] = {' + ', '.join(str(v) for v in dcc_index['DCC_64K_R_X']) + '};')
lines.append('inline constexpr uint8_t kDcc256KRows[80] = {' + ', '.join(str(v) for v in dcc_index['DCC_256K_R_X']) + '};')
lines += label_rows(dcc_labels, 'kDccRowLabels')
lines.append('')
lines.append('// HTILE: index rows 0..3 are the not pipe-aligned rows by sample count, 4..79 the pipe-aligned rows; equations in nibbles.')
lines += eq_rows(htile_eqs, 'kHtileEquations', 18)
lines.append('inline constexpr uint8_t kHtileRows[80] = {' + ', '.join(str(v) for v in htile_index) + '};')
lines += label_rows(htile_labels, 'kHtileRowLabels')
body_start = lines.index('MASKS')
lines[body_start:body_start + 1] = (['// The distinct XOR masks the equations below index (mask 0 is a constant 0 bit).',
                                     'inline constexpr uint64_t kMasks[%d] = {' % len(masks)] +
                                    ['    ' + ', '.join('0x%X' % m for m in masks[i:i + 8]) + ',' for i in range(0, len(masks), 8)] +
                                    ['};', 'inline constexpr uint32_t kMaskCount = %d;' % len(masks), ''])
lines += ['', '}  // namespace hardware::amd_navi3x::swizzle_tables', '']
open(os.path.join(root, 'AmdNavi3xSwizzleTables.hpp'), 'w').write('\n'.join(lines))
print('AmdNavi3xSwizzleTables.hpp: %d tables, %d equations, %d DCC and %d HTILE equations' %
      (len(TABLES), len(equations), len(dcc_eqs), len(htile_eqs)))

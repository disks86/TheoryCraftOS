#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as published
# by the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# Writes Vc6V3dQpuTables.hpp from docs/Hardware/Broadcom/VideoCoreVIandVII.Qpu.md: the add and mul ALU opcode tables of V3D 4.2 and 7.1 (opcode
# ranges, the operand-mux or read-address selectors, the version ranges), the operand counts, the signal field encodings and the small
# immediates. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/generate_qpu.py
# Do not edit the generated header: change the document and generate again. The encoder, decoder and validator are Vc6V3dQpu.*.
import os, re, sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
doc = open(os.path.join(repo, 'docs/Hardware/Broadcom/VideoCoreVIandVII.Qpu.md')).read()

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


def part(title):
    m = re.search(r'^## ' + re.escape(title) + r'\s*$(.*?)(?=^## |\Z)', doc, re.S | re.M)
    if not m:
        sys.exit('no section ' + title)
    return m.group(1)


def rows(text):
    out = []
    for line in text.splitlines():
        line = line.strip()
        if not line.startswith('|') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip('|').split('|')]
        if cells[0] in ('Opcode', 'Value', 'Index'):
            continue
        out.append(cells)
    return out


def span(text, top):
    """(lo, hi) of '5', '0-47' or 'any' (0..top)."""
    if text == 'any':
        return (0, top, True)
    m = re.fullmatch(r'(\d+)(?:-(\d+))?', text)
    if not m:
        sys.exit('bad range ' + text)
    lo = int(m.group(1))
    hi = int(m.group(2)) if m.group(2) else lo
    return (lo, hi, False)


def versions(text):
    text = text.strip()
    if not text:
        return (0, 255)
    m = re.fullmatch(r'(\d)\.(\d) and later', text)
    if m:
        return (int(m.group(1)) * 10 + int(m.group(2)), 255)
    m = re.fullmatch(r'(\d)\.(\d) to (\d)\.(\d)', text)
    if m:
        return (int(m.group(1)) * 10 + int(m.group(2)), int(m.group(3)) * 10 + int(m.group(4)))
    sys.exit('bad versions ' + text)


def ident(name):
    return ''.join(w[:1].upper() + w[1:] for w in re.split(r'[^A-Za-z0-9]+', name) if w)


add42 = [(span(r[0], 255), span(r[1], 7), span(r[2], 7), r[3], versions(r[4])) for r in rows(part('Add ALU opcodes, V3D 4.2 (bits 31:24)'))]
mul42 = [(span(r[0], 63), span(r[1], 7), span(r[2], 7), r[3], versions(r[4])) for r in rows(part('Mul ALU opcodes, V3D 4.2 (bits 63:58)'))]
add71 = [(span(r[0], 255), span(r[1], 63), (0, 63, True), r[2], versions(r[3])) for r in rows(part('Add ALU opcodes, V3D 7.1 (bits 31:24)'))]
mul71 = [(span(r[0], 63), span(r[1], 63), (0, 63, True), r[2], versions(r[3])) for r in rows(part('Mul ALU opcodes, V3D 7.1 (bits 63:58)'))]


def names(*tables):
    seen = []
    for table in tables:
        for row in table:
            if row[3] not in seen:
                seen.append(row[3])
    return seen


add_names = names(add42, add71)
mul_names = names(mul42, mul71)

# Operand counts from the prose lists of "Operand counts".
counts_text = ' '.join(part('Operand counts').split())


def expand(item):
    item = item.strip().rstrip('.')
    m = re.fullmatch(r'funpack\(un\|sn\)orm\(lo\|hi\)', item)
    if m:
        return ['funpackunormlo', 'funpackunormhi', 'funpacksnormlo', 'funpacksnormhi']
    if item == 'vftounorm10lo/hi':
        return ['vftounorm10lo', 'vftounorm10hi']
    if item == 'ldvpmg_in/out':
        return ['ldvpmg_in', 'ldvpmg_out']
    if item == 'ldvpmv/ldvpmd/ldvpmp':
        return ['ldvpmv_in', 'ldvpmv_out', 'ldvpmd_in', 'ldvpmd_out', 'ldvpmp']
    if item == 'stvpmv/stvpmd/stvpmp read two operands and write nothing':
        return ['stvpmv', 'stvpmd', 'stvpmp']
    if item == 'setnnmode_*':
        return ['setnnmode_uu', 'setnnmode_su', 'setnnmode_us', 'setnnmode_ss']
    return [item]


def listed(head, until):
    m = re.search(re.escape(head) + r'(.*?)' + until, counts_text)
    if not m:
        sys.exit('no list ' + head)
    return m.group(1)


two = listed('Two operands:', r'One operand with a result:')
one = listed('One operand with a result:', r'No operands, with a result:')
zero_result = listed('No operands, with a result:', r'No operands and no result:')
zero_none = listed('No operands and no result:', r'$')

add_info, mul_info = {}, {}


def take(text, operands, result, mul_marker):
    side = add_info
    for item in re.split(r',|\. ', text):
        item = item.strip()
        if not item:
            continue
        if item.startswith(mul_marker):
            side = mul_info
            item = item[len(mul_marker):].strip()
        if item.startswith('and ') and not item.startswith('and,'):
            item = item[4:].strip() if item != 'and' else item
        for name in expand(item):
            stvpm = name.startswith('stvpm')
            (add_info if stvpm else side)[name] = (operands, False if stvpm else result)


# "and" is itself an opcode in the two-operand list; the parser above keeps a bare "and".
take(two, 2, True, 'and on the mul side ')
take(one, 1, True, 'and the mul ops ')
take(zero_result, 0, True, '\x00')
take(zero_none, 0, False, '\x00')
add_info['and'] = (2, True)
# "nop" is listed once; it is no-operand on both ALUs.
mul_info.setdefault('nop', add_info['nop'])

# Opcodes the prose lists leave out; their operand counts follow from the opcode tables' layout (a two-operand range, or a selector in the
# second operand's field, which makes the op one-operand).
SUPPLEMENT_ADD = {'vfadd': (2, True), 'vfsub': (2, True), 'vfcmp': (2, True),
                  'vfmov': (1, True), 'vfabs': (1, True), 'vfneg': (1, True), 'vfnab': (1, True)}
for k, v in SUPPLEMENT_ADD.items():
    add_info.setdefault(k, v)
for name in add_names:
    if name not in add_info:
        sys.exit('no operand count for add op ' + name)
for name in mul_names:
    if name not in mul_info:
        sys.exit('no operand count for mul op ' + name)

# Signals.
SIGS = ['thrsw', 'ldunif', 'ldunifa', 'ldunifrf', 'ldunifarf', 'ldtmu', 'ldvary', 'ldvpm', 'ldtlb', 'ldtlbu', 'ucb', 'rot', 'wrtmuc',
        'small_imm_a', 'small_imm_b', 'small_imm_c', 'small_imm_d']
sig_rows = rows(part('Signal field encodings (bits 57:53)'))
if len(sig_rows) != 32:
    sys.exit('signal table has %d rows' % len(sig_rows))


def sig_mask(text):
    if text == 'reserved':
        return None
    if text == 'none':
        return 0
    mask = 0
    for s in text.split(','):
        s = s.strip()
        if s not in SIGS:
            sys.exit('unknown signal ' + s)
        mask |= 1 << SIGS.index(s)
    return mask


sig42 = [sig_mask(r[1]) for r in sig_rows]
sig71 = [sig_mask(r[2]) for r in sig_rows]

imm_rows = rows(part('Small immediates'))
small = [int(r[1], 16) for r in imm_rows]
if len(small) != 48:
    sys.exit('small immediate table has %d rows' % len(small))

out = [LICENSE, '',
       '// Generated by generate_qpu.py from docs/Hardware/Broadcom/VideoCoreVIandVII.Qpu.md. Do not edit: change the document and generate again.',
       '#pragma once', '#include <stdint.h>', '', 'namespace hardware::vc6_v3d::qpu {', '']


def enum(name, items):
    out.append('enum class %s : uint8_t {' % name)
    for i in items:
        out.append('  %s,' % ident(i))
    out.append('  Count,')
    out.append('};')
    out.append('inline constexpr const char* k%sNames[] = {%s};' % (name, ', '.join('"%s"' % i for i in items)))
    out.append('')


enum('AddOp', add_names)
enum('MulOp', mul_names)

out.append('// Operand count (0, 1 or 2) and whether the op writes a result.')
out.append('struct OpInfo {')
out.append('  uint8_t operands;')
out.append('  bool result;')
out.append('};')
out.append('inline constexpr OpInfo kAddOpInfo[] = {%s};' % ', '.join('{%d, %s}' % (add_info[n][0], 'true' if add_info[n][1] else 'false') for n in add_names))
out.append('inline constexpr OpInfo kMulOpInfo[] = {%s};' % ', '.join('{%d, %s}' % (mul_info[n][0], 'true' if mul_info[n][1] else 'false') for n in mul_names))
out.append('static_assert(sizeof(kAddOpInfo) / sizeof(kAddOpInfo[0]) == static_cast<unsigned>(AddOp::Count));')
out.append('static_assert(sizeof(kMulOpInfo) / sizeof(kMulOpInfo[0]) == static_cast<unsigned>(MulOp::Count));')
out.append('')
out.append('// One row of an opcode table. 4.2: sel = the B operand mux (add_b / mul_b), sel2 = the A operand mux; 7.1: sel = the second operand\'s read')
out.append('// address (raddr_b / raddr_d), sel2 unused (0-63). A field marked as operand (sel_any / sel2_any) is a normal operand, otherwise it selects')
out.append('// the operation. Versions are major * 10 + minor; last 255 = no upper bound.')
out.append('struct OpcodeRow {')
out.append('  uint8_t op_lo, op_hi;')
out.append('  uint8_t sel_lo, sel_hi;')
out.append('  uint8_t sel2_lo, sel2_hi;')
out.append('  bool sel_any, sel2_any;')
out.append('  uint8_t first_version, last_version;')
out.append('  uint8_t op;')
out.append('};')
out.append('')


def table(name, data, opnames):
    out.append('inline constexpr OpcodeRow %s[] = {' % name)
    for (o, s, s2, n, v) in data:
        out.append('    {%d, %d, %d, %d, %d, %d, %s, %s, %d, %d, %d},  // %s' %
                   (o[0], o[1], s[0], s[1], s2[0], s2[1], 'true' if s[2] else 'false', 'true' if s2[2] else 'false', v[0], v[1],
                    opnames.index(n), n))
    out.append('};')
    out.append('')


table('kAdd42', add42, add_names)
table('kMul42', mul42, mul_names)
table('kAdd71', add71, add_names)
table('kMul71', mul71, mul_names)

out.append('enum Signal : uint32_t {')
for i, s in enumerate(SIGS):
    out.append('  kSig%s = 1u << %d,' % (ident(s), i))
out.append('};')
out.append('inline constexpr uint32_t kSigReserved = 0xFFFFFFFFu;')
out.append('inline constexpr const char* kSignalNames[] = {%s};' % ', '.join('"%s"' % s for s in SIGS))
out.append('// Signal combinations by the 5-bit field value; kSigReserved where the version reserves the value.')
for name, data in (('kSignals42', sig42), ('kSignals71', sig71)):
    out.append('inline constexpr uint32_t %s[32] = {%s};' % (name, ', '.join('kSigReserved' if m is None else '0x%05xu' % m for m in data)))
out.append('')
out.append('// The 32-bit values of the 48 small immediates (indices 0-31 integers, 32-47 float32 powers of two).')
out.append('inline constexpr uint32_t kSmallImmediates[48] = {%s};' % ', '.join('0x%08xu' % v for v in small))
out.append('')
out.append('}  // namespace hardware::vc6_v3d::qpu')
out.append('')

with open(os.path.join(here, 'Vc6V3dQpuTables.hpp'), 'w') as fh:
    fh.write('\n'.join(out))
print('Vc6V3dQpuTables.hpp: %d add ops, %d mul ops, %d+%d+%d+%d rows' % (len(add_names), len(mul_names), len(add42), len(mul42), len(add71), len(mul71)))

#!/usr/bin/env python3
# Writes AdrenoA2xxIsaTables.hpp from docs/Hardware/Qualcomm/AdrenoA2xx.Isa.md: the bit fields of the seven instruction layouts (CF EXEC, LOOP,
# JMP/CALL, ALLOC, ALU, texture fetch, vertex fetch), the CF, vector, scalar and fetch opcodes and the fetch enumerations. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/generate_isa.py
# The generated header is checked in; change the document and generate again, never edit the header by hand.
import os
import re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs', 'Hardware', 'Qualcomm', 'AdrenoA2xx.Isa.md')).read()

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


def pascal(name):
    out = ''
    for part in re.split(r'[_\s]+', name):
        if part:
            out += part[0].upper() + part[1:].lower()
    return out


LAYOUTS = [  # (heading prefix, namespace, total bits)
    ('CF EXEC family', 'cf_exec', 48),
    ('CF LOOP_START', 'cf_loop', 48),
    ('CF COND_CALL', 'cf_jmp_call', 48),
    ('CF ALLOC', 'cf_alloc', 48),
    ('ALU instruction', 'alu', 96),
    ('Texture fetch', 'tex_fetch', 96),
    ('Vertex fetch', 'vtx_fetch', 96),
]
ENUMS = [  # (heading, C++ name)
    ('Fetch filter', 'kTexFilter'),
    ('Anisotropic filter', 'kAnisoFilter'),
    ('Arbitrary filter', 'kArbitraryFilter'),
    ('Sample location', 'kSampleLocation'),
    ('Dimension', 'kDimension'),
]

layouts = {}       # namespace -> [(name, low, bits)]
cf_ops, vector_ops, scalar_ops, fetch_ops = [], [], [], []
small_enums = {}   # 'address_mode'/'buffer_select' -> [(value, name)]
enums = {}         # C++ name -> [(value, name)]
layout = None
table = None
for line in md.splitlines():
    if line.startswith('#'):
        title = line.lstrip('#').strip()
        layout = None
        table = None
        for prefix, ns, _ in LAYOUTS:
            if title.startswith(prefix):
                layout = ns
                layouts[ns] = []
        if title == 'CF opcodes':
            table = cf_ops
        elif title == 'ALU vector opcodes':
            table = vector_ops
        elif title == 'ALU scalar opcodes':
            table = scalar_ops
        elif title == 'Fetch opcodes and enumerations':
            table = fetch_ops
        for heading, cname in ENUMS:
            if title.startswith(heading):
                enums[cname] = []
                table = enums[cname]
        continue
    if layout:
        m = re.match(r'\| ([a-z0-9_]+)[^|]* \| (\d+)(?::(\d+))? \| \d+ \| [^|]+ \|$', line)
        if m:
            hi = int(m.group(2))
            lo = int(m.group(3)) if m.group(3) else hi
            layouts[layout].append((m.group(1), lo, hi - lo + 1))
        continue
    m = re.match(r'\| `(address_mode|buffer_select)`', line)
    if m:
        small_enums[m.group(1)] = []
        table = small_enums[m.group(1)]
        continue
    if table is None:
        continue
    if table is vector_ops:
        m = re.match(r'\| (\d+) \| (\w+) \| (\d+|-) \|', line)
        if m:
            vector_ops.append((int(m.group(1)), m.group(2), 0 if m.group(3) == '-' else int(m.group(3))))
        continue
    m = re.match(r'\| (\d+) \| (\w+) \|', line)
    if m:
        table.append((int(m.group(1)), m.group(2)))

# Each layout covers its instruction exactly once from bit 0 up.
for prefix, ns, total in LAYOUTS:
    fields = sorted(layouts[ns], key=lambda f: f[1])
    at = 0
    for name, lo, bits in fields:
        assert lo == at, (ns, name, lo, at)
        at += bits
    assert at == total, (ns, at, total)
assert len(cf_ops) == 16, len(cf_ops)
assert len(vector_ops) == 31, len(vector_ops)
assert len(scalar_ops) == 51, len(scalar_ops)
assert len(fetch_ops) == 10, len(fetch_ops)
assert [len(enums[c]) for _, c in ENUMS] == [4, 7, 7, 2, 4], [len(enums[c]) for _, c in ENUMS]
assert len(small_enums['address_mode']) == 2 and len(small_enums['buffer_select']) == 4

out = [LICENSE, '',
       '// The A2xx shader instruction set (ir2): every field of the seven instruction layouts, every CF, vector, scalar and fetch opcode and the fetch',
       '// enumerations of docs/Hardware/Qualcomm/AdrenoA2xx.Isa.md. Generated from that file by generate_isa.py beside this header; do not edit.',
       '//',
       '// Field positions count bits of the whole instruction (48 bits for CF, 96 bits for ALU and fetch, dword 0 lowest).',
       '#pragma once', '#include <stdint.h>', '',
       'namespace hardware::adreno_a2xx::isa {', '',
       'struct IsaField {', '  uint8_t low;', '  uint8_t bits;', '};',
       'struct OpcodeName {', '  uint8_t value;', '  uint8_t sources;   // vector ops: operands read (0 for the others)', '  const char* name;', '};', '']
for prefix, ns, total in LAYOUTS:
    out.append('namespace %s {   // %d bits' % (ns, total))
    for name, lo, bits in layouts[ns]:
        out.append('inline constexpr IsaField k%s{%d, %d};' % (pascal(name), lo, bits))
    out.append('}  // namespace %s' % ns)
out.append('')


def opcode_block(title, prefix, ops, with_sources=False):
    out.append('// %s' % title)
    for op in ops:
        out.append('inline constexpr uint8_t k%s%s = %d;' % (prefix, pascal(op[1]), op[0]))
    out.append('inline constexpr OpcodeName k%sNames[] = {' % prefix)
    for op in ops:
        out.append('    {%d, %d, "%s"},' % (op[0], op[2] if with_sources else 0, op[1]))
    out.append('};')
    out.append('inline constexpr uint32_t k%sCount = %d;' % (prefix, len(ops)))
    out.append('')


opcode_block('CF opcodes (4 bits)', 'Cf', cf_ops)
opcode_block('ALU vector opcodes (5 bits)', 'Vec', vector_ops, True)
opcode_block('ALU scalar opcodes (6 bits)', 'Sca', scalar_ops)
opcode_block('Fetch opcodes (5 bits)', 'Fetch', fetch_ops)
for key, prefix in (('address_mode', 'AddressMode'), ('buffer_select', 'Buffer')):
    for value, name in small_enums[key]:
        out.append('inline constexpr uint8_t k%s%s = %d;' % (prefix, pascal(name), value))
out.append('')
for heading, cname in ENUMS:
    out.append('// %s' % heading)
    for value, name in enums[cname]:
        out.append('inline constexpr uint8_t k%s = %d;' % (pascal(name), value))
    out.append('inline constexpr uint8_t %sValues[] = {%s};' % (cname, ', '.join(str(v) for v, _ in enums[cname])))
out += ['', '}  // namespace hardware::adreno_a2xx::isa', '']
open(os.path.join(root, 'AdrenoA2xxIsaTables.hpp'), 'w').write('\n'.join(out))
print('AdrenoA2xxIsaTables.hpp: %d layouts, %d CF, %d vector, %d scalar, %d fetch opcodes' %
      (len(layouts), len(cf_ops), len(vector_ops), len(scalar_ops), len(fetch_ops)))

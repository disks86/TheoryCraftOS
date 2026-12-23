#!/usr/bin/env python3
# Writes AdrenoA4xxRegisters.hpp from docs/Hardware/Qualcomm/AdrenoA4xx.Registers.md (the register map, the descriptor layouts, the shared bitsets
# and every enumeration) and from the first table of docs/Hardware/Qualcomm/AdrenoA4xx.VendorKernel.md (the registers only the vendor kernel names).
# Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/generate_registers.py
import os
import re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
regs_md = open(os.path.join(repo, 'docs/Hardware/Qualcomm/AdrenoA4xx.Registers.md')).read()
kgsl_md = open(os.path.join(repo, 'docs/Hardware/Qualcomm/AdrenoA4xx.VendorKernel.md')).read()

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
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[_\s]+', name) if p)


FIELD_RE = re.compile(r'^([A-Z][A-Z0-9_]*)\[(\d+)(?::(\d+))?\](.*)$')


def parse_fields(text):
    """The `NAME[hi:lo] type, value >> n` entries of a Fields cell; free text and whole-register notes give none."""
    text = text.split('<br>')[0]
    out = []
    for part in text.split(';'):
        part = part.strip()
        m = FIELD_RE.match(part)
        if not m:
            continue
        hi = int(m.group(2))
        lo = int(m.group(3)) if m.group(3) else hi
        assert hi >= lo, part
        rest = m.group(4)
        shift = re.search(r'value >> (\d+)', rest)
        out.append((m.group(1), lo, hi - lo + 1, int(shift.group(1)) if shift else 0))
    return out


def parse_instances(text):
    m = re.search(r'stride (\d+); instances at ([0-9a-fx, ]+)', text)
    if not m:
        return None
    return int(m.group(1)), [int(x, 16) for x in m.group(2).split(',')]


# --- The register map: 4-column rows inside "## Register map".
section = regs_md.split('## Register map')[1].split('## Descriptor layouts')[0]
registers = []   # (block, offset, name, fields, array)
block = None
for line in section.splitlines():
    if line.startswith('### '):
        block = line[4:].split(':')[0].strip()
        continue
    m = re.match(r'^\| (0x[0-9a-f]{4}) \| (0x[0-9a-f]{5}) \| ([^|]+?) \| (.*) \|$', line)
    if not m:
        continue
    offset = int(m.group(1), 16)
    assert int(m.group(2), 16) == offset * 4, line
    name = m.group(3).replace('(meaning unknown)', '').strip()
    fields = parse_fields(m.group(4))
    array = None
    am = re.match(r'^([A-Z0-9_]+)\[0\.\.(\d+)\](?:\.([A-Z0-9_]+))?$', name)
    if am:
        count = int(am.group(2)) + 1
        stride, instances = parse_instances(m.group(4))
        assert instances == [offset + stride * i for i in range(count)], name
        member = am.group(3)
        name = am.group(1) + ('' if member in (None, 'REG') else '_' + member)
        array = (count, stride)
    registers.append((block, offset, name, fields, array))
assert len(registers) == 664, len(registers)

# --- Registers only the vendor kernel names (first table of the companion).
kgsl_table = kgsl_md.split('## Registers absent from the mainline register database')[1].split('## ')[0]
kgsl = []
for line in kgsl_table.splitlines():
    m = re.match(r'^\| (0x[0-9a-f]{4}) \| (0x[0-9a-f]{5}) \| A4XX_([A-Z0-9_]+) \| (.*) \|$', line)
    if m:
        assert int(m.group(2), 16) == int(m.group(1), 16) * 4, line
        kgsl.append((int(m.group(1), 16), m.group(3), m.group(4)))
assert len(kgsl) == 84, len(kgsl)

# --- Descriptor layouts: "### <Title> (NAME), n dwords" then | dword | fields |.
descriptors = []
desc_section = regs_md.split('## Descriptor layouts')[1].split('## Shared bitsets')[0]
current = None
for line in desc_section.splitlines():
    m = re.match(r'^### .*\((\w+)\)', line)
    if m:
        current = m.group(1)
        continue
    m = re.match(r'^\| (\d+) \| (.*) \|$', line)
    if m and current:
        descriptors.append((current, int(m.group(1)), parse_fields(m.group(2))))

# --- Shared bitsets and enumerations.
bitsets = {}
enums = []   # (name, [(value, NAME)])
tail = regs_md.split('## Shared bitsets')[1]
current = None
for line in tail.splitlines():
    if line.startswith('### '):
        current = line[4:].strip()
        if current.startswith('A4XX_'):
            bitsets[current] = []
        else:
            enums.append((current, []))
        continue
    m = re.match(r'^\| ([A-Z0-9_]+) \| (\d+)(?::(\d+))? \| \w+ \|$', line)
    if m and current in bitsets:
        hi = int(m.group(2))
        lo = int(m.group(3)) if m.group(3) else hi
        bitsets[current].append((m.group(1), lo, hi - lo + 1))
        continue
    m = re.match(r'^\| (0x[0-9a-f]+) \| ([A-Za-z0-9_]+) \|$', line)
    if m and enums and current == enums[-1][0]:
        enums[-1][1].append((int(m.group(1), 16), m.group(2)))
assert len(bitsets['A4XX_INT0']) == 24
assert sum(len(v) for _, v in enums) > 600

out = [LICENSE, '',
       '// Every register, field, descriptor layout and enumeration of docs/Hardware/Qualcomm/AdrenoA4xx.Registers.md, and the registers that only the',
       '// vendor kernel names (AdrenoA4xx.VendorKernel.md). Generated by generate_registers.py beside this file, so that the two cannot drift: change the',
       '// document and generate again; do not edit this file.',
       '//',
       '// Offsets are DWORD offsets (the index a type-0 packet and CP_REG_RMW take); an IRegisterSpace access uses offset * 4 (byte()). Arrays are',
       '// functions of the instance (k<Name>Count instances, consecutive or strided as the database lists them). A field is a RegisterField {shift, bits};',
       '// a field stored shifted ("value >> n") also has a k<Name>_<Field>Shift constant.',
       '#pragma once',
       '#include <stdint.h>',
       '#include "Hardware/Driver/RegisterSpace.hpp"',
       '',
       'namespace hardware::adreno_a4xx::reg {',
       '',
       'using Field = driver::RegisterField;',
       '',
       '// The byte offset of a dword register, for IRegisterSpace.',
       'constexpr uint64_t byte(uint32_t dword_offset) { return uint64_t{dword_offset} * 4; }',
       '']

seen = set()


def unique(ident):
    assert ident not in seen, ident
    seen.add(ident)
    return ident


def emit_fields(prefix, fields):
    for fname, lo, bits, shift in fields:
        out.append('inline constexpr Field %s{%d, %d};' % (unique('k%s_%s' % (prefix, pascal(fname))), lo, bits))
        if shift:
            out.append('inline constexpr uint32_t %s = %d;' % (unique('k%s_%sShift' % (prefix, pascal(fname))), shift))


current_block = None
for blk, offset, name, fields, array in registers:
    if blk != current_block:
        out.append('')
        out.append('// --- %s' % blk)
        current_block = blk
    pn = pascal(name)
    if array:
        count, stride = array
        out.append('inline constexpr uint32_t %s = %d;' % (unique('k%sCount' % pn), count))
        out.append('constexpr uint32_t %s(uint32_t i) { return 0x%04x + %d * i; }' % (unique('k%s' % pn), offset, stride))
    else:
        out.append('inline constexpr uint32_t %s = 0x%04x;' % (unique('k%s' % pn), offset))
    emit_fields(pn, fields)

out += ['', '// --- Registers only the vendor kernel (KGSL) names']
for offset, name, use in kgsl:
    out.append('inline constexpr uint32_t %s = 0x%04x;' % (unique('k%s' % pascal(name)), offset))

out += ['', '// --- Descriptor layouts (dwords in memory or inline in CP_LOAD_STATE4)']
for desc, dword, fields in descriptors:
    emit_fields('%s%d' % (pascal(desc), dword), fields)
out.append('inline constexpr uint32_t kTexSampDwords = 2, kTexConstDwords = 8, kSsbo0Dwords = 4, kSsbo1Dwords = 2;')

out += ['', '// --- Shared bitsets']
for bname, fields in bitsets.items():
    base = pascal(bname.replace('A4XX_', ''))
    for fname, lo, bits in fields:
        if bits == 1:
            out.append('inline constexpr uint32_t %s = 1u << %d;' % (unique('k%s%s' % (base, pascal(fname))), lo))
        else:
            out.append('inline constexpr Field %s{%d, %d};' % (unique('k%s%s' % (base, pascal(fname))), lo, bits))

out += ['', '}  // namespace hardware::adreno_a4xx::reg', '', '// --- Enumerations: one namespace per enumeration of the database.',
        'namespace hardware::adreno_a4xx::enums {']
for ename, values in enums:
    out.append('namespace %s {' % ename)
    local = set()
    for value, vname in values:
        ident = 'k' + pascal(vname)
        assert ident not in local, (ename, vname)
        local.add(ident)
        out.append('inline constexpr uint32_t %s = 0x%02x;' % (ident, value))
    out.append('}  // namespace %s' % ename)
out += ['}  // namespace hardware::adreno_a4xx::enums', '']

open(os.path.join(root, 'AdrenoA4xxRegisters.hpp'), 'w').write('\n'.join(out))
print('AdrenoA4xxRegisters.hpp: %d registers, %d vendor registers, %d enumerations' % (len(registers), len(kgsl), len(enums)))

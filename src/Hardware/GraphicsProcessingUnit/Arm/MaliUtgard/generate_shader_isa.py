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
# Writes MaliUtgardGpIsaFields.hpp and MaliUtgardPpIsaFields.hpp from docs/Hardware/Arm/MaliUtgard.ShaderIsa.md: the 39 fields of the 128-bit GP
# instruction (first bit, width) and every GP enumeration; the PP field order and sizes, the control word, every form of every PP field and every PP
# enumeration, so that the encoders cannot drift from the document. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/generate_shader_isa.py
import os
import re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
doc = open(os.path.join(repo, 'docs/Hardware/Arm/MaliUtgard.ShaderIsa.md')).read()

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


def pascal(text):
    return ''.join(w[0].upper() + w[1:] for w in re.split(r'[^A-Za-z0-9]+', text) if w)


def rows_of(block):
    rows = [line for line in block.split('\n') if line.startswith('|') and not line.startswith('|--')]
    return [[c.strip() for c in row.strip('|').split('|')] for row in rows[1:]]


gp_part = doc.split('## GP (vertex shader) instruction: 128 bits', 1)[1].split('## PP (fragment shader) instruction fields', 1)[0]
layout = gp_part.split('#### `gpir_codegen_instr`', 1)[1].split('### GP enumerations', 1)[0]
fields = []
expected = 0
for cells in rows_of(layout):
    bits, width, name, ftype = cells[0], int(cells[1]), cells[2], cells[3]
    first = int(bits.split('-')[0])
    last = int(bits.split('-')[-1])
    assert last - first + 1 == width, name
    assert first == expected, (name, first, expected)   # packed from bit 0 with no padding
    expected = first + width
    fields.append((name, first, width, ftype))
assert expected == 128 and len(fields) == 39

enums = []
for block in re.split(r'^#### ', gp_part.split('### GP enumerations', 1)[1], flags=re.M)[1:]:
    name = block.split('`')[1]
    members = []
    for cells in rows_of(block):
        value = int(cells[0].split()[0], 0)
        members.append((value, cells[1]))
    enums.append((name, members))
names = {name for name, _ in enums}
for name, first, width, ftype in fields:
    assert ftype in ('bool', 'unsigned') or ftype in names, (name, ftype)

out = [LICENSE, '']
out.append('// The GP (vertex shader) instruction of Mali Utgard: the 39 fields of the 128-bit instruction and every GP enumeration of')
out.append('// docs/Hardware/Arm/MaliUtgard.ShaderIsa.md. Generated from that document by generate_shader_isa.py beside this file; do not edit.')
out.append('// Bits count from bit 0 of the first little-endian 32-bit word; fields are packed in order without padding.')
out.append('#pragma once')
out.append('#include <stdint.h>')
out.append('')
out.append('namespace hardware::mali_utgard::gp_isa {')
out.append('')
out.append('enum class Field : uint8_t {')
for name, first, width, ftype in fields:
    out.append(f'  {pascal(name)},   // bits {first}-{first + width - 1}, {ftype}')
out.append('};')
out.append(f'inline constexpr uint32_t kFieldCount = {len(fields)};')
out.append('')
out.append('struct FieldLayout {')
out.append('  uint8_t bit;')
out.append('  uint8_t width;')
out.append('};')
out.append('// Indexed by Field.')
out.append('inline constexpr FieldLayout kLayout[kFieldCount] = {')
for name, first, width, ftype in fields:
    out.append(f'    {{{first}, {width}}},   // {name}')
out.append('};')
out.append('')
for name, members in enums:
    out.append(f'// {name}')
    out.append(f'namespace {name} {{')
    for value, member in members:
        short = member[len(name) + 1:] if member.startswith(name + '_') else member
        out.append(f'inline constexpr uint32_t k{pascal(short)} = {value:#x};')
    out.append(f'}}  // namespace {name}')
    out.append('')
out.append('}  // namespace hardware::mali_utgard::gp_isa')
open(os.path.join(here, 'MaliUtgardGpIsaFields.hpp'), 'w').write('\n'.join(out) + '\n')

# --- PP (fragment shader) instruction: MaliUtgardPpIsaFields.hpp. The field order and encoded sizes, the layout of the control word and of every
# form of every field (a slot holds one field; its forms are views of the same bits, as the C unions of the document), and every PP enumeration.
pp_part = doc.split('## PP (fragment shader) instruction fields', 1)[1].split('## Notes from other sources', 1)[0]
order_block = pp_part.split('### Field order and encoded sizes', 1)[1].split('### PP field layouts', 1)[0]
slots = []
for cells in rows_of(order_block):
    slots.append((int(cells[0]), cells[1], int(cells[2])))
assert [s[0] for s in slots] == list(range(12)), slots
slot_bits = {name: bits for _, name, bits in slots}

forms = []
layout_part = pp_part.split('### PP field layouts', 1)[1].split('### PP enumerations', 1)[0]
for block in re.split(r'^#### ', layout_part, flags=re.M)[1:]:
    heading = block.split('\n', 1)[0]
    struct = heading.split('`')[1]
    form = heading.split('`')[3] if heading.count('`') >= 4 else None
    if struct == 'ppir_codegen_ctrl':
        base, slot = 'ctrl', None
    else:
        base = struct[len('ppir_codegen_field_'):]
        slot = base
        assert slot in slot_bits, struct
    if form is None or form == base:
        name = base
    elif base in ('temp_write', 'branch'):
        name = form
    else:
        name = base + '_' + form
    total = int(re.search(r'Total: (\d+) bits', block).group(1))
    members = []
    expected = 0
    for cells in rows_of(block):
        bits, width, fname, ftype = cells[0], int(cells[1]), cells[2], cells[3]
        first = int(bits.split('-')[0])
        last = int(bits.split('-')[-1])
        assert last - first + 1 == width and width <= 32, (name, fname)
        assert first == expected, (name, fname, first, expected)   # packed from bit 0 with no padding
        expected = first + width
        members.append((fname, first, width, ftype))
    assert expected == total, (name, expected, total)
    assert total == (32 if slot is None else slot_bits[slot]), (name, total)
    forms.append((name, slot, total, members))
assert len(forms) == 15, [f[0] for f in forms]
# The two constants have no layout table: four float16 values, 64 bits.
assert slot_bits['vec4_const_0'] == 64 and slot_bits['vec4_const_1'] == 64

pp_enums = []
for block in re.split(r'^#### ', pp_part.split('### PP enumerations', 1)[1].split('### Discard encoding', 1)[0], flags=re.M)[1:]:
    name = block.split('`')[1]
    members = []
    for cells in rows_of(block):
        members.append((int(cells[0].split()[0], 0), cells[1]))
    pp_enums.append((name, members))

discard = pp_part.split('### Discard encoding', 1)[1]
discard_words = [int(re.search(word + r' = (0x[0-9A-Fa-f]+)', discard).group(1), 16) for word in ('word0', 'word1', 'word2')]

out = [LICENSE, '']
out.append('// The PP (fragment shader) instruction of Mali Utgard: the field order and encoded sizes, the control word and every form of every field, and')
out.append('// every PP enumeration of docs/Hardware/Arm/MaliUtgard.ShaderIsa.md. Generated from that document by generate_shader_isa.py beside this file; do')
out.append('// not edit. Bits of a field count from its first bit; the forms of one slot (VaryingImm and VaryingReg, ...) are views of the same bits.')
out.append('#pragma once')
out.append('#include <stdint.h>')
out.append('')
out.append('namespace hardware::mali_utgard::pp_isa {')
out.append('')
out.append('// The fields in packing order: bit n of the control word\'s `fields`.')
out.append('enum class Slot : uint8_t {')
for number, name, bits in slots:
    out.append(f'  {pascal(name)} = {number},   // {bits} bits')
out.append('};')
out.append(f'inline constexpr uint32_t kSlotCount = {len(slots)};')
out.append('// Encoded size in bits, indexed by Slot.')
out.append('inline constexpr uint8_t kSlotBits[kSlotCount] = {' + ', '.join(str(bits) for _, _, bits in slots) + '};')
out.append(f'inline constexpr uint32_t kAllSlotBits = {sum(bits for _, _, bits in slots)};')
out.append('')
out.append('struct FieldLayout {')
out.append('  uint8_t bit;')
out.append('  uint8_t width;')
out.append('  bool is_signed;')
out.append('};')
out.append('// The control word is not a slot: forms of it report kControl.')
out.append('inline constexpr uint32_t kControl = 0xFF;')
out.append('')
for name, slot, total, members in forms:
    struct = pascal(name)
    out.append(f'// {name}: {total} bits' + (f', slot {slot}' if slot else ', the control word'))
    out.append(f'struct {struct} {{')
    out.append(f'  static constexpr uint32_t kSlot = ' + (f'static_cast<uint32_t>(Slot::{pascal(slot)});' if slot else 'kControl;'))
    out.append(f'  static constexpr uint32_t kBits = {total};')
    out.append('  enum class Field : uint8_t {')
    for fname, first, width, ftype in members:
        out.append(f'    {pascal(fname)},   // bits {first}-{first + width - 1}, {ftype}')
    out.append('  };')
    out.append(f'  static constexpr uint32_t kFieldCount = {len(members)};')
    out.append('  static constexpr FieldLayout kLayout[kFieldCount] = {')
    for fname, first, width, ftype in members:
        out.append(f'      {{{first}, {width}, {"true" if ftype == "signed" else "false"}}},   // {fname}')
    out.append('  };')
    out.append('};')
    out.append(f'constexpr FieldLayout layout_of({struct}::Field f) {{ return {struct}::kLayout[static_cast<uint32_t>(f)]; }}')
    out.append(f'constexpr uint32_t slot_of({struct}::Field) {{ return {struct}::kSlot; }}')
    out.append('')
out.append('// The branch field of a discard (ShaderIsa.md "Discard encoding").')
out.append(f'inline constexpr uint32_t kDiscardWord0 = {discard_words[0]:#010x}, kDiscardWord1 = {discard_words[1]:#010x}, kDiscardWord2 = {discard_words[2]:#x};')
out.append('')
for name, members in pp_enums:
    out.append(f'// {name}')
    out.append(f'namespace {name} {{')
    for value, member in members:
        short = member[len(name) + 1:] if member.startswith(name + '_') else member
        out.append(f'inline constexpr uint32_t k{pascal(short)} = {value:#x};')
    out.append(f'}}  // namespace {name}')
    out.append('')
out.append('}  // namespace hardware::mali_utgard::pp_isa')
open(os.path.join(here, 'MaliUtgardPpIsaFields.hpp'), 'w').write('\n'.join(out) + '\n')

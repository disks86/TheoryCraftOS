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
# Writes Vc6V3dPackets.hpp from docs/Hardware/Broadcom/VideoCoreVIandVII.Packets.md: every control list packet and every in-memory structure of
# V3D 4.2 and 7.1 as a table of field layouts, plus the enumerations (named ones and the value lists given in a field's notes). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/generate_packets.py
# Do not edit the generated header: change the document and generate again. The checked encoder and the validator are Vc6V3dPacketCodec.*.
import os, re, sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
doc = open(os.path.join(repo, 'docs/Hardware/Broadcom/VideoCoreVIandVII.Packets.md')).read()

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

V42, V71 = 1, 2


def versions_of(text):
    text = text.strip()
    if text == '4.2 and 7.1':
        return V42 | V71
    if text == '4.2':
        return V42
    if text == '7.1':
        return V71
    return 0


def words(name):
    return [w for w in re.split(r'[^A-Za-z0-9]+', name) if w]


def pascal(name):
    return ''.join(w[:1].upper() + w[1:].lower() if not w.isdigit() else w for w in words(name))


def snake(name):
    return '_'.join(w.lower() for w in words(name))


def part(title):
    m = re.search(r'^## ' + re.escape(title) + r'\s*$(.*?)(?=^## |\Z)', doc, re.S | re.M)
    if not m:
        sys.exit('no section ' + title)
    return m.group(1)


def subsections(text):
    """(heading, body) for every ### heading of a part."""
    out = []
    pieces = re.split(r'^### (.*)$', text, flags=re.M)
    for i in range(1, len(pieces), 2):
        out.append((pieces[i].strip(), pieces[i + 1]))
    return out


def table_rows(body, columns):
    out = []
    for line in body.splitlines():
        if not line.startswith('|'):
            continue
        cells = [c.strip() for c in line.strip()[1:-1].split('|')]
        if len(cells) != columns or set(cells[0]) <= set('-') or cells[0] in ('Bits', 'Value', 'Opcode'):
            continue
        out.append(cells)
    return out


# ---- enumerations

enums = []          # [name, [(value, value_name, versions)]]
enum_index = {}


def add_enum(name, values):
    enum_index[name] = len(enums)
    enums.append((name, values))
    return len(enums) - 1


for heading, body in subsections(part('Enumerations')):
    values = []
    for value, vname, vers in table_rows(body, 3):
        v = versions_of(vers)
        if not v:
            sys.exit('enum %s: versions %r' % (heading, vers))
        values.append((int(value), vname, v))
    if not values:
        sys.exit('enum %s has no values' % heading)
    add_enum(heading, values)


INLINE = re.compile(r'^(\d+)=(.+)$')


def inline_values(notes):
    """A notes cell of the form '0=name; 1=name (7.1 only); ...' as values, or None."""
    if '=' not in notes or not INLINE.match(notes.split(';')[0].strip()):
        return None
    out = []
    for item in notes.split(';'):
        m = INLINE.match(item.strip())
        if not m:
            sys.exit('notes: ' + notes)
        vname, vers = m.group(2).strip(), V42 | V71
        o = re.search(r'\((4\.2|7\.1) only\)$', vname)
        if o:
            vers = versions_of(o.group(1))
            vname = vname[:o.start()].strip()
        out.append((int(m.group(1)), vname, vers))
    return out


# ---- layouts

KIND = {'uint': 'Uint', 'int': 'Int', 'bool': 'Bool', 'float': 'Float'}
ADDRESS = re.compile(r'^address \((\d+)-bit')


class Field:
    pass


layouts = []   # dicts: name, ident, opcode (or None), bytes, versions, list, fields


def parse_fields(where, body, has_opcode):
    fields = []
    for bits, byte, name, ftype, notes in table_rows(body, 5):
        f = Field()
        f.name = name
        if ':' in bits:
            hi, lo = (int(x) for x in bits.split(':'))
        else:
            hi = lo = int(bits)
        f.first, f.bits = lo, hi - lo + 1
        first_byte = int(byte.split('-')[0])
        if first_byte != lo // 8:
            sys.exit('%s %s: byte %s does not hold bit %d' % (where, name, byte, lo))
        if has_opcode and name == 'opcode':
            if (lo, hi) != (0, 7):
                sys.exit(where + ': opcode not in bits 7:0')
            continue
        f.minus_one = notes == 'stores value-1'
        fixed = re.match(r'^fixed value (\d+)$', notes)
        f.fixed = int(fixed.group(1)) if fixed else None
        f.shift = 0
        f.enum = None
        m = ADDRESS.match(ftype)
        if ftype in KIND:
            f.kind = KIND[ftype]
        elif m:
            f.kind = 'Address'
            size = int(m.group(1))
            if size != f.bits:
                sys.exit('%s %s: %d-bit address in %d bits' % (where, name, size, f.bits))
            f.shift = 32 - size
        elif ftype.startswith('f187'):
            f.kind = 'F187'
        elif ftype == 'fixed u14.8' or ftype == 'fixed u4.8':
            f.kind = 'FixedUnsigned'
        elif ftype == 'fixed s8.8':
            f.kind = 'FixedSigned'
        elif ftype.startswith('enum '):
            f.kind = 'Uint'
            ename = ftype[5:]
            if ename not in enum_index:
                sys.exit('%s %s: unknown enumeration %s' % (where, name, ename))
            f.enum = enum_index[ename]
        else:
            sys.exit('%s %s: type %r' % (where, name, ftype))
        if f.enum is None and f.fixed is None and not f.minus_one:
            values = inline_values(notes)
            if values is not None:
                f.enum = add_enum(where + ': ' + name, values)
        elif f.enum is None and notes and not f.minus_one and f.fixed is None:
            sys.exit('%s %s: notes %r' % (where, name, notes))
        if f.kind == 'Float' and f.bits != 32:
            sys.exit('%s %s: float of %d bits' % (where, name, f.bits))
        if f.kind == 'F187' and f.bits != 16:
            sys.exit('%s %s: f187 of %d bits' % (where, name, f.bits))
        if f.kind == 'Address' and (f.first + f.bits) % 8 != 0:
            sys.exit('%s %s: address does not end on a byte' % (where, name))
        fields.append(f)
    return fields


def finish(layout, where):
    fields = layout['fields']
    names = {}
    for f in fields:
        ident = pascal(f.name)
        if not ident or ident[0].isdigit():
            ident = 'F' + ident
        if ident in names:
            names[ident] += 1
            ident += str(names[ident])
        else:
            names[ident] = 1
        f.ident = ident
    # Address alignment: the low bits of the 32-bit word that other fields use must be zero in the address.
    for f in fields:
        f.align = f.shift
        if f.kind != 'Address':
            continue
        word_lo = f.first + f.bits - 32
        top = -1
        for g in fields:
            if g is f:
                continue
            g_hi = g.first + g.bits - 1
            if g.first < f.first + f.bits and g_hi >= word_lo:
                top = max(top, g_hi)
        if top >= word_lo:
            f.align = max(f.align, top - word_lo + 1)
    # Overlap is only allowed under an address word.
    covered = {}
    for f in fields:
        for b in range(f.first, f.first + f.bits):
            if b in covered:
                other = covered[b]
                address = f if f.kind == 'Address' else other if other.kind == 'Address' else None
                if address is None:
                    sys.exit('%s: %s and %s overlap' % (where, f.name, other.name))
                if address is f:
                    continue
            covered[b] = f
    top = max([f.first + f.bits for f in fields] + [8 if layout['opcode'] is not None else 0])
    if (top + 7) // 8 != layout['bytes']:
        sys.exit('%s: %d bytes declared, fields end in byte %d' % (where, layout['bytes'], (top + 7) // 8))


# packets
packet_part = part('Packets')
PACKET_HEAD = re.compile(r'^(\d+) (.+?) (4\.2 and 7\.1|4\.2|7\.1)$')
PACKET_LINE = re.compile(r'^Opcode (\d+), (\d+) bytes, V3D (4\.2 and 7\.1|4\.2|7\.1)(, (binning|rendering) list)?(, Mesa short name `[a-z_0-9]+`)?\.$', re.M)
for heading, body in subsections(packet_part):
    m = PACKET_HEAD.match(heading)
    if not m:
        sys.exit('packet heading ' + heading)
    line = PACKET_LINE.search(body)
    if not line or int(line.group(1)) != int(m.group(1)):
        sys.exit('packet line of ' + heading)
    layout = {'name': m.group(2), 'opcode': int(m.group(1)), 'bytes': int(line.group(2)), 'versions': versions_of(m.group(3)),
              'list': {'binning': 'Binning', 'rendering': 'Rendering', None: 'Either'}[line.group(5)]}
    if layout['versions'] != versions_of(line.group(3)):
        sys.exit('versions of ' + heading)
    layout['fields'] = parse_fields(heading, body, True)
    finish(layout, heading)
    layouts.append(layout)

# The summary table is a second statement of the same facts: check opcode, versions, list and length against it.
summary = {}
for opcode, link, vers, lst, length in table_rows(part('Packet summary'), 5):
    name = re.match(r'^\[(.*)\]', link).group(1)
    summary.setdefault((int(opcode.split()[0]), name, versions_of(vers)), []).append((lst, int(length)))
for layout in layouts:
    key = (layout['opcode'], layout['name'], layout['versions'])
    if key not in summary:
        sys.exit('not in the summary: %r' % (key,))
    lst, length = summary[key][0]
    if length != layout['bytes'] or {'either': 'Either', 'binning': 'Binning', 'rendering': 'Rendering'}[lst] != layout['list']:
        sys.exit('summary disagrees on %r' % (key,))
if len(summary) != len(layouts):
    sys.exit('summary has %d packets, the tables %d' % (len(summary), len(layouts)))

# structures
STRUCT_HEAD = re.compile(r'^(.+) \(V3D (.+)\)$')
for heading, body in subsections(part('Structures')):
    m = STRUCT_HEAD.match(heading)
    if not m:
        sys.exit('structure heading ' + heading)
    versions = versions_of(m.group(2))
    if not versions:
        continue   # V3D 4.1 and earlier only: not used on 4.2 or 7.1
    size = re.search(r'^(\d+) bytes\.$', body, re.M)
    layout = {'name': m.group(1), 'opcode': None, 'bytes': int(size.group(1)), 'versions': versions, 'list': 'Structure'}
    layout['fields'] = parse_fields(heading, body, False)
    finish(layout, heading)
    layouts.append(layout)

# identifiers: a layout of one version only ends in V42 / V71
count = {}
for layout in layouts:
    count[layout['name']] = count.get(layout['name'], 0) + 1
idents = set()
for layout in layouts:
    suffix = ''
    if layout['versions'] != V42 | V71:
        suffix = {V42: ' V42', V71: ' V71'}[layout['versions']]
    layout['ident'] = pascal(layout['name'] + suffix)
    layout['ns'] = snake(layout['name'] + suffix)
    if layout['ident'] in idents:
        sys.exit('duplicate layout ' + layout['ident'])
    idents.add(layout['ident'])

# ---- output

out = [LICENSE, '']
out.append('''// The control list packets, in-memory structures and enumerations of docs/Hardware/Broadcom/VideoCoreVIandVII.Packets.md (V3D 4.2 and 7.1).
// Generated by generate_packets.py beside this file from that document's tables, so that the two cannot drift: change the document and generate
// again; do not edit. Encode, decode and validate with Vc6V3dPacketCodec.hpp, which reads these tables.
//
// A layout is one packet (opcode in byte 0) or one structure. Its fields are listed in the document's order, without the opcode; a field id is its
// index in that list, named in the layout's namespace (store_tile_buffer_general::kAddress). Bit numbers are absolute within the packet (the
// opcode is bits 7:0). A layout of one version only ends in V42 / V71.
#pragma once
#include <stdint.h>

namespace hardware::vc6_v3d::cl {

inline constexpr uint8_t kVersion42 = 1;
inline constexpr uint8_t kVersion71 = 2;
inline constexpr uint16_t kNoEnum = 0xFFFF;

enum class FieldKind : uint8_t {
  Uint,           // plain binary
  Int,            // two's complement
  Bool,           // one bit
  Address,        // a GPU address; the field holds address >> shift, and the low `align` bits of the address must be zero
  Float,          // an IEEE-754 single, given as its bit pattern
  F187,           // the top 16 bits of an IEEE-754 single (given as the single's bit pattern)
  FixedUnsigned,  // unsigned fixed point with 8 fraction bits, given as the raw scaled integer
  FixedSigned,    // signed fixed point with 8 fraction bits, given as the raw scaled integer
};
enum class ListKind : uint8_t { Either, Binning, Rendering, Structure };

struct FieldLayout {
  uint16_t first_bit;
  uint8_t bits;
  FieldKind kind;
  bool minus_one;        // holds the value minus one
  bool fixed;            // a sub-id with the fixed value `fixed_value`
  uint8_t shift;         // Address: implied zero bits below the field
  uint8_t align;         // Address: low bits of the address that must be zero
  uint16_t enumeration;  // index into kEnums, or kNoEnum
  uint32_t fixed_value;
  const char* name;
};
struct EnumValue {
  uint16_t value;
  uint8_t versions;
  const char* name;
};
struct EnumLayout {
  uint16_t first;   // into kEnumValues
  uint16_t count;
  const char* name;
};
struct Layout {
  uint16_t first_field;   // into kFields
  uint8_t field_count;
  int16_t opcode;         // -1 for a structure
  uint8_t bytes;
  uint8_t versions;
  ListKind list;
  const char* name;
};
''')

values_out, enums_out = [], []
for name, values in enums:
    enums_out.append('    {%d, %d, "%s"},' % (len(values_out), len(values), name))
    for v, vname, vers in values:
        values_out.append('    {%d, %d, "%s"},' % (v, vers, vname))
out.append('inline constexpr EnumValue kEnumValues[] = {')
out += values_out
out.append('};')
out.append('inline constexpr EnumLayout kEnums[] = {')
out += enums_out
out.append('};')
out.append('')

fields_out, layouts_out = [], []
for layout in layouts:
    first = len(fields_out)
    for f in layout['fields']:
        fields_out.append('    {%d, %d, FieldKind::%s, %s, %s, %d, %d, %s, %d, "%s"},' % (
            f.first, f.bits, f.kind, 'true' if f.minus_one else 'false', 'true' if f.fixed is not None else 'false', f.shift, f.align,
            'kNoEnum' if f.enum is None else str(f.enum), f.fixed or 0, f.name))
    layouts_out.append('    {%d, %d, %d, %d, %d, ListKind::%s, "%s"},' % (
        first, len(layout['fields']), -1 if layout['opcode'] is None else layout['opcode'], layout['bytes'], layout['versions'], layout['list'],
        layout['name']))
out.append('inline constexpr FieldLayout kFields[] = {')
out += fields_out
out.append('};')
out.append('inline constexpr Layout kLayouts[] = {')
out += layouts_out
out.append('};')
out.append('inline constexpr uint16_t kLayoutCount = %d;' % len(layouts))
out.append('inline constexpr uint16_t kEnumCount = %d;' % len(enums))
out.append('')
out.append('// Layout ids (indices into kLayouts).')
for i, layout in enumerate(layouts):
    out.append('inline constexpr uint16_t k%s = %d;' % (layout['ident'], i))
out.append('')
out.append('// Field ids, one namespace per layout.')
for layout in layouts:
    items = ', '.join('k%s = %d' % (f.ident, i) for i, f in enumerate(layout['fields']))
    if items:
        out.append('namespace %s { enum : uint8_t { %s }; }' % (layout['ns'], items))
out.append('')
out.append('// Named enumerations (indices into kEnums) and their values.')
for i, (name, values) in enumerate(enums):
    if ':' in name:
        continue
    out.append('inline constexpr uint16_t kEnum%s = %d;' % (pascal(name), i))
for name, values in enums:
    if ':' in name:
        continue
    seen = set()
    items = []
    # Value names that all start with the same words ("Texture Data Format R8", ...) lose those words.
    common = words(values[0][1])
    for v, vname, vers in values:
        w = words(vname)
        n = 0
        while n < len(common) and n < len(w) - 1 and common[n] == w[n]:
            n += 1
        common = common[:n]
    if len(values) < 2 or len(common) < 2:
        common = []
    for v, vname, vers in values:
        ident = pascal(' '.join(words(vname)[len(common):]))
        if ident in seen:
            continue
        seen.add(ident)
        items.append('k%s = %d' % (ident, v))
    out.append('namespace %s { enum : uint32_t { %s }; }' % (snake(name), ', '.join(items)))
out.append('')
out.append('}  // namespace hardware::vc6_v3d::cl')
out.append('')

with open(os.path.join(here, 'Vc6V3dPackets.hpp'), 'w') as fh:
    fh.write('\n'.join(out))
print('Vc6V3dPackets.hpp: %d layouts, %d fields, %d enumerations' % (len(layouts), len(fields_out), len(enums)))

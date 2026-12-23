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
# Writes the generated tables of the Adreno A5xx unit from the companions of docs/Hardware/Qualcomm/AdrenoA5xx.md:
#
#   AdrenoA5xxRegisters.hpp  every register of AdrenoA5xx.Registers.md (offset, array stride and count, fields) and the descriptor layouts
#   AdrenoA5xxEnums.hpp      every enum of AdrenoA5xx.Enums.md and the performance-counter groups
#   AdrenoA5xxPackets.hpp    the A5xx type-7 opcodes, the events, the payload fields and the payload enums of AdrenoA5xx.Packets.md
#   AdrenoA5xxFormats.hpp    the API format table of AdrenoA5xx.Formats.md
#   AdrenoA5xxDumpTables.hpp the state-capture tables of AdrenoA5xx.md section 15 (HLSQ aperture blocks, GPMU and AHB ranges)
#
# Run from anywhere: python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/generate_tables.py
# The script checks the row counts it expects, so a changed document is noticed; then run it again and review the diff.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs', 'Hardware', 'Qualcomm')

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


def read(name):
    with open(os.path.join(docs, name)) as f:
        return f.read()


def pascal(name):
    parts = [p for p in re.split(r'[^A-Za-z0-9]+', name) if p]
    out = ''.join(p[:1].upper() + p[1:].lower() for p in parts)
    if not out or out[0].isdigit():
        out = 'N' + out
    return out


FIELD = re.compile(r'^([A-Za-z0-9_]+) \[(\d+)(?::(\d+))?\](?: \((.*)\))?$')


def parse_fields(text):
    """'A [3]<br>B [7:4] (uint)' -> [(name, low, bits, type)], or a type-only text."""
    fields = []
    plain = []
    for part in text.split('<br>'):
        part = part.strip()
        if not part:
            continue
        m = FIELD.match(part)
        if m:
            hi = int(m.group(2))
            lo = int(m.group(3)) if m.group(3) else hi
            assert hi >= lo, part
            fields.append((m.group(1), lo, hi - lo + 1, m.group(4) or ''))
        else:
            plain.append(part)
    return fields, '; '.join(plain)


def emit_fields(out, prefix, fields, width=32, seen=None):
    if seen is None:
        seen = {}
    for name, lo, bits, typ in fields:
        fname = '%s_%s' % (prefix, pascal(name))
        if fname in seen:
            # The packet tables list a field once per variant of the packet; the same field twice is one constant.
            assert seen[fname] == (lo, bits), fname
            continue
        seen[fname] = (lo, bits)
        if bits > 32 or lo + bits > width:
            raise SystemExit('field %s does not fit' % fname)
        comment = ('   // ' + typ) if typ else ''
        out.append('inline constexpr Field %s{%d, %d};%s' % (fname, lo, bits, comment))


# --------------------------------------------------------------------------------------------------------------------------------- registers
def registers():
    md = read('AdrenoA5xx.Registers.md')
    rows = []
    block = None
    layouts = []
    layout = None
    for line in md.splitlines():
        if line.startswith('## '):
            block = line[3:].strip()
            layout = None
            continue
        if line.startswith('### '):
            layout = [line[4:].strip(), []]
            layouts.append(layout)
            continue
        m = re.match(r'^\| (0x[0-9a-fA-F]+) \| ([A-Za-z0-9_\[\]\.]+) \| (32|64) \| ([^|]*) \| (.*) \|$', line)
        if m and layout is None:
            rows.append((block, int(m.group(1), 16), m.group(2), int(m.group(3)), m.group(4).strip(), m.group(5)))
            continue
        m = re.match(r'^\| (\d+) \| (\w+) \| (32|64) \| (.*) \|$', line)
        if m and layout is not None:
            layout[1].append((int(m.group(1)), m.group(2), int(m.group(3)), m.group(4)))
    if len(rows) != 1099:
        raise SystemExit('expected 1099 registers, found %d' % len(rows))
    if len(layouts) != 6:
        raise SystemExit('expected 6 descriptor layouts, found %d' % len(layouts))

    out = [LICENSE, '',
           '// Every register of the A5XX domain (docs/Hardware/Qualcomm/AdrenoA5xx.Registers.md), generated by generate_tables.py beside this file so that',
           '// the two cannot drift: change the document and run the script again; do not edit this file.',
           '//',
           '// Offsets are DWORD indices, as the document and PKT4 packets use them; an IRegisterSpace access uses offset * 4 (byte()). An array',
           '// `NAME[n].MEMBER` becomes kNameMember (element 0) with kNameArrayStride and kNameArrayCount; element n is at kNameMember + n * kNameArrayStride (at()).',
           '// A 64-bit register is a low/high pair at offset and offset + 1 (kXxx64 = true). Fields are {shift, bits} (driver::RegisterField).',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/Driver/RegisterSpace.hpp"',
           '',
           'namespace hardware::adreno_a5xx::reg {',
           '',
           'using Field = driver::RegisterField;',
           'constexpr uint64_t byte(uint32_t dword_offset) { return uint64_t{dword_offset} * 4; }',
           'constexpr uint32_t at(uint32_t first, uint32_t stride, uint32_t n) { return first + n * stride; }',
           '']
    names = {}
    arrays = {}
    current = None
    for blk, off, name, width, array, fields_text in rows:
        if blk != current:
            out.append('')
            out.append('// --- %s' % blk)
            current = blk
        am = re.match(r'^([A-Z0-9_]+)\[n\]\.([A-Z0-9_]+)$', name)
        if am:
            base, member = am.group(1), am.group(2)
            cname = pascal(base + '_' + member)
            sm = re.match(r'^(\d+) entries, stride (0x[0-9a-fA-F]+)$', array)
            assert sm, (name, array)
            count, stride = int(sm.group(1)), int(sm.group(2), 16)
            prev = arrays.get(base)
            if prev is None:
                arrays[base] = (count, stride)
                out.append('inline constexpr uint32_t k%sArrayStride = 0x%x, k%sArrayCount = %d;' % (pascal(base), stride, pascal(base), count))
            else:
                assert prev == (count, stride), name
        else:
            assert not array, name
            cname = pascal(name)
        if cname in names:
            if names[cname] == off:
                continue
            raise SystemExit('two offsets for %s' % cname)
        names[cname] = off
        fields, plain = parse_fields(fields_text)
        comment = ('   // ' + plain) if plain else ''
        out.append('inline constexpr uint32_t k%s = 0x%04x;%s' % (cname, off, comment))
        if width == 64:
            out.append('inline constexpr bool k%s64 = true;' % cname)
        emit_fields(out, 'k' + cname, fields)

    out += ['', '// --- Descriptor and constant layouts (dword index within the descriptor, then the fields of that dword)']
    for title, dwords in layouts:
        ns = title.lower()
        out.append('namespace %s {' % ns)
        out.append('inline constexpr uint32_t kDwords = %d;' % (max(d for d, _, _, _ in dwords) + 1))
        for index, _, width, fields_text in dwords:
            fields, plain = parse_fields(fields_text)
            emit_fields(out, 'kDword%d' % index, fields)
        out.append('}  // namespace %s' % ns)
    out += ['', 'inline constexpr uint32_t kRegisterCount = %d;   // distinct names generated' % len(names), '',
            '}  // namespace hardware::adreno_a5xx::reg', '']
    return '\n'.join(out)


# --------------------------------------------------------------------------------------------------------------------------------- enums
def parse_enum_tables(md, heading):
    """Sections '<heading> name' followed by a | Value | Name | Note | table."""
    enums = []
    current = None
    for line in md.splitlines():
        if line.startswith(heading + ' '):
            current = [line[len(heading) + 1:].strip(), []]
            enums.append(current)
            continue
        if line.startswith('#'):
            current = None
            continue
        if current is None:
            continue
        m = re.match(r'^\| (0x[0-9a-fA-F]+|-?\d+|None) \| ([A-Za-z0-9_]+) \| (.*) \|$', line)
        if m:
            value = m.group(1)
            current[1].append((None if value == 'None' else int(value, 0), m.group(2), m.group(3).strip()))
    return [e for e in enums if e[1]]


def emit_enum(out, name, values):
    out.append('namespace %s {' % name)
    seen = set()
    for value, vname, note in values:
        cname = 'k' + pascal(vname)
        if cname in seen:
            continue
        seen.add(cname)
        if value is None:
            out.append('// %s has no value in the database%s' % (vname, (': ' + note) if note else ''))
            continue
        comment = ('   // ' + note) if note else ''
        out.append('inline constexpr uint32_t %s = 0x%x;%s' % (cname, value, comment))
    out.append('}  // namespace %s' % name)


def enums():
    md = read('AdrenoA5xx.Enums.md')
    tables = parse_enum_tables(md, '##')
    tables = [t for t in tables if t[0] != 'Performance counter groups']
    if len(tables) != 48:
        raise SystemExit('expected 48 enums, found %d' % len(tables))
    groups = []
    in_groups = False
    for line in md.splitlines():
        if line.startswith('## Performance counter groups'):
            in_groups = True
            continue
        if in_groups:
            m = re.match(r'^\| ([A-Z0-9]+) \| (\d+) \| ([-\d]+) \| (\S+) \| (\S+) / (\S+) \| (\S+) \|$', line)
            if m:
                groups.append(m.groups())
    if len(groups) != 15:
        raise SystemExit('expected 15 counter groups, found %d' % len(groups))

    out = [LICENSE, '',
           '// Every enum of docs/Hardware/Qualcomm/AdrenoA5xx.Enums.md and its performance-counter groups, generated by generate_tables.py beside this',
           '// file: do not edit. One namespace per enum, named as in the document; one constant per value.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"',
           '',
           'namespace hardware::adreno_a5xx::enums {', '']
    for name, values in tables:
        emit_enum(out, name, values)
        out.append('')
    out += ['}  // namespace hardware::adreno_a5xx::enums', '',
            'namespace hardware::adreno_a5xx {', '',
            '// A performance-counter group: counter i is selected at select + i and read as a 64-bit value at counter_lo + 2 * i.',
            'struct PerfCounterGroup {',
            '  const char* name;',
            '  uint8_t counters;',
            '  int8_t reserved;          // the counter the kernel keeps for itself, -1 for none',
            '  uint32_t select;          // dword offset of counter 0\'s select register',
            '  uint32_t counter_lo;      // dword offset of counter 0\'s low half',
            '  const char* countables;   // the enum of the countables',
            '};',
            'inline constexpr PerfCounterGroup kPerfCounterGroups[] = {']
    for name, count, reserved, select, lo, hi, enum in groups:
        sel0 = 'reg::k' + pascal(select.replace('{}', '0'))
        lo0 = 'reg::k' + pascal(lo.replace('{}', '0'))
        hi0 = 'reg::k' + pascal(hi.replace('{}', '0'))
        out.append('    {"%s", %s, %s, %s, %s, "%s"},' % (name, count, '-1' if reserved == '-' else reserved, sel0, lo0, enum))
        out.append('    // (high half: %s)' % hi0)
    out += ['};', 'inline constexpr uint32_t kPerfCounterGroupCount = %d;' % len(groups), '',
            '}  // namespace hardware::adreno_a5xx', '']
    # The counter registers of one group must be consecutive LO/HI pairs and selects must be consecutive: checked by the unit's test.
    return '\n'.join(out)


# --------------------------------------------------------------------------------------------------------------------------------- packets
def packets():
    md = read('AdrenoA5xx.Packets.md')
    opcodes = []
    events = []
    section = None
    layouts = []
    layout = None
    in_enums = False
    for line in md.splitlines():
        if line.startswith('## '):
            section = line[3:].strip()
            layout = None
            in_enums = section.startswith('Enums used')
            continue
        if line.startswith('### ') and section == 'Packet payload layouts':
            layout = [line[4:].strip(), []]
            layouts.append(layout)
            continue
        if section and section.startswith('Type 7 opcodes'):
            m = re.match(r'^\| (0x[0-9a-fA-F]+) \| (\w+) \|$', line)
            if m:
                opcodes.append((int(m.group(1), 16), m.group(2)))
        elif section and section.startswith('Events'):
            m = re.match(r'^\| (0x[0-9a-fA-F]+) \| (\w+) \|$', line)
            if m:
                events.append((int(m.group(1), 16), m.group(2)))
        elif layout is not None:
            m = re.match(r'^\| (\d+) \| (\w+) \| (32|64) \| (.*) \|$', line)
            if m:
                layout[1].append((int(m.group(1)), m.group(2), int(m.group(3)), m.group(4)))
    payload_enums = parse_enum_tables(md, '###')
    payload_enums = [e for e in payload_enums if e[0] not in [l[0] for l in layouts]]
    if len(opcodes) != 69:
        raise SystemExit('expected 69 opcodes, found %d' % len(opcodes))
    if len(events) != 34:
        raise SystemExit('expected 34 events, found %d' % len(events))
    if len(layouts) != 44:
        raise SystemExit('expected 44 payload layouts, found %d' % len(layouts))

    out = [LICENSE, '',
           '// The PM4 packets of A5xx (docs/Hardware/Qualcomm/AdrenoA5xx.Packets.md), generated by generate_tables.py beside this file: do not edit.',
           '//   op::     the type-7 opcodes valid on A5xx (several numbers carry two names: both are given)',
           '//   event::  the CP_EVENT_WRITE events (vgt_event_type)',
           '//   packet:: one namespace per payload layout: kDwordN_FIELD for dword N (a 64-bit item is kDwordN64 = true)',
           '//   penum::  the enums of the payload fields',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/Driver/RegisterSpace.hpp"',
           '',
           'namespace hardware::adreno_a5xx {', '',
           'namespace op {']
    seen = set()
    for value, name in opcodes:
        cname = 'k' + pascal(name)
        if cname in seen:
            continue
        seen.add(cname)
        out.append('inline constexpr uint8_t %s = 0x%02x;' % (cname, value))
    out += ['}  // namespace op', '', 'namespace event {']
    seen = set()
    for value, name in events:
        cname = 'k' + pascal(name)
        if cname in seen:
            continue
        seen.add(cname)
        out.append('inline constexpr uint8_t %s = 0x%02x;' % (cname, value))
    out += ['}  // namespace event', '', 'namespace packet {', 'using Field = driver::RegisterField;']
    for title, dwords in layouts:
        out.append('namespace %s {' % title.lower())
        last = 0
        packet_seen = {}   # one dword may have a row per variant of the packet
        for index, name, width, fields_text in dwords:
            last = max(last, index + (2 if width == 64 else 1))
            if width == 64:
                out.append('inline constexpr bool kDword%d64 = true;   // %s' % (index, name))
                continue
            fields, plain = parse_fields(fields_text)
            emit_fields(out, 'kDword%d' % index, fields, seen=packet_seen)
        out.append('inline constexpr uint32_t kPayloadDwords = %d;' % last)
        out.append('}  // namespace %s' % title.lower())
    out += ['}  // namespace packet', '', 'namespace penum {']
    for name, values in payload_enums:
        emit_enum(out, name, values)
    out += ['}  // namespace penum', '', '}  // namespace hardware::adreno_a5xx', '']
    return '\n'.join(out)


# --------------------------------------------------------------------------------------------------------------------------------- formats
def formats():
    md = read('AdrenoA5xx.Formats.md')
    rows = []
    for line in md.splitlines():
        m = re.match(r'^\| ([A-Z0-9_]+) \| ([^|]+) \| ([^|]+) \| ([^|]+) \| ([A-Z-]+) \|$', line)
        if m and m.group(1) != 'API':
            rows.append([c.strip() for c in m.groups()])
    if len(rows) < 100:
        raise SystemExit('expected the format table, found %d rows' % len(rows))

    def cell(text):
        if text == '-':
            return 'kNone'
        m = re.match(r'^(\w+) \((0x[0-9a-fA-F]+)\)$', text)
        assert m, text
        return '0x%02x' % int(m.group(2), 16)

    swaps = {'WZYX': 0, 'WXYZ': 1, 'ZYXW': 2, 'XYZW': 3}
    out = [LICENSE, '',
           '// The API format table of docs/Hardware/Qualcomm/AdrenoA5xx.Formats.md, generated by generate_tables.py beside this file: do not edit.',
           '// One row per API format (Gallium naming): vertex format (a5xx_vtx_fmt), texture format (a5xx_tex_fmt), colour format (a5xx_color_fmt),',
           '// swap (a3xx_color_swap). kNone: the format cannot be used in that role.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::adreno_a5xx {', '',
           'struct FormatRow {',
           '  const char* name;',
           '  uint16_t vertex, texture, color;   // kNoFormat: not usable in that role',
           '  uint8_t swap;',
           '};',
           'inline constexpr uint16_t kNoFormat = 0xffff;',
           'inline constexpr FormatRow kFormats[] = {']
    names = set()
    for name, vtx, tex, col, swap in rows:
        assert name not in names, name
        names.add(name)
        assert swap in swaps, swap
        out.append('    {"%s", %s, %s, %s, %d},' % (name, cell(vtx).replace('kNone', 'kNoFormat'), cell(tex).replace('kNone', 'kNoFormat'),
                                                  cell(col).replace('kNone', 'kNoFormat'), swaps[swap]))
    out += ['};', 'inline constexpr uint32_t kFormatCount = %d;' % len(rows), '', '}  // namespace hardware::adreno_a5xx', '']
    return '\n'.join(out)


def dump_tables():
    """The state-capture tables of section 15 of AdrenoA5xx.md: the HLSQ aperture blocks, the GPMU registers and the AHB ranges."""
    md = read('AdrenoA5xx.md')
    start = md.index('### State capture (crash dumper)')
    section = md[start:md.index('## 16.', start)]
    blocks = []
    for line in section.splitlines():
        m = re.match(r'^\| (0x[0-9a-f]+) \| (0x[0-9a-f]+) \| (0x[0-9a-f]+) \| ([^|]+) \|$', line)
        if m:
            blocks.append((int(m.group(1), 16), int(m.group(2), 16), int(m.group(3), 16), m.group(4).strip()))
    if len(blocks) != 15:
        raise SystemExit('expected 15 HLSQ aperture blocks, found %d' % len(blocks))

    def ranges(text):
        out = []
        for item in text.split(','):
            item = item.strip().rstrip('.')
            if not item:
                continue
            m = re.match(r'^(0x[0-9A-Fa-f]+)(?:-(0x[0-9A-Fa-f]+))?$', item)
            assert m, item
            first = int(m.group(1), 16)
            last = int(m.group(2), 16) if m.group(2) else first
            assert last >= first, item
            out.append((first, last))
        return out

    m = re.search(r'On A530/A540 the GPMU registers (.*?) are read directly', section, re.S)
    assert m, 'GPMU register list'
    gpmu = ranges(' '.join(m.group(1).split()).replace(' and ', ', '))
    if len(gpmu) != 8:
        raise SystemExit('expected 8 GPMU ranges, found %d' % len(gpmu))

    ahb = []
    context0 = None
    for line in section.splitlines():
        m = re.match(r'^\| ([A-Z0-9][^|]*?) \| (0x[^|]+) \|$', line)
        if m:
            block = m.group(1).strip()
            rs = ranges(m.group(2))
            ahb.append((block, rs))
            if block == '3D context 0':
                context0 = rs
    if len(ahb) != 8 or context0 is None:
        raise SystemExit('expected 8 AHB range rows ending with 3D context 0, found %d' % len(ahb))
    assert '| 3D context 1 | the same ranges plus 0x800' in section, '3D context 1 row'
    ahb.append(('3D context 1', [(a + 0x800, b + 0x800) for a, b in context0]))

    out = [LICENSE, '',
           '// The state-capture tables of docs/Hardware/Qualcomm/AdrenoA5xx.md section 15, generated by generate_tables.py beside this file: do not',
           '// edit. Register offsets are dword offsets; ranges are inclusive.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::adreno_a5xx {', '',
           '// One HLSQ/SP/TP state block shown through HLSQ_DBG_AHB_READ_APERTURE after HLSQ_DBG_READ_SEL = type << 8.',
           'struct ApertureBlock {',
           '  uint32_t type;',
           '  uint32_t first_register;   // the register range the block corresponds to',
           '  uint32_t count;            // dwords',
           '};',
           'inline constexpr ApertureBlock kApertureBlocks[] = {']
    for t, r, c, name in blocks:
        out.append('    {0x%02x, 0x%04x, 0x%03x},   // %s' % (t, r, c, name))
    out += ['};', 'inline constexpr uint32_t kApertureBlockCount = %d;' % len(blocks), '',
            'struct RegisterRange {', '  uint32_t first, last;   // inclusive', '};', '',
            '// The GPMU registers read directly on A530/A540.',
            'inline constexpr RegisterRange kGpmuDumpRanges[] = {']
    out += ['    {0x%04x, 0x%04x},' % r for r in gpmu]
    out += ['};', '', '// The ranges the kernel reads directly over AHB, block by block in the order of the document (3D context 1 = context 0 + 0x800).',
            'inline constexpr RegisterRange kAhbDumpRanges[] = {']
    for block, rs in ahb:
        out.append('    // %s' % block)
        out += ['    {0x%04x, 0x%04x},' % r for r in rs]
    total = sum(b - a + 1 for _, rs in ahb for a, b in rs)
    gtotal = sum(b - a + 1 for a, b in gpmu)
    atotal = sum(c for _, _, c, _ in blocks)
    out += ['};',
            'inline constexpr uint32_t kAhbDumpDwords = %d;' % total,
            'inline constexpr uint32_t kGpmuDumpDwords = %d;' % gtotal,
            'inline constexpr uint32_t kApertureDumpDwords = %d;' % atotal,
            '', '}  // namespace hardware::adreno_a5xx', '']
    return '\n'.join(out)


def write(name, text):
    path = os.path.join(here, name)
    old = None
    if os.path.exists(path):
        with open(path) as f:
            old = f.read()
    if old != text:
        with open(path, 'w') as f:
            f.write(text)
        print('wrote', name)
    else:
        print('unchanged', name)


write('AdrenoA5xxRegisters.hpp', registers())
write('AdrenoA5xxEnums.hpp', enums())
write('AdrenoA5xxPackets.hpp', packets())
write('AdrenoA5xxFormats.hpp', formats())
write('AdrenoA5xxDumpTables.hpp', dump_tables())

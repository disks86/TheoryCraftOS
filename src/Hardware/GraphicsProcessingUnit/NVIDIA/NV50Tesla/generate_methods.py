#!/usr/bin/env python3
# Writes Nv50Methods.hpp from the method tables of docs/Hardware/Nvidia/NV50Tesla.Methods.md and the format, blend-factor and TIC/TSC
# tables of NV50Tesla.Formats.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/generate_methods.py
# Generated so that the tables and the documents cannot drift: change the document and generate again; do not edit the header.
#
# What comes out, per class (common, 3D, 2D, M2MF, compute):
#   - a constant per method (its byte offset), and for an array method also <NAME>_ARRAY_COUNT and <NAME>_ARRAY_STRIDE;
#   - a constant per bit field (Nv50Field: lowest bit and width) and per named value of a field or of the whole word;
#   - the class's method rows (offset, stride, count, first chip, name) and every method offset the class has, expanded and sorted, for
#     nv50_method_lookup (Nv50Methods.cpp).
# For the formats: every named value as a constant, the fields of the TIC and TSC words and of the few formats rows that have fields.
# A row the script does not understand stops it, so that a change in the document cannot be dropped silently.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
doc_dir = os.path.join(repo, 'docs', 'Hardware', 'Nvidia')
methods_doc = open(os.path.join(doc_dir, 'NV50Tesla.Methods.md'), encoding='utf-8').read().splitlines()
formats_doc = open(os.path.join(doc_dir, 'NV50Tesla.Formats.md'), encoding='utf-8').read().splitlines()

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

# The chip tags of the companions (their "How to read" lists): NV84 = G84 and later, NVA0 = GT200 and later, NVA3 = GT215 and later.
TAGS = {None: 'All', 'NV84': 'G84', 'G84': 'G84', 'NVA0': 'Gt200', 'G200': 'Gt200', 'NVA3': 'Gt215', 'GT215': 'Gt215'}


def die(message):
    sys.exit('generate_methods.py: ' + message)


def section(lines, title):
    for i, line in enumerate(lines):
        if line.strip() == title:
            out = []
            for later in lines[i + 1:]:
                if later.startswith('## '):
                    break
                out.append(later)
            return out
    die('section not found: ' + title)


def rows(lines):
    for line in lines:
        if not line.startswith('| 0x'):
            continue
        c = [x.strip() for x in line.strip().strip('|').split('|')]
        if len(c) != 3:
            die('row with %d cells: %s' % (len(c), line))
        yield c


def ident(text, prefix):
    text = re.sub(r'[^A-Za-z0-9]+', '_', text).strip('_').upper()
    if not text:
        die('empty identifier')
    return prefix + text if text[0].isdigit() else text


def split_tag(name):
    """'NAME [NVA3+]' or 'NAME[G200]' -> ('NAME', 'NVA3')."""
    m = re.fullmatch(r'(.*?)\s*\[([A-Z0-9]+)\+?\]', name)
    if m:
        if m.group(2) not in TAGS:
            die('unknown chip tag in ' + name)
        return m.group(1), m.group(2)
    return name, None


FIELD = re.compile(r'^(?P<name>[A-Za-z0-9_]+)(?:\[(?P<tag>[A-Z][A-Z0-9]*)\])?'
                   r'(?:\[(?P<hi>\d+)(?::(?P<lo>\d+))?\](?P<after>.*)|=bit (?P<bit>\d+)\s*(?P<after2>.*))$')
VALUE = re.compile(r'^(?P<name>[A-Za-z0-9_]+?)(?:\[(?P<tag>[A-Z][A-Z0-9]*)\])?=(?P<value>0x[0-9a-fA-F]+|\d+)$')


def parse_fields(text, where):
    """The fields column -> (fields, word_values, note). fields: [(name, lo, width, tag, [(value_name, value, tag)], note)]."""
    fields, word_values, notes = [], [], []
    text = text.strip()
    if not text:
        return fields, word_values, ''
    for part in [p.strip() for p in text.split(';') if p.strip()]:
        m = FIELD.match(part)
        if m and m.group('bit') is not None:
            fields.append((m.group('name'), int(m.group('bit')), 1, m.group('tag'), [], m.group('after2').strip()))
            continue
        if m:
            hi = int(m.group('hi'))
            lo = int(m.group('lo')) if m.group('lo') is not None else hi
            if hi < lo or hi > 31:
                die('bad bit range in %s: %s' % (where, part))
            after = m.group('after').strip()
            values, note = [], ''
            if after.startswith(':'):
                for v in [x.strip() for x in after[1:].split(',') if x.strip()]:
                    vm = VALUE.match(v)
                    if not vm:
                        die('bad value %r in %s' % (v, where))
                    values.append((vm.group('name'), int(vm.group('value'), 0), vm.group('tag')))
            else:
                note = after
            fields.append((m.group('name'), lo, hi - lo + 1, m.group('tag'), values, note))
            continue
        vm = VALUE.match(part)
        if vm:
            word_values.append((vm.group('name'), int(vm.group('value'), 0), vm.group('tag')))
            continue
        # Free text: an alignment, an address shift, a size, a sentence (the common methods), a whole-word name.
        notes.append(part)
    return fields, word_values, '; '.join(notes)


METHOD = re.compile(r'^0x([0-9a-f]+)(?: \+ i\*0x([0-9a-f]+)(?:, i<(\d+))?)?$')

CLASSES = [
    ('common', 'Common', '## Methods common to every object'),
    ('d3', 'ThreeD', '## 3D class (5097 G80, 8297 G84-G98, 8397 GT200/MCP7x, 8597 GT215-GT218, 8697 MCP89)'),
    ('d2', 'TwoD', '## 2D class (502d)'),
    ('m2mf', 'M2mf', '## M2MF class (5039)'),
    ('compute', 'Compute', '## Compute class (50c0; 85c0 on GT215, GT216, GT218, MCP89)'),
]


def parse_class(title, common):
    raw = list(rows(section(methods_doc, title)))
    out = []
    count_of_stride = {}
    for i, (method, name, fields) in enumerate(raw):
        m = METHOD.match(method)
        if not m:
            die('bad method %r in %s' % (method, title))
        offset = int(m.group(1), 16)
        stride = int(m.group(2), 16) if m.group(2) else 0
        count = int(m.group(3)) if m.group(3) else (1 if not stride else None)
        base, tag = split_tag(name)
        if stride and count is not None:
            # An array head: a row with no fields followed by members of the same stride at the same offset.
            nxt = METHOD.match(raw[i + 1][0]) if i + 1 < len(raw) else None
            if nxt and nxt.group(2) and int(nxt.group(2), 16) == stride and not nxt.group(3) and int(nxt.group(1), 16) == offset \
                    and not fields:
                count_of_stride[stride] = (count, offset)
                continue
        if stride and count is None:
            if stride not in count_of_stride:
                die('array member without a head: ' + name)
            count = count_of_stride[stride][0]
        if offset > 0x1ffc or offset % 4 or (stride and offset + (count - 1) * stride > 0x1ffc):
            die('method out of range: ' + name)
        if common:
            parsed = ([], [], fields)
        else:
            parsed = parse_fields(fields, name)
        out.append(dict(offset=offset, stride=stride, count=count, name=base, tag=tag, fields=parsed[0], values=parsed[1],
                        note=parsed[2]))
    # An array whose last elements run into a single method of another name (GP_RESULT_MAP, i<33 as rnndb has it, ends at 0x187c, which
    # is POLYGON_OFFSET_CLAMP): the single method keeps the offset and the array is cut before it (status file, gap list).
    singles = {e['offset']: e['name'] for e in out if not e['stride']}
    for e in out:
        if not e['stride']:
            continue
        while e['count'] > 1 and singles.get(e['offset'] + (e['count'] - 1) * e['stride'], e['name']) != e['name']:
            clash = singles[e['offset'] + (e['count'] - 1) * e['stride']]
            e['count'] -= 1
            e['note'] = ((e['note'] + '; ') if e['note'] else '') + 'cut to %d elements: the next one is %s' % (e['count'], clash)
    return out


def c_comment(text):
    return text.replace('*/', '* /')


def emit_constants(lines, entries, kind):
    """entries: dicts with name, tag, fields, values, note and either (offset, stride, count) or value."""
    seen = {}

    def name_once(name, what):
        if name in seen:
            die('duplicate identifier %s (%s and %s)' % (name, seen[name], what))
        seen[name] = what
        return name

    for e in entries:
        base = ident(e['name'], 'M')
        if e.get('tag') and base in [s for s in seen if seen[s].startswith('row ')]:
            base = base + '_' + TAGS[e['tag']].upper()
        tag_text = ' [%s+]' % TAGS[e['tag']] if e.get('tag') else ''
        note = ' ' + c_comment(e['note']) if e.get('note') else ''
        if kind == 'method':
            lines.append('inline constexpr uint32_t %s = 0x%04x;%s' % (name_once(base, 'row ' + e['name']), e['offset'],
                                                                     ('  //' + tag_text + note) if (tag_text or note) else ''))
            if e['stride']:
                lines.append('inline constexpr uint32_t %s_ARRAY_COUNT = %d, %s_ARRAY_STRIDE = 0x%x;' % (base, e['count'], base, e['stride']))
                name_once(base + '_ARRAY_COUNT', 'count')
                name_once(base + '_ARRAY_STRIDE', 'stride')
        else:
            lines.append('inline constexpr uint32_t %s = 0x%x;%s' % (name_once(base, 'row ' + e['name']), e['value'],
                                                                   ('  //' + tag_text + note) if (tag_text or note) else ''))
        for (vname, value, vtag) in e['values']:
            n = name_once(base + '_' + ident(vname, 'V'), 'value')
            lines.append('inline constexpr uint32_t %s = 0x%x;%s' % (n, value, '  // [%s+]' % TAGS[vtag] if vtag else ''))
        for (fname, lo, width, ftag, values, fnote) in e['fields']:
            fbase = base + '_' + ident(fname, 'F')
            comment = []
            if ftag:
                comment.append('[%s+]' % TAGS[ftag])
            if fnote:
                comment.append(c_comment(fnote))
            lines.append('inline constexpr Nv50Field %s{%d, %d};%s' % (name_once(fbase, 'field'), lo, width,
                                                                     ('  // ' + ' '.join(comment)) if comment else ''))
            for (vname, value, vtag) in values:
                if width < 32 and value >> width:
                    die('value %s of %s does not fit its field' % (vname, fbase))
                n = name_once(fbase + '_' + ident(vname, 'V'), 'value')
                lines.append('inline constexpr uint32_t %s = 0x%x;%s' % (n, value, '  // [%s+]' % TAGS[vtag] if vtag else ''))


def main():
    out = [LICENSE, '',
           '// GENERATED by generate_methods.py from docs/Hardware/Nvidia/NV50Tesla.Methods.md and NV50Tesla.Formats.md. Do not edit.',
           '//',
           '// Method offsets (bytes, as in the pushbuffer method header), bit fields and named values of the PGRAPH classes of the NV50',
           '// family, and the format, blend-factor and TIC/TSC values. Nv50Methods.cpp looks methods up in the row tables below.',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::nv_nv50 {', '',
           '// A bit field of a method or descriptor word: `width` bits from bit `lo`.',
           'struct Nv50Field {',
           '  uint8_t lo = 0, width = 0;',
           '  constexpr uint32_t mask() const { return (width >= 32 ? 0xffffffffu : ((1u << width) - 1u)) << lo; }',
           '  // Whether `value` fits the field.',
           '  constexpr bool fits(uint32_t value) const { return width >= 32 || (value >> width) == 0; }',
           '  // The value in place (bits outside the field dropped: check fits() first where the value comes from outside).',
           '  constexpr uint32_t encode(uint32_t value) const { return (value << lo) & mask(); }',
           '  constexpr uint32_t decode(uint32_t word) const { return (word & mask()) >> lo; }',
           '};', '',
           '// The first chip a method exists on (the companion\'s chip tags).',
           'enum class Nv50ChipTag : uint8_t { All, G84, Gt200, Gt215 };', '',
           'struct Nv50MethodRow {',
           '  uint16_t offset;   // the first (or only) method',
           '  uint16_t stride;   // 0 for a single method',
           '  uint8_t count;     // array elements (1 for a single method)',
           '  Nv50ChipTag since;',
           '  const char* name;',
           '};',
           '// One method offset of a class and the row it belongs to (for the binary search of nv50_method_lookup).',
           'struct Nv50MethodIndex {',
           '  uint16_t offset;',
           '  uint16_t row;',
           '};', '']
    tables = []
    for ns, enum_name, title in CLASSES:
        entries = parse_class(title, ns == 'common')
        out.append('namespace mthd_%s {' % ns)
        emit_constants(out, entries, 'method')
        out.append('')
        out.append('inline constexpr Nv50MethodRow kRows[] = {')
        index = []
        for r, e in enumerate(entries):
            out.append('    {0x%04x, 0x%x, %d, Nv50ChipTag::%s, "%s"},' % (e['offset'], e['stride'], e['count'], TAGS[e['tag']], e['name']))
            for i in range(e['count']):
                index.append((e['offset'] + i * e['stride'], r))
        out.append('};')
        index.sort()
        for a, b in zip(index, index[1:]):
            if a[0] == b[0]:
                # Two rows of one class at one offset: only allowed when they are one method at different chips (TEX_MISC).
                ra, rb = entries[a[1]], entries[b[1]]
                if ra['name'] != rb['name']:
                    die('two methods at 0x%x: %s and %s' % (a[0], ra['name'], rb['name']))
        out.append('inline constexpr Nv50MethodIndex kIndex[] = {')
        for i in range(0, len(index), 8):
            out.append('    ' + ' '.join('{0x%04x, %d},' % p for p in index[i:i + 8]))
        out.append('};')
        out.append('}  // namespace mthd_%s' % ns)
        out.append('')
        tables.append((ns, len(entries), len(index)))

    # Formats.
    out.append('namespace fmt {')
    entries = []
    for title in ['## Status, surface, zeta, vertex and texture format values', '## Blend factors',
                  '## TIC and TSC descriptors (32 bytes each)']:
        for value, name, fields in rows(section(formats_doc, title)):
            base, tag = split_tag(name)
            if base.endswith('(structure size, bytes)'):
                base = base.replace('(structure size, bytes)', 'BYTES')
            if not re.fullmatch(r'0x[0-9a-f]+', value):
                die('bad value ' + value)
            f, v, note = parse_fields(fields, base)
            entries.append(dict(value=int(value, 16), name=base, tag=tag, fields=f, values=v, note=note))
    emit_constants(out, entries, 'value')
    out.append('}  // namespace fmt')
    out.append('')
    out.append('}  // namespace hardware::nv_nv50')
    path = os.path.join(here, 'Nv50Methods.hpp')
    with open(path, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out) + '\n')
    for ns, n, m in tables:
        print('%s: %d rows, %d methods' % (ns, n, m))
    print('formats: %d rows' % len(entries))


main()

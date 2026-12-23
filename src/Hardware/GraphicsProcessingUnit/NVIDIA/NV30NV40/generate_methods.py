#!/usr/bin/env python3
# Writes Nv30Methods.generated.hpp from the method tables of docs/Hardware/Nvidia/NV30NV40.Methods3D.md (the Rankine and Curie 3D
# objects) and NV30NV40.Methods2D.md (the methods of every object, M2MF and the 2D objects), so that the driver's method numbers,
# fields and values cannot drift from the documents. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/generate_methods.py
# Change the documents and generate again; never edit the generated header.
#
# What is generated, per table row (`| Method | Since | Offset | Fields and values |`):
#   - `NAME` (constexpr uint32_t) for a single method, or `NAME(i)` / `NAME(i, j)` (constexpr functions) plus `NAME_COUNT` for an
#     array; a name that the database lists more than once (a layout that changed between generations) gets `_<SINCE>` appended to
#     every occurrence after the first.
#   - for every field `NAME_FIELD__SHIFT`, `NAME_FIELD__MASK` (already shifted) and, for every listed value, `NAME_FIELD_VALUE`
#     (already shifted, as in the document); "values:" rows give `NAME_VALUE`.
#   - one row per method in `kMethods3d` / `kMethods2d` (name, generation, offset, stride, count), which `Nv30Methods.cpp` searches.
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'Nvidia')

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

GENERATIONS = ['NV01', 'NV03', 'NV04', 'NV05', 'NV10', 'NV11', 'NV15', 'NV30', 'NV35', 'NV40']


def read(name):
    with open(os.path.join(DOCS, name), encoding='utf-8') as f:
        return f.read()


def cells(line):
    return [c.strip() for c in line.strip().strip('|').split('|')]


def c_string(text):
    return '"' + text.replace('\\', '\\\\').replace('"', '\\"') + '"'


def ident(text):
    out = re.sub(r'[^A-Za-z0-9_]', '_', text).upper()
    out = re.sub(r'_+', '_', out).strip('_')
    if not out:
        raise SystemExit('empty identifier from %r' % text)
    return out


OFFSET_RE = re.compile(r'^0x([0-9a-f]+)(?: \+ 0x([0-9a-f]+)\*i(?: \(i<(\d+)\))?(?: \+ 0x([0-9a-f]+)\*j)?)?$')


def parse_offset(text, where):
    m = OFFSET_RE.match(text)
    if not m:
        raise SystemExit('%s: offset %r not understood' % (where, text))
    base = int(m.group(1), 16)
    stride = int(m.group(2), 16) if m.group(2) else 0
    count = int(m.group(3)) if m.group(3) else 0
    stride_j = int(m.group(4), 16) if m.group(4) else 0
    return base, stride, count, stride_j


FIELD_RE = re.compile(r'^(.+?) \[(\d+)(?::(\d+))?\](?:: (.*))?$')
VALUE_RE = re.compile(r'^(.+?)=(0x[0-9a-f]+|\d+)$')


def parse_values(text, where):
    values = []
    for part in text.split(', '):
        part = part.strip()
        m = VALUE_RE.match(part)
        if not m:
            raise SystemExit('%s: value %r not understood' % (where, part))
        values.append((m.group(1), int(m.group(2), 0)))
    return values


def parse_fields(text, where):
    fields = []   # (name or None, lo, hi, [(value name, value)])
    if not text:
        return fields
    for part in text.split('; '):
        part = part.strip()
        if part.startswith('values: '):
            # Constants for the whole word (flags outside the named fields).
            fields.append((None, 0, 31, parse_values(part[len('values: '):], where)))
            continue
        m = FIELD_RE.match(part)
        if not m:
            raise SystemExit('%s: field %r not understood' % (where, part))
        hi = int(m.group(2))
        lo = int(m.group(3)) if m.group(3) is not None else hi
        if lo > hi or hi > 31:
            raise SystemExit('%s: bad bit range in %r' % (where, part))
        values = parse_values(m.group(4), where) if m.group(4) else []
        fields.append((m.group(1), lo, hi, values))
    return fields


def method_rows(text, doc, prefix_strip=''):
    rows = []
    for line in text.splitlines():
        if not re.match(r'^\| [A-Z0-9_]+ \| NV\d\d \|', line):
            continue
        c = cells(line)
        if len(c) != 4:
            raise SystemExit('%s: row %r has %d cells' % (doc, line, len(c)))
        name, since, offset, fields = c
        where = '%s %s' % (doc, name)
        if since not in GENERATIONS:
            raise SystemExit('%s: generation %r' % (where, since))
        if prefix_strip and name.startswith(prefix_strip):
            name = name[len(prefix_strip):]
        base, stride, count, stride_j = parse_offset(offset, where)
        rows.append({'name': name, 'since': since, 'base': base, 'stride': stride, 'count': count, 'stride_j': stride_j,
                     'fields': parse_fields(fields, where)})
    return rows


def name_rows(rows, where):
    seen = {}
    used = set()
    for r in rows:
        n = r['name']
        if n in seen:
            n = '%s_%s' % (n, r['since'])
            k = 2
            base_n = n
            while n in used:
                n = '%s_%d' % (base_n, k)
                k += 1
        seen.setdefault(r['name'], 0)
        r['ident'] = ident(n)
        if r['ident'] in used:
            raise SystemExit('%s: duplicate identifier %s' % (where, r['ident']))
        used.add(r['ident'])
    return rows


def emit_method(out, r, all_idents):
    n = r['ident']
    comment = '  // %s, since %s' % (r['name'], r['since'])
    if r['stride'] == 0:
        out.append('inline constexpr uint32_t %s = 0x%04x;%s' % (n, r['base'], comment))
    elif r['stride_j'] == 0:
        out.append('constexpr uint32_t %s(uint32_t i) { return 0x%04xu + 0x%xu * i; }%s' % (n, r['base'], r['stride'], comment))
        if r['count'] and not r.get('inferred'):
            out.append('inline constexpr uint32_t %s_COUNT = %d;' % (n, r['count']))
    else:
        out.append('constexpr uint32_t %s(uint32_t i, uint32_t j) { return 0x%04xu + 0x%xu * i + 0x%xu * j; }%s'
                   % (n, r['base'], r['stride'], r['stride_j'], comment))
        if r['count']:
            out.append('inline constexpr uint32_t %s_COUNT = %d;' % (n, r['count']))
    for fname, lo, hi, values in r['fields']:
        if fname is None:
            prefix = n
        else:
            prefix = '%s_%s' % (n, ident(fname))
            width = hi - lo + 1
            mask = ((1 << width) - 1) << lo
            out.append('inline constexpr uint32_t %s__SHIFT = %d, %s__MASK = 0x%08xu;' % (prefix, lo, prefix, mask))
        local = set()
        for vname, value in values:
            if fname is not None and fname.endswith(' (NV40)') and vname.endswith(' (NV40)'):
                vname = vname[:-len(' (NV40)')]   # the field already says NV40
            vn = '%s_%s' % (prefix, ident(vname))
            if vn in local or vn in all_idents:
                k = 2
                while '%s_%d' % (vn, k) in local or '%s_%d' % (vn, k) in all_idents:
                    k += 1
                vn = '%s_%d' % (vn, k)
            local.add(vn)
            all_idents.add(vn)
            out.append('inline constexpr uint32_t %s = 0x%xu;' % (vn, value))


def infer_counts(rows, where):
    # An array the document gives no count for (`base + stride*i`) is bounded by the table itself: its siblings are the other rows of
    # the same stride whose bases lie within one stride of it (the words of one element), and the array ends at the lowest base of any
    # other row above the highest sibling. That never lets an index reach another named method. A document count that would run into
    # another method is clamped the same way (TEX_MATRIX: "i<16" of 0x40-byte matrices would reach SCISSOR_HORIZ at 0x08c0; the 16 is
    # the words of one matrix). Unit decisions, listed in the status file; every other document count is kept.
    limits = {}
    for r in rows:
        if r['stride'] == 0:
            continue
        siblings = [o for o in rows if o['stride'] == r['stride'] and abs(o['base'] - r['base']) < r['stride']]
        sibling_ids = set(id(o) for o in siblings)
        first = min(o['base'] for o in siblings)
        last = max(o['base'] for o in siblings)
        limit = min([o['base'] for o in rows if o['base'] > last and id(o) not in sibling_ids] + [0x2000])
        count = (limit - first) // r['stride']
        if count < 1:
            raise SystemExit('%s %s: no room for the array' % (where, r['name']))
        limits[id(r)] = count
    clamped = []
    for r in rows:
        r['inferred'] = False
        if r['stride'] == 0:
            continue
        count = limits[id(r)]
        if r['count'] == 0:
            r['count'] = count
            r['inferred'] = True
        elif r['count'] > count:
            clamped.append('%s %d -> %d' % (r['name'], r['count'], count))
            r['count'] = count
            r['inferred'] = True
    return clamped


def emit_table(out, table_name, rows):
    out.append('inline constexpr Nv30MethodRow %s[] = {' % table_name)
    for r in rows:
        out.append('    {%s, Nv30MethodGeneration::%s, 0x%04x, 0x%x, %d, 0x%x, %s},'
                   % (c_string(r['name']), r['since'].capitalize(), r['base'], r['stride'], r['count'], r['stride_j'],
                      'true' if r['inferred'] else 'false'))
    out.append('};')


def common_rows(text):
    start = text.index('## Methods of every subchannel and object')
    end = text.index('## Memory to memory format')
    rows = []
    for line in text[start:end].splitlines():
        if not re.match(r'^\| 0x[0-9a-f]{4} \|', line):
            continue
        c = cells(line)
        offset = int(c[0], 16)
        name = c[1].split(' (')[0]
        pfifo = c[2] == 'PFIFO'
        if c[2] not in ('PFIFO', 'engine'):
            raise SystemExit('Methods2D common %s: handler %r' % (name, c[2]))
        rows.append((ident(name), offset, pfifo, c[1]))
    return rows


SCOPES = {'all': 'All', 'Rankine': 'Rankine', 'Curie': 'Curie'}


def raw_rows(text):
    # "Methods used by Mesa that the database does not name": (first, last, stride, scope, use).
    start = text.index('## Methods used by Mesa that the database does not name')
    end = text.index('## 3D object methods')
    rows = []
    for line in text[start:end].splitlines():
        if not re.match(r'^\| 0x[0-9a-f]{4}', line):
            continue
        c = cells(line)
        off, scope, use = c[0], c[1], c[2]
        if scope not in SCOPES:
            raise SystemExit('Methods3D raw %s: scope %r' % (off, scope))
        m = re.match(r'^0x([0-9a-f]+) \+ 0x([0-9a-f]+)\*i$', off)
        if m:
            n = re.search(r'i < (\d+)', use)
            if not n:
                raise SystemExit('Methods3D raw %s: array without a count' % off)
            first, stride = int(m.group(1), 16), int(m.group(2), 16)
            # Each element is a block of `stride` bytes of words (the use column names its words).
            rows.append((first, first + stride * int(n.group(1)) - 4, 4, scope, use))
            continue
        m = re.match(r'^0x([0-9a-f]+)\.\.0x([0-9a-f]+)$', off)
        if m:
            rows.append((int(m.group(1), 16), int(m.group(2), 16), 4, scope, use))
            continue
        parts = off.split(' / ')
        words = 1
        m = re.match(r'^(Two|Three|Four) (floats|words)', use)
        if m:
            # A method written with several data words in one increasing header covers the words after it.
            words = {'Two': 2, 'Three': 3, 'Four': 4}[m.group(1)]
        for part in parts:
            if not re.match(r'^0x[0-9a-f]+$', part):
                raise SystemExit('Methods3D raw: offset %r not understood' % off)
            v = int(part, 16)
            rows.append((v, v + 4 * (words - 1), 4, scope, use))
    return rows


def main():
    m3 = read('NV30NV40.Methods3D.md')
    m2 = read('NV30NV40.Methods2D.md')
    rows3 = name_rows(method_rows(m3[m3.index('## 3D object methods'):], 'Methods3D', '3D_'), 'Methods3D')
    rows2 = name_rows(method_rows(m2[m2.index('## Memory to memory format'):], 'Methods2D'), 'Methods2D')
    clamped = infer_counts(rows3, 'Methods3D')
    if clamped != ['TEX_MATRIX 16 -> 8']:
        raise SystemExit('Methods3D: document counts that overlap other methods changed: %s (check them, then update this list)'
                         % ', '.join(clamped))
    # The 2D table holds many objects, each with its own method space, so a neighbour row says nothing about an array's end there.
    for r in rows2:
        r['inferred'] = False
        if r['stride'] and not r['count']:
            raise SystemExit('Methods2D %s: an array without a count' % r['name'])
    common = common_rows(m2)
    raw = raw_rows(m3)
    if len(rows3) < 200 or len(rows2) < 200 or len(common) < 10:
        raise SystemExit('too few rows: 3D %d, 2D %d, common %d' % (len(rows3), len(rows2), len(common)))

    out = [LICENSE, '',
           '// The object methods of docs/Hardware/Nvidia/NV30NV40.Methods3D.md (Rankine and Curie 3D objects) and NV30NV40.Methods2D.md',
           '// (methods of every subchannel, M2MF and the 2D objects). Generated by generate_methods.py beside this file; do not edit:',
           '// change the documents and generate again. Offsets are byte offsets in the object\'s method space; field values are',
           '// already shifted into place, as in the documents.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::nv_nv30 {', '',
           '// The generation prefix of a method name in the databases ("Since").',
           'enum class Nv30MethodGeneration : uint8_t { %s };' % ', '.join(g.capitalize() for g in GENERATIONS), '',
           'struct Nv30MethodRow {',
           '  const char* name;',
           '  Nv30MethodGeneration since;',
           '  uint16_t base;',
           '  uint16_t stride;      // 0: a single method',
           '  uint16_t count;       // array length (the document\'s, or inferred when `inferred`)',
           '  uint16_t stride_j;    // second index of a two-dimensional array (0: none)',
           '  bool inferred;        // the document gives no count: bounded by the next unrelated method (generate_methods.py)',
           '};', '',
           '// --- Methods of every subchannel and object (Methods2D.md, first table) ---',
           'namespace nv30_common {']
    for n, offset, pfifo, label in common:
        out.append('inline constexpr uint32_t %s = 0x%04x;  // %s, %s' % (n, offset, label, 'PFIFO' if pfifo else 'engine'))
    out.append('}  // namespace nv30_common')
    out.append('')
    out.append('struct Nv30CommonMethodRow {')
    out.append('  uint16_t offset;')
    out.append('  bool pfifo;   // executed by PFIFO, not sent to the engine')
    out.append('};')
    out.append('inline constexpr Nv30CommonMethodRow kCommonMethods[] = {')
    for n, offset, pfifo, label in common:
        out.append('    {0x%04x, %s},' % (offset, 'true' if pfifo else 'false'))
    out.append('};')
    out.append('')
    out.append('// --- 3D objects (Methods3D.md), names without the "3D_" prefix ---')
    out.append('// NAME_COUNT is the document\'s count; arrays it gives none for have only the inferred count of the row tables below.')
    out.append('namespace nv30_3d {')
    idents = set(r['ident'] for r in rows3)
    for r in rows3:
        emit_method(out, r, idents)
    out.append('}  // namespace nv30_3d')
    out.append('')
    out.append('// --- M2MF and 2D objects (Methods2D.md) ---')
    out.append('namespace nv30_2d {')
    idents = set(r['ident'] for r in rows2)
    for r in rows2:
        emit_method(out, r, idents)
    out.append('}  // namespace nv30_2d')
    out.append('')
    out.append('// The methods Mesa sends that the database does not name (Methods3D.md, first table): words first..last, every 4 bytes.')
    out.append('enum class Nv30RawMethodScope : uint8_t { All, Rankine, Curie };')
    out.append('struct Nv30RawMethodRow {')
    out.append('  uint16_t first, last;')
    out.append('  Nv30RawMethodScope scope;')
    out.append('};')
    out.append('inline constexpr Nv30RawMethodRow kRawMethods3d[] = {')
    for first, last, stride, scope, use in raw:
        out.append('    {0x%04x, 0x%04x, Nv30RawMethodScope::%s},' % (first, last, SCOPES[scope]))
    out.append('};')
    out.append('')
    emit_table(out, 'kMethods3d', rows3)
    out.append('')
    emit_table(out, 'kMethods2d', rows2)
    out.append('')
    out.append('inline constexpr uint32_t kMethods3dRows = %d, kMethods2dRows = %d, kCommonMethodRows = %d, kRawMethods3dRows = %d;'
               % (len(rows3), len(rows2), len(common), len(raw)))
    out.append('')
    out.append('}  // namespace hardware::nv_nv30')
    path = os.path.join(HERE, 'Nv30Methods.generated.hpp')
    with open(path, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out) + '\n')
    print('wrote %s: %d 3D, %d 2D, %d common methods' % (path, len(rows3), len(rows2), len(common)))


if __name__ == '__main__':
    sys.exit(main())

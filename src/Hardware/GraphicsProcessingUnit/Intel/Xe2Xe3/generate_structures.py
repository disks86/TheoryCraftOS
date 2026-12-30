#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify it under the terms of the GNU Affero General Public License as
# published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version. See
# <https://www.gnu.org/licenses/>.
#
# Writes IntelXe2StructureTables.hpp from docs/Hardware/Intel/Xe2Xe3.Structures.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/generate_structures.py
#
# The state structures (xe2, then the ones xe3 and xe3p redefine), the ray-tracing structures (xe2_rt, xe3_rt) and the enumerations
# (xe2, xe3, xe3p) of the companion, inside `cmd::st`:
#   namespace <generation>::st_<name>   kLength (dwords), and a CmdField per field with its named values and its default
#                                        (`k<Field>Default`), field dwords relative to the structure's own dword 0
#   namespace <generation>::enum_<name> one constant per value
# The field notation is that of the Commands companion and is read with generate_commands.py's parser. A repeated group is given as
# kGroupDword / kGroupBits with its fields relative to it; a group nested in a group is not expanded.
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.dont_write_bytecode = True   # no __pycache__ in the source tree
sys.path.insert(0, HERE)
import generate_commands as gc  # noqa: E402  (the sibling generator: its field parser and name helpers)

REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
SOURCE = os.path.join(REPO, 'docs/Hardware/Intel/Xe2Xe3.Structures.md')
TARGET = os.path.join(HERE, 'IntelXe2StructureTables.hpp')

SECTIONS = [
    ('## Xe2 state structures', 'xe2', 'struct'),
    ('## Xe3 state structures that differ', 'xe3', 'struct'),
    ('## Xe3P state structures that differ', 'xe3p', 'struct'),
    ('## Ray-tracing structures (Xe2', 'xe2_rt', 'struct'),
    ('## Ray-tracing structures changed in Xe3', 'xe3_rt', 'struct'),
    ('## Enumerations (Xe2)', 'xe2', 'enum'),
    ('## Enumerations added or changed in Xe3P', 'xe3p', 'enum'),
    ('## Enumerations added or changed in Xe3', 'xe3', 'enum'),
]


def fail(message):
    sys.stderr.write('generate_structures.py: ' + message + '\n')
    sys.exit(1)


def cells_of(line):
    return [c.strip() for c in line.strip().strip('|').split('|')]


def table_rows(lines, start, end, first_header):
    rows = []
    for line in lines[start:end]:
        if not line.startswith('| ') or line.startswith('| ' + first_header) or line.startswith('|---'):
            continue
        rows.append(cells_of(line))
    return rows


def split_top(text):
    """Splits a Fields cell at <br>, keeping a group's braces whole."""
    parts, depth, current = [], 0, ''
    for piece in text.split('<br>'):
        current = piece if not current else current + '<br>' + piece
        depth = current.count('{') - current.count('}')
        if depth == 0:
            parts.append(current.strip())
            current = ''
    if current:
        fail('unbalanced group in %r' % text[:80])
    return [p for p in parts if p]


def emit_field(out, f, used, prefix):
    base = 'k' + prefix + gc.pascal(f['name'])
    name = base
    if name in used:
        name = '%sDw%d' % (base, f['dw'])
        n = 2
        while name in used:
            name = '%sDw%d_%d' % (base, f['dw'], n)
            n += 1
    used[name] = True
    out.append('inline constexpr CmdField %s{%d, %d, %d};' % (name, f['dw'], f['shift'], f['bits']))
    for value, label in f['values']:
        vname = name + gc.pascal(label)
        if vname in used:
            continue
        used[vname] = True
        out.append('inline constexpr uint32_t %s = %d;' % (vname, value & 0xFFFFFFFF))
    if f['default'] is not None and re.match(r'^-?\d+$', f['default']):
        dname = name + 'Default'
        if dname not in used:
            used[dname] = True
            out.append('inline constexpr uint32_t %s = %d;' % (dname, int(f['default']) & 0xFFFFFFFF))


def emit_structure(out, row):
    if len(row) < 4:
        fail('short structure row: %r' % row)
    name, length, defined, fields = row[:4]
    ns = 'st_' + gc.snake(name)
    out.append('namespace %s {   // %s (%s)' % (ns, name, defined))
    used = {'kLength': True}
    groups = []
    for part in split_top(fields):
        gm = re.match(r'^group x(\d+) at dw(\d+), (\d+) bits each \{(.*)\}$', part)
        if gm:
            tag = 'Group' if not groups else 'Group%d' % (len(groups) + 1)
            groups.append((tag, int(gm.group(1)), int(gm.group(2)), int(gm.group(3))))
            inner = gm.group(4)
            if '{' not in inner:
                for sub in inner.split(';'):
                    if not sub.strip():
                        continue
                    f = gc.parse_field(sub)
                    if not f:
                        fail('%s: cannot read group field %r' % (name, sub))
                    emit_field(out, f, used, tag)
            continue
        f = gc.parse_field(part)
        if not f:
            fail('%s: cannot read field %r' % (name, part))
        emit_field(out, f, used, '')
    out.append('inline constexpr uint32_t kLength = %d;' % int(length))
    for tag, count, dw, bits in groups:
        out.append('inline constexpr uint32_t k%sCount = %d;' % (tag, count))
        out.append('inline constexpr uint32_t k%sDword = %d;' % (tag, dw))
        out.append('inline constexpr uint32_t k%sBits = %d;' % (tag, bits))
    out.append('}  // namespace ' + ns)


def emit_enum(out, row):
    if len(row) < 3:
        fail('short enumeration row: %r' % row)
    name, defined, values = row[:3]
    ns = 'enum_' + gc.snake(name)
    out.append('namespace %s {   // %s (%s)' % (ns, name, defined))
    used = set()
    for item in values.split(','):
        item = item.strip()
        m = re.match(r'^(0x[0-9a-fA-F]+|-?\d+)=(.+)$', item)
        if not m:
            fail('%s: cannot read value %r' % (name, item))
        vname = 'k' + gc.pascal(m.group(2))
        if vname in used:
            fail('%s: %s twice' % (name, vname))
        used.add(vname)
        out.append('inline constexpr uint32_t %s = %d;' % (vname, int(m.group(1), 0) & 0xFFFFFFFF))
    out.append('}  // namespace ' + ns)


def main():
    with open(SOURCE, encoding='utf-8') as f:
        lines = f.read().split('\n')
    heads = [i for i, line in enumerate(lines) if line.startswith('## ')]
    found = {}
    for k, i in enumerate(heads):
        end = heads[k + 1] if k + 1 < len(heads) else len(lines)
        for prefix, gen, kind in SECTIONS:
            if lines[i].startswith(prefix):
                if (gen, kind) in found:
                    continue
                header = 'Structure' if kind == 'struct' else 'Enumeration'
                found[(gen, kind)] = table_rows(lines, i, end, header)
                break
    for _, gen, kind in SECTIONS:
        if (gen, kind) not in found:
            fail('section %s %s not found' % (gen, kind))
    counts = []
    out = [gc.LICENSE, '',
           '// The state structures and enumerations of docs/Hardware/Intel/Xe2Xe3.Structures.md (Mesa\'s genxml for Xe2, Xe3, Xe3P and',
           '// the ray-tracing files). Generated by generate_structures.py beside this file: change the document and generate again; do not',
           '// edit this file. A structure absent from xe3/xe3p is the Xe2 one; xe3_rt is used by Xe3 and Xe3P.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2CommandTables.hpp"', '',
           'namespace hardware::intel_xe2::cmd::st {', '']
    for gen in ('xe2', 'xe3', 'xe3p', 'xe2_rt', 'xe3_rt'):
        out.append('namespace %s {' % gen)
        names = set()
        structs = found[(gen, 'struct')]
        for row in structs:
            if row[0] in names:
                fail('%s: %s listed twice' % (gen, row[0]))
            names.add(row[0])
            emit_structure(out, row)
        enums = found.get((gen, 'enum'), [])
        for row in enums:
            emit_enum(out, row)
        counts.append('%s %d+%d' % (gen, len(structs), len(enums)))
        out.append('}  // namespace %s' % gen)
        out.append('')
    out += ['}  // namespace hardware::intel_xe2::cmd::st', '']
    with open(TARGET, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))
    print('wrote %s: %s' % (os.path.relpath(TARGET, REPO), ', '.join(counts)))


if __name__ == '__main__':
    main()

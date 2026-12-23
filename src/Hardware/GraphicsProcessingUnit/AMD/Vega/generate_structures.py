#!/usr/bin/env python3
# Writes AmdGfx9Structures.hpp from docs/Hardware/AMD/Vega.Structures.md: the dword index of every field of the GFX9 memory structures
# (v9_mqd, v9_mqd_allocation, v9_sdma_mqd, v9_ce_ib_state, v9_de_ib_state, v9_gfx_meta_data) and each structure's size. Run from
# anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Vega/generate_structures.py
# The companion is the specification: change it and run this again; never edit the generated header by hand. The script fails when a
# table has a gap, an overlap, a repeated field or a size that disagrees with its "Size:" line.
import os
import re
import sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))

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

# Companion heading -> C++ namespace.
STRUCTS = [
    ('v9_mqd', 'mqd'),
    ('v9_mqd_allocation', 'mqd_allocation'),
    ('v9_sdma_mqd', 'sdma_mqd'),
    ('v9_ce_ib_state', 'ce_ib_state'),
    ('v9_de_ib_state', 'de_ib_state'),
    ('v9_gfx_meta_data', 'gfx_meta_data'),
]


def fail(message):
    sys.stderr.write('generate_structures.py: ' + message + '\n')
    sys.exit(1)


def pascal(name):
    # Field names mix snake case and camel case (ce_ibOffset_ib1, draw_indirect_baseLo): split on underscores, keep inner capitals.
    out = []
    for part in [p for p in name.split('_') if p]:
        out.append(part[0].upper() + part[1:])
    return ''.join(out)


def parse(text):
    sections = {}
    current = None
    for line in text.splitlines():
        heading = re.match(r'^## `([a-z0-9_]+)`\s*$', line)
        if heading:
            current = heading.group(1)
            sections[current] = {'size': None, 'rows': []}
            continue
        if current is None:
            continue
        size = re.match(r'^Size: (\d+) dwords \((\d+) bytes\)\.$', line)
        if size:
            words, nbytes = int(size.group(1)), int(size.group(2))
            if words * 4 != nbytes:
                fail('%s: %d dwords is not %d bytes' % (current, words, nbytes))
            sections[current]['size'] = words
            continue
        row = re.match(r'^\| (\d+)(?:-(\d+))? \| (.+?) \|$', line)
        if row:
            first = int(row.group(1))
            last = int(row.group(2)) if row.group(2) else first
            sections[current]['rows'].append((first, last, row.group(3).strip()))
    return sections


def fields_of(name, section):
    if section['size'] is None:
        fail('%s: no Size line' % name)
    expected = 0
    seen = set()
    fields = []
    for first, last, text in section['rows']:
        if first != expected or last < first:
            fail('%s: row %d-%d does not follow dword %d' % (name, first, last, expected - 1))
        expected = last + 1
        if text.startswith('reserved'):
            continue
        nested = re.match(r'^([A-Za-z0-9_]+): `([a-z0-9_]+)` \((\d+) dwords\)$', text)
        if nested:
            field = nested.group(1)
            if int(nested.group(3)) != last - first + 1:
                fail('%s: %s spans %d dwords, not %s' % (name, field, last - first + 1, nested.group(3)))
            fields.append((field, first, last - first + 1, nested.group(2)))
        else:
            # "compute_static_thread_mgmt_se4 (GC 9.4.3: compute_current_logic_xcc_id)": the GFX9 name is the first one.
            field = re.match(r'^([A-Za-z0-9_]+)', text)
            if not field:
                fail('%s: cannot read field "%s"' % (name, text))
            field = field.group(1)
            if last != first:
                fail('%s: field %s spans several dwords without a structure' % (name, field))
            fields.append((field, first, 1, None))
        if field in seen:
            fail('%s: field %s repeated' % (name, field))
        seen.add(field)
    if expected != section['size']:
        fail('%s: rows end at dword %d, size is %d' % (name, expected, section['size']))
    return fields


def main():
    path = os.path.join(repo, 'docs', 'Hardware', 'AMD', 'Vega.Structures.md')
    with open(path, encoding='utf-8') as f:
        sections = parse(f.read())
    out = [LICENSE, '',
           '// The GFX9 memory structures of docs/Hardware/AMD/Vega.Structures.md as dword indices: generated from that companion by',
           '// generate_structures.py beside this file, so that the two cannot drift. Do not edit this file.',
           '//',
           '// k<Field> is the dword index of a field, kWords the size of the structure. A field that is itself a structure has k<Field> (its first',
           '// dword) and k<Field>Words.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::amd_gfx9::structs {',
           '']
    sizes = {}
    for heading, namespace in STRUCTS:
        if heading not in sections:
            fail('missing section %s' % heading)
        fields = fields_of(heading, sections[heading])
        out.append('// `%s`' % heading)
        out.append('namespace %s {' % namespace)
        out.append('inline constexpr uint32_t kWords = %d;' % sections[heading]['size'])
        for field, index, words, nested in fields:
            constant = 'k' + pascal(field)
            out.append('inline constexpr uint32_t %s = %d;' % (constant, index))
            if nested is not None:
                if nested not in sizes or sizes[nested] != words:
                    fail('%s: nested %s of %d dwords does not match its own table' % (heading, nested, words))
                out.append('inline constexpr uint32_t %sWords = %d;' % (constant, words))
        out.append('}  // namespace %s' % namespace)
        out.append('')
        sizes[heading] = sections[heading]['size']
    out.append('}  // namespace hardware::amd_gfx9::structs')
    out.append('')
    target = os.path.join(root, 'AmdGfx9Structures.hpp')
    with open(target, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))
    print('wrote %s' % os.path.relpath(target, repo))


if __name__ == '__main__':
    main()

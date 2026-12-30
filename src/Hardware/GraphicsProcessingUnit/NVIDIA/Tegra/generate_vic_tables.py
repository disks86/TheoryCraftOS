#!/usr/bin/env python3
# Writes NvTegraVicTables.hpp from docs/Hardware/Nvidia/Tegra.VideoEngines.md: the VIC class CEB6 methods with their field values (section 3), the
# configuration structures of VIC 3.0, 4.0, 4.1, 4.2 and 5.x and the enumerations of vic_ceb6_types.h (section 4). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/generate_vic_tables.py
# The header is generated so that the tables and the document cannot drift: change the document and generate again; do not edit the header.
import os, re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md = open(os.path.join(repo, 'docs/Hardware/Nvidia/Tegra.VideoEngines.md'), encoding='utf-8').read()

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


def between(start_heading, end_heading):
    start = md.index('\n' + start_heading + '\n')
    end = md.index('\n' + end_heading, start + 1)
    return md[start:end]


def ident(name):
    """SET_CONFIG_STRUCT_OFFSET -> kSetConfigStructOffset"""
    return 'k' + ''.join(part.capitalize() for part in name.split('_') if part)


# --- the VIC class CEB6 methods (section 3)
cls = between('### VIC class CEB6 (VIC 5.x) (`clceb6.h`)', '### NVJPG class E7D0')
methods, fields, current = [], [], None
for line in cls.splitlines():
    m = re.match(r'\| ([A-Z0-9_]*) \| (0x[0-9a-f]+|) \| ([A-Z0-9_]+) \| (\d+)(?::(\d+))? \| (.*?) ?\|$', line)
    if not m:
        continue
    name, offset, field, hi, lo, values = m.groups()
    if name:
        current = name
        methods.append((name, int(offset, 16)))
    hi = int(hi)
    lo = int(lo) if lo is not None else hi
    vals = []
    for item in values.split(','):
        item = item.strip()
        if item:
            k, _, v = item.partition(' = ')
            vals.append((k.strip(), int(v, 0)))
    fields.append((current, field, lo, hi - lo + 1, vals))
md_methods = dict(methods)
assert md_methods['EXECUTE'] == 0x300 and md_methods['SET_CONFIG_STRUCT_OFFSET'] == 0x708 and md_methods['SET_OUTPUT_SURFACE_LUMA_OFFSET'] == 0x720
assert md_methods['SET_STATUS_OFFSET'] == 0x738 and md_methods['SET_CONTROL_PARAMS'] == 0x704, methods

# --- the structures (section 4), one set per VIC version
SCALAR = {'uint64_t': 8, 'uint32_t': 4, 'int32_t': 4, 'uint16_t': 2, 'int16_t': 2, 'uint8_t': 1, 'int8_t': 1, 'float': 4}
versions = [('vic30', '### VIC 3.0 (Tegra124) (`vic30.h`)', '### VIC 4.0'),
            ('vic40', '### VIC 4.0 (Tegra210) (`vic40.h`)', '### VIC 4.1'),
            ('vic41', '### VIC 4.1 (Tegra186) (`vic41.h`)', '### VIC 4.2'),
            ('vic42', '### VIC 4.2 (Tegra194) (`vic42.h`)', '### VIC 5.x'),
            ('vic5', '### VIC 5.x (`vic_ceb6_types.h`)', '## 5. NVDEC structures')]
layouts = []   # (namespace, [(struct, size, rows)], [(enum, [(name, value)])])
for ns, start, end in versions:
    text = between(start, end)
    structs, enums = [], []
    for part in re.split(r'\n#### ', text)[1:]:
        head, _, body = part.partition('\n')
        e = re.fullmatch(r'enum (\w+)', head.strip())
        if e:
            items = re.findall(r'^\| (\w+) \| (\d+) \|$', body, re.M)
            enums.append((e.group(1), [(n, int(v)) for n, v in items]))
            continue
        m = re.fullmatch(r'(\w+) \(struct, (\d+) bytes\)', head.strip())
        assert m, head
        rows = []
        for line in body.splitlines():
            r = re.match(r'\| (0x[0-9a-f]+) \| (\d+(?::\d+)?|-) \| ([^|]+?) \| ([^|]+?) \|$', line)
            if not r:
                continue
            offset, bits, field, ftype = int(r.group(1), 16), r.group(2), r.group(3), r.group(4)
            lo, width = 0, 0
            if bits != '-':
                hi_s, _, lo_s = bits.partition(':')
                hi = int(hi_s)
                lo = int(lo_s) if lo_s else hi
                width = hi - lo + 1
            t = re.fullmatch(r'(\w+)(?: : \d+)?((?:\[\d+\])*)', ftype.strip())
            assert t, ftype
            count = 1
            for d in re.findall(r'\[(\d+)\]', t.group(2)):
                count *= int(d)
            rows.append((field, offset, lo, width, t.group(1), count))
        structs.append((m.group(1), int(m.group(2)), rows))
    layouts.append((ns, structs, enums))

sizes_of = {ns: {name: size for name, size, _ in structs} for ns, structs, _ in layouts}
assert sizes_of['vic30']['ConfigStruct'] == 9152 and sizes_of['vic40']['ConfigStruct'] == 1552
assert sizes_of['vic41']['ConfigStruct'] == 2960 and sizes_of['vic42']['ConfigStruct'] == 2960
assert sizes_of['vic5']['CompositorConfigStruct'] == 5376 and sizes_of['vic5']['vic_status_s'] == 12
assert sizes_of['vic40']['SlotStruct'] == 176 and sizes_of['vic41']['FilterStruct'] == 8320

out = [LICENSE, '',
       '// The VIC interface of docs/Hardware/Nvidia/Tegra.VideoEngines.md (sections 3 and 4), generated by generate_vic_tables.py beside this file.',
       '// Do not edit: change the document and generate again.',
       '#pragma once',
       '#include <stdint.h>',
       '#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideoTables.hpp"',
       '',
       'namespace hardware::nv_tegra {',
       '',
       '// VIC class CEB6 (VIC 5.x) methods: byte offsets (send offset >> 2 to METHOD_OFFSET).',
       'namespace vic5_method {',
       'inline constexpr uint32_t kClass = 0xCEB6;']
for name, offset in methods:
    out.append('inline constexpr uint32_t %s = 0x%04x;' % (ident(name), offset))
out.append('}  // namespace vic5_method')
out.append('namespace vic5_field {')
seen = set()
for method, field, lo, width, vals in fields:
    base = ident(method) + ''.join(p.capitalize() for p in field.split('_'))
    if base in seen:
        continue
    seen.add(base)
    out.append('inline constexpr uint32_t %sShift = %d, %sWidth = %d;' % (base, lo, base, width))
    for k, v in vals:
        out.append('inline constexpr uint32_t %s%s = %d;' % (base, ''.join(p.capitalize() for p in k.split('_')), v))
out.append('}  // namespace vic5_field')
out.append('')

enum_count = 0
for ns, structs, enums in layouts:
    if enums:
        out.append('// The enumerations of %s: one namespace each.' % ns)
        out.append('namespace %s_enum {' % ns)
        for name, items in enums:
            out.append('namespace %s {' % name)
            for n, v in items:
                out.append('inline constexpr uint32_t k%s = %d;' % (n, v))
            out.append('}  // namespace %s' % name)
            enum_count += 1
        out.append('}  // namespace %s_enum' % ns)
        out.append('')
    out.append('// The structures of %s, one namespace each: kSize and every field (an array or structure field: all its bytes).' % ns)
    out.append('namespace %s_layout {' % ns)
    sizes = sizes_of[ns]
    for name, size, rows in structs:
        out.append('namespace %s {' % name)
        out.append('inline constexpr uint32_t kSize = %d;' % size)
        used = {}
        for i, (field, offset, lo, width, base, count) in enumerate(rows):
            fid = re.sub(r'\W', '', field)
            used[fid] = used.get(fid, 0) + 1
            if used[fid] > 1:
                fid += '_%d' % used[fid]
            if width:
                byte = offset + lo // 8
                assert byte + (lo % 8 + width + 7) // 8 <= size, (ns, name, field)
                out.append('inline constexpr NvTegraVideoField %s{0x%03x, 0, %d, %d};' % (fid, byte, lo % 8, width))
                continue
            element = SCALAR.get(base) or sizes.get(base)
            assert element, (ns, name, field, base)
            nbytes = element * count
            assert offset + nbytes <= size, (ns, name, field)
            out.append('inline constexpr NvTegraVideoField %s{0x%03x, %d, 0, 0};' % (fid, offset, nbytes))
            if base in sizes and count > 1:
                out.append('inline constexpr uint32_t %sStride = %d, %sCount = %d;' % (fid, element, fid, count))
        out.append('}  // namespace %s' % name)
    out.append('}  // namespace %s_layout' % ns)
    out.append('')
out.append('}  // namespace hardware::nv_tegra')
out.append('')

with open(os.path.join(root, 'NvTegraVicTables.hpp'), 'w', encoding='utf-8') as f:
    f.write('\n'.join(out))
print('NvTegraVicTables.hpp: %d methods, %d enumerations, %d structures' % (len(methods), enum_count, sum(len(s) for _, s, _ in layouts)))

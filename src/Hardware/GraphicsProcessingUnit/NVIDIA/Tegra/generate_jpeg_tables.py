#!/usr/bin/env python3
# Writes NvTegraJpegTables.hpp from docs/Hardware/Nvidia/Tegra.VideoEngines.md: the NVJPG class E7D0 methods with their field values, its error codes
# (section 3, "NVJPG class E7D0") and the layout of every structure of nvjpg_drv.h (section 6). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/generate_jpeg_tables.py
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


def section(start_heading, end_heading):
    start = md.index('\n' + start_heading + '\n')
    end = md.index('\n' + end_heading, start + 1)
    return md[start:end]


def camel(name):
    return ''.join(part.capitalize() for part in name.split('_') if part)


# --- the class methods and their fields
cls = section('### NVJPG class E7D0 (`cle7d0.h`)', '### NVENC class C5B7')
methods, fields = [], []
current = None
for line in cls.splitlines():
    m = re.match(r'\| ([A-Z0-9_]*) \| (0x[0-9a-f]+|) \| ([A-Z0-9_]+) \| (\d+)(?::(\d+))? \| (.*?) ?\|$', line)
    if not m:
        continue
    name, offset, field, hi, lo, values = m.groups()
    if name:
        current = name
        methods.append((name, int(offset, 16)))
    assert current, line
    hi = int(hi)
    lo = int(lo) if lo is not None else hi
    named = []
    for item in values.split(','):
        item = item.strip()
        if item:
            k, _, v = item.partition(' = ')
            named.append((k.strip(), int(v, 0)))
    fields.append((current, field, lo, hi - lo + 1, named))
by_name = dict(methods)
assert len(methods) == 18, len(methods)
assert by_name['EXECUTE'] == 0x300 and by_name['SET_IN_DRV_PIC_SETUP'] == 0x708 and by_name['SET_CUR_PIC_CHROMA_V'] == 0x71c, methods

errors = []
for line in cls[cls.index('Interrupt and error codes'):].splitlines():
    m = re.match(r'\| ([A-Z0-9_]+) \| (0x[0-9a-f]+) \|$', line)
    if m:
        errors.append((m.group(1), int(m.group(2), 16)))
assert errors[0] == ('ERROR_NONE', 0) and errors[-1] == ('ERROR_JPGBAD_MAGIC', 0x30000004) and len(errors) == 22, errors

# --- the structures of nvjpg_drv.h (section 6, to the end of the document)
drv = md[md.index('\n## 6. NVJPG structures\n'):]
SCALAR = {'unsigned int': 4, 'int': 4, 'unsigned short': 2, 'short': 2, 'unsigned char': 1, 'char': 1}
structs = []   # (name, size, [(field, offset, lo, width, base, count, dims)])
for part in re.split(r'\n#### ', drv)[1:]:
    head, _, body = part.partition('\n')
    m = re.fullmatch(r'(\w+) \(struct, (\d+) bytes\)', head.strip())
    if not m:
        continue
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
        t = re.fullmatch(r'(.+?)(?: : \d+)?((?:\[\d+\])*)', ftype)
        base = t.group(1).strip()
        dims = [int(d) for d in re.findall(r'\[(\d+)\]', t.group(2))]
        count = 1
        for d in dims:
            count *= d
        rows.append((field, offset, lo, width, base, count, dims))
    structs.append((m.group(1), int(m.group(2)), rows))
sizes = {name: size for name, size, _ in structs}
assert sizes['nvjpg_drv_pic_param_s'] == 2880 and sizes['nvjpg_dec_status'] == 32 and sizes['nvjpg_enc_status'] == 32, sizes
for name, size, rows in structs:
    end = 0
    for field, offset, lo, width, base, count, dims in rows:
        if width:
            assert lo + width <= 8 * size, (name, field)
            continue
        element = SCALAR.get(base, sizes.get(base))
        assert element, (name, base)
        assert offset >= end, (name, field, 'overlaps the field before it')
        end = offset + element * count
    assert end <= size, (name, end, size)

out = [LICENSE, '',
       '// The NVJPG interface of docs/Hardware/Nvidia/Tegra.VideoEngines.md (sections 3 "NVJPG class E7D0" and 6), generated by generate_jpeg_tables.py',
       '// beside this file. Do not edit: change the document and generate again.',
       '#pragma once',
       '#include <stdint.h>',
       '#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideoTables.hpp"',
       '',
       'namespace hardware::nv_tegra {',
       '',
       '// NVJPG class E7D0 methods: byte offsets (send offset >> 2 to METHOD_OFFSET).',
       'namespace nvjpg_method {',
       'inline constexpr uint32_t kClass = 0xE7D0;']
for name, offset in methods:
    out.append('inline constexpr uint32_t k%s = 0x%04x;' % (camel(name), offset))
out.append('}  // namespace nvjpg_method')
out.append('')
out.append('// The fields of the methods: shift and width, and their named values.')
out.append('namespace nvjpg_field {')
for method, field, lo, width, named in fields:
    base = 'k' + camel(method) + camel(field)
    out.append('inline constexpr uint32_t %sShift = %d, %sWidth = %d;' % (base, lo, base, width))
    for k, v in named:
        out.append('inline constexpr uint32_t %s%s = %d;' % (base, camel(k), v))
out.append('}  // namespace nvjpg_field')
out.append('')
out.append('// The interrupt and error codes of cle7d0.h (what nvjpg_dec_status.error_status and the engine report).')
out.append('struct NvTegraJpegErrorName {')
out.append('  uint32_t value;')
out.append('  const char* name;')
out.append('};')
out.append('inline constexpr NvTegraJpegErrorName kNvjpgErrors[] = {')
for name, value in errors:
    out.append('    {0x%08x, "%s"},' % (value, name))
out.append('};')
out.append('inline constexpr uint32_t kNvjpgErrorCount = %d;' % len(errors))
out.append('')
out.append('// The structures of nvjpg_drv.h, one namespace each: kSize and every field. An array field also gives its element size (kStride) and,')
out.append('// for two dimensions, the inner count (kInner): element [i][j] is at offset + (i * kInner + j) * kStride.')
out.append('namespace nvjpg_layout {')
for name, size, rows in structs:
    out.append('namespace %s {' % name)
    out.append('inline constexpr uint32_t kSize = %d;' % size)
    for field, offset, lo, width, base, count, dims in rows:
        if width:
            out.append('inline constexpr NvTegraVideoField %s{0x%03x, 0, %d, %d};' % (field, offset + lo // 8, lo % 8, width))
            continue
        element = SCALAR.get(base, sizes.get(base))
        out.append('inline constexpr NvTegraVideoField %s{0x%03x, %d, 0, 0};' % (field, offset, element * count))
        if dims:
            out.append('inline constexpr uint32_t %s_kStride = %d, %s_kCount = %d;' % (field, element, field, count))
        if len(dims) == 2:
            out.append('inline constexpr uint32_t %s_kInner = %d;' % (field, dims[1]))
    out.append('}  // namespace %s' % name)
out.append('}  // namespace nvjpg_layout')
out.append('')
out.append('}  // namespace hardware::nv_tegra')
out.append('')

with open(os.path.join(root, 'NvTegraJpegTables.hpp'), 'w', encoding='utf-8') as f:
    f.write('\n'.join(out))
print('NvTegraJpegTables.hpp: %d methods, %d error codes, %d structures' % (len(methods), len(errors), len(structs)))

#!/usr/bin/env python3
# Writes NvTegraNvencTables.hpp from the documents: the NVENC class C5B7 methods with their field values and its interrupt and error codes
# (docs/Hardware/Nvidia/Tegra.VideoEngines.md section 3, "NVENC class C5B7"), the interface magic values, the layout of every structure of
# nvenc_drv.h and its ERROR_CODES enumeration (docs/Hardware/Nvidia/Tegra.Nvenc.md). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/generate_nvenc_tables.py
# The header is generated so that the tables and the documents cannot drift: change a document and generate again; do not edit the header.
import os, re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
engines = open(os.path.join(repo, 'docs/Hardware/Nvidia/Tegra.VideoEngines.md'), encoding='utf-8').read()
nvenc = open(os.path.join(repo, 'docs/Hardware/Nvidia/Tegra.Nvenc.md'), encoding='utf-8').read()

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


def camel(name):
    return ''.join(part[:1].upper() + part[1:].lower() for part in name.split('_') if part)


# --- the class methods and their fields (Tegra.VideoEngines.md section 3)
start = engines.index('\n### NVENC class C5B7 (`clc5b7.h`)\n')
end = engines.index('\n## 4.', start)
cls = engines[start:end]
methods, fields = [], []
current = None
for line in cls[:cls.index('Interrupt and error codes')].splitlines():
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
assert len(methods) == 84, len(methods)
assert by_name['EXECUTE'] == 0x300 and by_name['SET_IN_DRV_PIC_SETUP'] == 0x710 and by_name['SET_IN_MV_HINTS_TASK_STATUS'] == 0x764, methods
assert by_name['SET_IN_REF_PIC15_CHROMA'] == 0x47c and by_name['SET_CONTROL_PARAMS'] == 0x700, methods

errors = []
for line in cls[cls.index('Interrupt and error codes'):].splitlines():
    m = re.match(r'\| ([A-Z0-9_]+) \| (0x[0-9a-f]+) \|$', line)
    if m:
        errors.append((m.group(1), int(m.group(2), 16)))
assert errors[0] == ('ERROR_NONE', 0) and errors[-1] == ('ENC_ERROR_H264_BAD_MAGIC', 0x30000004) and len(errors) == 22, errors

# --- the interface magic values (Tegra.Nvenc.md, before "## Structures")
magics = []
for line in nvenc[:nvenc.index('\n## Structures\n')].splitlines():
    m = re.match(r'\| ((?:NVENC|MSENC|older MSENC)[^|]*?) \| (0x[0-9A-Fa-f]{8}) \|$', line)
    if m:
        magics.append((m.group(1).strip(), int(m.group(2), 16)))
assert len(magics) == 14 and magics[0] == ('NVENC 8.2', 0xC9B70006) and magics[-1] == ('older MSENC', 0x90B70006), magics

# --- the structures and ERROR_CODES (Tegra.Nvenc.md "## Structures")
drv = nvenc[nvenc.index('\n## Structures\n'):]
SCALAR = {'unsigned int': 4, 'signed int': 4, 'int': 4, 'unsigned short': 2, 'short': 2, 'unsigned char': 1, 'signed char': 1, 'char': 1,
          'unsigned long long': 8, 'unsigned long long int': 8}
structs = []   # (name, size, [(field, offset, lo, width, base, count, dims)])
codes = []
for part in re.split(r'\n### ', drv)[1:]:
    head, _, body = part.partition('\n')
    head = head.strip()
    if head == 'enum ERROR_CODES':
        for line in body.splitlines():
            r = re.match(r'\| ([A-Z0-9_]+) \| (\d+) \|$', line)
            if r:
                codes.append((r.group(1), int(r.group(2))))
        continue
    m = re.fullmatch(r'(\w+) \(struct, (\d+) bytes\)', head)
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
        t = re.fullmatch(r'(.+?)(?: : \d+)?((?:\[\d+\])*)', ftype)
        base = t.group(1).strip()
        dims = [int(d) for d in re.findall(r'\[(\d+)\]', t.group(2))]
        count = 1
        for d in dims:
            count *= d
        rows.append((field, offset, lo, width, base, count, dims))
    structs.append((m.group(1), int(m.group(2)), rows))
assert codes[0] == ('E_NONE', 0) and ('E_MAGIC_NUMBER_MISMATCH', 2) in codes and codes[-1] == ('TOTAL_ERR_CODES', 29), codes
sizes = {name: size for name, size, _ in structs}
assert len(structs) == 103, len(structs)
assert sizes['nvenc_h264_drv_pic_setup_s'] == 512 and sizes['nvenc_h265_drv_pic_setup_s'] == 1024 and sizes['nvenc_pic_stat_s'] == 128, sizes
assert sizes['nvenc_h264_slice_control_s'] == 128 and sizes['nvenc_h264_me_control_s'] == 192 and sizes['nvenc_h264_md_control_s'] == 128, sizes
assert sizes['nvenc_h264_quant_control_s'] == 192 and sizes['nvenc_persistent_state_s'] == 256, sizes


def element_size(struct_name, rows, index):
    field, offset, lo, width, base, count, dims = rows[index]
    size = SCALAR.get(base, sizes.get(base))
    if size:
        return size
    # A structure the header names but does not define (nvenc_me_control_s in nvenc_av1_drv_pic_setup_s): it fills the room up to the next field.
    following = [r[1] for r in rows[index + 1:] if r[1] > offset]
    room = (following[0] if following else sizes[struct_name]) - offset
    assert room > 0 and room % count == 0, (struct_name, field)
    return room // count


for name, size, rows in structs:
    end = 0
    seen = set()
    for i, (field, offset, lo, width, base, count, dims) in enumerate(rows):
        assert field not in seen, (name, field, 'named twice')
        seen.add(field)
        if width:
            assert (offset * 8 + lo + width) <= 8 * size + 32, (name, field)
            continue
        element = element_size(name, rows, i)
        assert offset >= end or offset + element * count <= end, (name, field, 'overlaps the field before it')
        end = max(end, offset + element * count)
    assert end <= size, (name, end, size)

out = [LICENSE, '',
       '// The NVENC interface of docs/Hardware/Nvidia/Tegra.VideoEngines.md (section 3 "NVENC class C5B7") and docs/Hardware/Nvidia/Tegra.Nvenc.md',
       '// (the interface magic values, the structures of nvenc_drv.h and ERROR_CODES), generated by generate_nvenc_tables.py beside this file. Do',
       '// not edit: change the documents and generate again.',
       '#pragma once',
       '#include <stdint.h>',
       '#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideoTables.hpp"',
       '',
       'namespace hardware::nv_tegra {',
       '',
       '// NVENC class C5B7 methods: byte offsets (send offset >> 2 to METHOD_OFFSET).',
       'namespace nvenc_method {',
       'inline constexpr uint32_t kClass = 0xC5B7;']
for name, offset in methods:
    out.append('inline constexpr uint32_t k%s = 0x%04x;' % (camel(name), offset))
out.append('}  // namespace nvenc_method')
out.append('')
out.append('// The fields of the methods: shift and width, and their named values.')
out.append('namespace nvenc_field {')
for method, field, lo, width, named in fields:
    base = 'k' + camel(method) + camel(field)
    out.append('inline constexpr uint32_t %sShift = %d, %sWidth = %d;' % (base, lo, base, width))
    for k, v in named:
        out.append('inline constexpr uint32_t %s%s = %d;' % (base, camel(k), v))
out.append('}  // namespace nvenc_field')
out.append('')
out.append('// The interrupt and error codes of clc5b7.h.')
out.append('struct NvTegraNvencErrorName {')
out.append('  uint32_t value;')
out.append('  const char* name;')
out.append('};')
out.append('inline constexpr NvTegraNvencErrorName kNvencClassErrors[] = {')
for name, value in errors:
    out.append('    {0x%08x, "%s"},' % (value, name))
out.append('};')
out.append('inline constexpr uint32_t kNvencClassErrorCount = %d;' % len(errors))
out.append('')
out.append('// ERROR_CODES of nvenc_drv.h (the firmware\'s own error numbers).')
out.append('inline constexpr NvTegraNvencErrorName kNvencDriverErrors[] = {')
for name, value in codes:
    out.append('    {%d, "%s"},' % (value, name))
out.append('};')
out.append('inline constexpr uint32_t kNvencDriverErrorCount = %d;' % len(codes))
out.append('namespace nvenc_error {')
for name, value in codes:
    out.append('inline constexpr uint32_t k%s = %d;' % (camel(name), value))
out.append('}  // namespace nvenc_error')
out.append('')
out.append('// The picture set-up magic of each interface revision (NV_NVENC_DRV_MAGIC_VALUE), in the document\'s order (newest first).')
out.append('struct NvTegraNvencMagic {')
out.append('  uint32_t value;')
out.append('  const char* name;')
out.append('};')
out.append('inline constexpr NvTegraNvencMagic kNvencMagics[] = {')
for name, value in magics:
    out.append('    {0x%08X, "%s"},' % (value, name))
out.append('};')
out.append('inline constexpr uint32_t kNvencMagicCount = %d;' % len(magics))
out.append('')
out.append('// The structures of nvenc_drv.h, one namespace each: kSize and every field. An array field also gives its element size (kStride) and')
out.append('// count; for two dimensions, the inner count (kInner): element [i][j] is at offset + (i * kInner + j) * kStride. A bit field with a')
out.append('// signed type is written as its two\'s complement low bits.')
out.append('namespace nvenc_layout {')
for name, size, rows in structs:
    out.append('namespace %s {' % name)
    out.append('inline constexpr uint32_t kSize = %d;' % size)
    for i, (field, offset, lo, width, base, count, dims) in enumerate(rows):
        if width:
            out.append('inline constexpr NvTegraVideoField %s{0x%03x, 0, %d, %d};' % (field, offset + lo // 8, lo % 8, width))
            continue
        element = element_size(name, rows, i)
        out.append('inline constexpr NvTegraVideoField %s{0x%03x, %d, 0, 0};' % (field, offset, element * count))
        if dims:
            out.append('inline constexpr uint32_t %s_kStride = %d, %s_kCount = %d;' % (field, element, field, count))
        if len(dims) == 2:
            out.append('inline constexpr uint32_t %s_kInner = %d;' % (field, dims[1]))
    out.append('}  // namespace %s' % name)
out.append('}  // namespace nvenc_layout')
out.append('')
out.append('}  // namespace hardware::nv_tegra')
out.append('')

with open(os.path.join(root, 'NvTegraNvencTables.hpp'), 'w', encoding='utf-8') as f:
    f.write('\n'.join(out))
print('NvTegraNvencTables.hpp: %d methods, %d class codes, %d driver codes, %d magic values, %d structures' %
      (len(methods), len(errors), len(codes), len(magics), len(structs)))

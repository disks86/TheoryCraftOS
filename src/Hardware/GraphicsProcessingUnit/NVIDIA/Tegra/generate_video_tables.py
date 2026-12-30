#!/usr/bin/env python3
# Writes NvTegraVideoTables.hpp from docs/Hardware/Nvidia/Tegra.VideoEngines.md: the NVDEC class C5B0 methods with their field values, its error codes,
# and the layout of every structure of nvdec_drv.h (section 5). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/generate_video_tables.py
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
    """SET_PICTURE_LUMA_OFFSET0 -> kSetPictureLumaOffset0"""
    return 'k' + ''.join(part.capitalize() for part in name.split('_') if part)


# --- the NVDEC class methods (section 3, "NVDEC class C5B0")
nvdec = between('### NVDEC class C5B0 (`clc5b0.h`)', '### VIC class CEB6')
methods = []      # (name, offset)
fields = []       # (method, field, lo, width, values)
current = None
for line in nvdec.splitlines():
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
    vals = []
    for item in values.split(','):
        item = item.strip()
        if item:
            k, _, v = item.partition(' = ')
            vals.append((k.strip(), int(v, 0)))
    fields.append((current, field, lo, hi - lo + 1, vals))
assert len(methods) == 75, len(methods)
assert dict(methods)['EXECUTE'] == 0x300 and dict(methods)['SET_PICTURE_CHROMA_OFFSET16'] == 0x4b4, methods

errors = []
table = nvdec[nvdec.index('Interrupt and error codes'):]
for line in table.splitlines():
    m = re.match(r'\| ([A-Z0-9_]+) \| (0x[0-9a-f]+) \|$', line)
    if m:
        errors.append((m.group(1), int(m.group(2), 16)))
assert errors[0] == ('ERROR_NONE', 0) and len(errors) > 100, errors[:3]

# --- the structures of nvdec_drv.h (section 5)
drv = between('## 5. NVDEC structures', '## 6. NVJPG structures')
SCALAR = {'unsigned int': 4, 'int': 4, 'unsigned short': 2, 'short': 2, 'unsigned char': 1, 'char': 1, 'signed char': 1}
structs = []   # (name, size, [(field, offset, lo, width, type, count)])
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
        base, dims = t.group(1).strip(), t.group(2)
        count = 1
        for d in re.findall(r'\[(\d+)\]', dims):
            count *= int(d)
        rows.append((field, offset, lo, width, base, count))
    structs.append((m.group(1), int(m.group(2)), rows))
sizes = {name: size for name, size, _ in structs}
names = [name for name, _, _ in structs]
assert len(names) == len(set(names)), 'a structure twice'
for must in ('nvdec_mpeg2_pic_s', 'nvdec_status_s', 'nvdec_display_param_s', 'nvdec_h264_pic_s', 'nvdec_pass2_otf_s'):
    assert must in sizes, must
assert sizes['nvdec_mpeg2_pic_s'] == 344 and sizes['nvdec_status_s'] == 56 and sizes['nvdec_display_param_s'] == 28


def element_bytes(base):
    if base in SCALAR:
        return SCALAR[base]
    if base in sizes:
        return sizes[base]
    if base.endswith('_e'):
        return 4      # an enumeration (int-sized with GCC)
    return 0          # a union: its extent is the gap to the next field


out = [LICENSE, '',
       '// The NVDEC interface of docs/Hardware/Nvidia/Tegra.VideoEngines.md (sections 3 and 5), generated by generate_video_tables.py beside this file.',
       '// Do not edit: change the document and generate again.',
       '#pragma once',
       '#include <stdint.h>',
       '',
       'namespace hardware::nv_tegra {',
       '',
       '// One field of an engine structure: `bytes` bytes at `offset`, or (`width` != 0) `width` bits from bit `shift` of byte `offset` upwards (bit',
       '// fields fill from bit 0 of the declared type, little-endian: Tegra.VideoEngines.md 2.1). `bytes` of an array counts all its elements.',
       'struct NvTegraVideoField {',
       '  uint32_t offset;',
       '  uint32_t bytes;',
       '  uint8_t shift;',
       '  uint8_t width;',
       '};',
       '',
       '// NVDEC class C5B0 methods: byte offsets (send offset >> 2 to METHOD_OFFSET).',
       'namespace nvdec_method {',
       'inline constexpr uint32_t kClass = 0xC5B0;']
for name, offset in methods:
    out.append('inline constexpr uint32_t %s = 0x%04x;' % (ident(name), offset))
out.append('}  // namespace nvdec_method')
out.append('')
out.append('// The fields of the methods: shift and width, and their named values.')
out.append('namespace nvdec_field {')
seen = set()
for method, field, lo, width, vals in fields:
    base = ident(method) + ''.join(p.capitalize() for p in field.split('_'))
    if base in seen:
        continue
    seen.add(base)
    out.append('inline constexpr uint32_t %sShift = %d, %sWidth = %d;' % (base, lo, base, width))
    for k, v in vals:
        out.append('inline constexpr uint32_t %s%s = %d;' % (base, ''.join(p.capitalize() for p in k.split('_')), v))
out.append('}  // namespace nvdec_field')
out.append('')
out.append('// The interrupt and error codes of clc5b0.h (what nvdec_status_s.error_status and the engine report).')
out.append('struct NvTegraNvdecErrorName {')
out.append('  uint32_t value;')
out.append('  const char* name;')
out.append('};')
out.append('inline constexpr NvTegraNvdecErrorName kNvdecErrors[] = {')
for name, value in errors:
    out.append('    {0x%08x, "%s"},' % (value, name))
out.append('};')
out.append('inline constexpr uint32_t kNvdecErrorCount = %d;' % len(errors))
out.append('')
out.append('// The structures of nvdec_drv.h, one namespace each: kSize and every field.')
out.append('namespace nvdec_layout {')
for name, size, rows in structs:
    out.append('namespace %s {' % name)
    out.append('inline constexpr uint32_t kSize = %d;' % size)
    used = {}
    for i, (field, offset, lo, width, base, count) in enumerate(rows):
        fid = re.sub(r'\W', '', field.replace('(', '').replace(')', ''))
        if fid in ('union', 'int', 'char', 'short'):
            fid += '_'
        used[fid] = used.get(fid, 0) + 1
        if used[fid] > 1:
            fid += '_%d' % used[fid]
        if width:
            byte = offset + lo // 8
            out.append('inline constexpr NvTegraVideoField %s{0x%03x, 0, %d, %d};' % (fid, byte, lo % 8, width))
            continue
        nbytes = element_bytes(base) * count
        if nbytes == 0:
            following = [r[1] for r in rows[i + 1:] if r[1] > offset]
            nbytes = (following[0] if following else size) - offset
        assert offset + nbytes <= size, (name, field)
        out.append('inline constexpr NvTegraVideoField %s{0x%03x, %d, 0, 0};' % (fid, offset, nbytes))
    out.append('}  // namespace %s' % name)
out.append('}  // namespace nvdec_layout')
out.append('')
out.append('}  // namespace hardware::nv_tegra')
out.append('')

with open(os.path.join(root, 'NvTegraVideoTables.hpp'), 'w', encoding='utf-8') as f:
    f.write('\n'.join(out))
print('NvTegraVideoTables.hpp: %d methods, %d error codes, %d structures' % (len(methods), len(errors), len(structs)))

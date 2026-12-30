#!/usr/bin/env python3
# Writes PvrRogueVolcanicFwif.hpp from docs/Hardware/Imagination/PowerVrRogue.VolcanicFirmwareInterface.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/generate_volcanic_fwif.py
# Every "### struct NAME" section becomes, in namespace vfwif, a struct of constants for each layout the section lists: the DDK default build
# (<Name>), the one-firmware-thread layout ("Cores with one firmware thread": <Name>OneThread) and the open-source-firmware build
# ("Open-source-firmware build (...)": <Name>OpenSource). Each has kSize, kAlign and per member row a Member {offset, bytes}, named by the DDK
# member path with '.' spelled '_' and the array dimension dropped (kept in the comment); a `var` row (trailing variable-length array) has
# bytes 0. Every "### enum NAME" table and every numeric-constant table becomes `inline constexpr` values under the DDK's own names. The
# generator checks that members lie inside their structure and that names are unique. A name that would start with a digit (RGXFWIF_3D_...) gets
# the prefix Rgx; a numeric constant takes the document's hex column. Do not edit the output.
import os, re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
source = os.path.join(repo, 'docs/Hardware/Imagination/PowerVrRogue.VolcanicFirmwareInterface.md')
md = open(source).read().splitlines()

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

def pascal(name):
    for prefix in ('RGXFWIF_', 'RGXFW_', 'RGX_'):
        if name.startswith(prefix):
            name = name[len(prefix):]
            break
    out = ''.join(p[:1].upper() + p[1:].lower() for p in name.split('_') if p)
    return 'Rgx' + out if out[:1].isdigit() else out   # RGXFWIF_3D_... (an identifier cannot start with a digit)

def member_ident(path):
    ident = re.sub(r'\[\d*\]', '', path).replace('.', '_')
    assert re.match(r'^[A-Za-z_][A-Za-z0-9_]*$', ident), path
    return ident

struct_re = re.compile(r'^### struct ([A-Za-z0-9_]+)$')
enum_re = re.compile(r'^### enum ([A-Za-z0-9_]+)$')
consts_re = re.compile(r'^### `(include/[^`]+)`$')
size_re = re.compile(r'^Size (\d+) bytes \(0x[0-9A-F]+\), alignment (\d+)\.$')
one_re = re.compile(r'^Cores with one firmware thread \([^)]*\): size (\d+) bytes \(0x[0-9A-F]+\), alignment (\d+)\.$')
os_re = re.compile(r'^Open-source-firmware build \(`SUPPORT_OPEN_SOURCE_DRIVER_FIRMWARE`\): size (\d+) bytes \(0x[0-9A-F]+\), alignment (\d+)\.$')
row_re = re.compile(r'^\| (0x[0-9A-F]+) \| (\d+|var) \| `([^`]+)` \| ([^|]+) \|$')
enum_row_re = re.compile(r'^\| (-?\d+) \| ([A-Za-z0-9_]+) \|$')
const_row_re = re.compile(r'^\| ([A-Za-z0-9_]+) \| (-?\d+) \| (0x[0-9A-F]+|-0x[0-9A-F]+) \|$')

layouts = []    # [struct name, suffix, size, align, members]
enums = []      # [name, [(value, ident)]]
constants = []  # [(header, ident, value)]
section = None  # ('struct', name) / ('enum', [..]) / ('consts', header)
current = None
for line in md:
    m = struct_re.match(line)
    if m:
        section = ('struct', m.group(1))
        current = None
        continue
    m = enum_re.match(line)
    if m:
        section = ('enum', [m.group(1), []])
        enums.append(section[1])
        current = None
        continue
    m = consts_re.match(line)
    if m:
        section = ('consts', m.group(1))
        current = None
        continue
    if line.startswith('## '):
        section = None
        current = None
        continue
    if section is None:
        continue
    if section[0] == 'struct':
        for regex, suffix in ((size_re, ''), (one_re, 'OneThread'), (os_re, 'OpenSource')):
            s = regex.match(line)
            if s:
                current = [section[1], suffix, int(s.group(1)), int(s.group(2)), []]
                layouts.append(current)
                break
        else:
            r = row_re.match(line)
            if r and current is not None:
                offset = int(r.group(1), 16)
                size = 0 if r.group(2) == 'var' else int(r.group(2))
                assert offset + size <= current[2], (current[0], r.group(4))
                current[4].append((member_ident(r.group(4).strip()), offset, size, r.group(3).strip(), r.group(4).strip()))
    elif section[0] == 'enum':
        r = enum_row_re.match(line)
        if r:
            section[1][1].append((int(r.group(1)), r.group(2)))
    elif section[0] == 'consts':
        r = const_row_re.match(line)
        if r:
            # The hex column is the value the C compiler sees (the decimal one is that of a signed expression, wrong for wide masks).
            assert not r.group(3).startswith('-'), r.group(1)
            constants.append((section[1], r.group(1), int(r.group(3), 16)))

structs = sorted(set(l[0] for l in layouts))
assert len(structs) == 113, len(structs)
assert len(enums) == 25, len(enums)
for name, suffix, size, align, members in layouts:
    assert align in (1, 2, 4, 8, 16, 32, 64) and size % align == 0, name
    assert members, name
    idents = [m[0] for m in members]
    assert len(idents) == len(set(idents)), (name, suffix)
names = [pascal(l[0]) + l[1] for l in layouts]
assert len(names) == len(set(names)), 'two structures with one C++ name'

values = {}
for name, rows in enums:
    assert rows, name
    for value, ident in rows:
        assert values.get(ident, value) == value, ident
        values[ident] = value
const_out = []
for header, ident, value in constants:
    if ident in values:
        assert values[ident] & 0xFFFFFFFF == value & 0xFFFFFFFF, ident
        continue
    values[ident] = value
    const_out.append((header, ident, value))

out = [LICENSE, '',
       '// The structure layouts of the PowerVR Volcanic firmware interface (the Imagination DDK\'s rgx_fwif_*.h on a 64-bit little-endian host): every',
       '// structure, enumeration and numeric constant of docs/Hardware/Imagination/PowerVrRogue.VolcanicFirmwareInterface.md. Generated by',
       '// generate_volcanic_fwif.py beside this file from that document; change the document and generate again, do not edit this file.',
       '//',
       '// vfwif::<Name>::kSize, kAlign      the DDK default build (<Name> is the DDK name without RGXFWIF_ / RGX_, in Pascal case)',
       '// vfwif::<Name>OneThread           the layout on cores with one firmware thread (every RISC-V core), where it differs',
       '// vfwif::<Name>OpenSource          the layout of the open-source-firmware build, where it differs',
       '// vfwif::<Name>::<member>          {offset, bytes} by the DDK member path (\'.\' as \'_\', the array dimension dropped); bytes 0 for a',
       '//                                  trailing variable-length array',
       '// vfwif::<DDK_NAME>                an enumerator or a numeric constant',
       '#pragma once', '#include <stdint.h>', '#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwif.hpp"', '',
       'namespace hardware::pvr_rogue::vfwif {', '',
       'using Member = fwif::Member;', '']
for (name, suffix, size, align, members), cname in zip(layouts, names):
    out.append('// struct %s%s' % (name, {'': '', 'OneThread': ' (one firmware thread)', 'OpenSource': ' (open-source firmware build)'}[suffix]))
    out.append('struct %s {' % cname)
    out.append('  static constexpr uint32_t kSize = %d;' % size)
    out.append('  static constexpr uint32_t kAlign = %d;' % align)
    for ident, offset, msize, ctype, path in members:
        out.append('  static constexpr Member %s{0x%X, %d};   // %s %s' % (ident, offset, msize, ctype, path))
    out.append('};')
out.append('')
for name, rows in enums:
    out.append('// enum %s' % name)
    for value, ident in rows:
        out.append('inline constexpr uint32_t %s = %du;' % (ident, value & 0xFFFFFFFF))
out.append('')
last = None
for header, ident, value in const_out:
    if header != last:
        out.append('// %s' % header)
        last = header
    out.append('inline constexpr uint64_t %s = 0x%Xull;' % (ident, value))
out += ['', 'inline constexpr uint32_t kStructureCount = %d;   // structures of the document' % len(structs),
        'inline constexpr uint32_t kLayoutCount = %d;      // layouts (structures and their variants)' % len(layouts),
        '', '}  // namespace hardware::pvr_rogue::vfwif', '']
open(os.path.join(here, 'PvrRogueVolcanicFwif.hpp'), 'w').write('\n'.join(out))
print('PvrRogueVolcanicFwif.hpp: %d structures in %d layouts, %d members, %d enumerators, %d constants' %
      (len(structs), len(layouts), sum(len(l[4]) for l in layouts), sum(len(e[1]) for e in enums), len(const_out)))

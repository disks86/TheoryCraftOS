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
# Writes the generated tables of the R600/R700 unit from the companions of docs/Hardware/AMD/R600R700.md, so that the code and the
# document cannot drift. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/R600R700/generate_tables.py
#
#   AmdR600Registers.hpp  every register and constant of R600R700.Registers.md, one namespace per section of that file
#   AmdR600Golden.inc     the golden-register and clock-gating tables of R600R700.GoldenRegisters.md
#   AmdR600PciIds.inc     the device ids, families, Linux flags and product names of R600R700.PciIds.md
#   AmdR600SafeRegisters.inc  the checker's register bitmap (R600R700.SafeRegisters.md) and the format element sizes
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'AMD')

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
    # A part that starts with a digit keeps its underscore, so that TIMING_2 and TIMING2 stay apart (Timing_2, Timing2).
    out = ''
    for part in name.split('_'):
        if not part:
            continue
        out += ('_' if part[0].isdigit() and out else '') + part[:1].upper() + part[1:].lower()
    return out


def read(name):
    with open(os.path.join(DOCS, name)) as handle:
        return handle.read().splitlines()


# --- Registers ---------------------------------------------------------------------------------------------------------------------
SECTIONS = {
    1: ('r6', 'R6xx core, PM4 packets, DMA, UVD, HDMI audio (r600d.h); used by every chip, R7xx overrides in r7'),
    2: ('r7', 'R7xx: the whole of rv770d.h (overrides and additions; the R7xx value wins where both name a register)'),
    3: ('legacy', 'legacy-named bus, memory-controller, audio and HDMI registers (r600_reg.h)'),
    4: ('rv6xx_pm', 'RV6xx power management (rv6xxd.h)'),
    5: ('rv730_pm', 'RV730/RV710 power management (rv730d.h)'),
    6: ('rv740_pm', 'RV740 power management (rv740d.h)'),
    7: ('rs780_pm', 'RS780/RS880 power management (rs780d.h)'),
    8: ('avivo', 'AVIVO helper registers used by the R600 code (avivod.h)'),
}
ROW = re.compile(r'^\| (0x[0-9A-Fa-f]+) \| `(\w+)` \| (.*) \|$')
EXPR_ROW = re.compile(r'^\| `\((0x[0-9A-Fa-f]+) - (0x[0-9A-Fa-f]+)\)` \| `(\w+)` \|  \|$')


def parse_fields(text):
    """(kind, name, a, b) tuples: ('range', name, lo, width), ('from', name, shift, None), ('const', name, value, None)."""
    out = []
    for token in [t.strip() for t in text.split('; ') if t.strip()]:
        m = re.match(r'^(\w+) \[(\d+):(\d+)\](?: \((.*)\))?$', token)
        if m:
            hi, lo = int(m.group(2)), int(m.group(3))
            out.append(('range', m.group(1), lo, hi - lo + 1))
            if m.group(4):
                for item in m.group(4).split(', '):
                    em = re.match(r'^(\w+)=(\d+|0x[0-9A-Fa-f]+)$', item.strip())
                    assert em, token
                    out.append(('const', em.group(1), int(em.group(2), 0), None))
            continue
        m = re.match(r'^(\w+) \[(\d+)\]$', token)
        if m:
            out.append(('range', m.group(1), int(m.group(2)), 1))
            continue
        m = re.match(r'^(\w+)\(\w+\) \[from (\d+)\]$', token)
        if m:
            out.append(('from', m.group(1), int(m.group(2)), None))
            continue
        m = re.match(r'^(\w+) = (0x[0-9A-Fa-f]+|\d+)$', token)
        if m:
            out.append(('const', m.group(1), int(m.group(2), 0), None))
            continue
        m = re.match(r'^(\w+) = (0x[0-9A-Fa-f]+|\d+) at bit (\d+)$', token)
        if m:
            out.append(('const', m.group(1), int(m.group(2), 0) << int(m.group(3)), None))
            continue
        # The two C expressions of the table (PACKET2(v), G__SQ_VTX_CONSTANT_TYPE(x)) are written by hand where they are used.
        assert '(' in token and '=' in token, token
    return out


def registers():
    lines = read('R600R700.Registers.md')
    section = 0
    rows = {key: [] for key in SECTIONS}
    for line in lines:
        m = re.match(r'^## (\d+)\. ', line)
        if m:
            section = int(m.group(1))
            continue
        if section not in SECTIONS:
            continue
        m = ROW.match(line)
        if m:
            rows[section].append((int(m.group(1), 16), m.group(2), parse_fields(m.group(3))))
            continue
        m = EXPR_ROW.match(line)
        if m:
            rows[section].append((int(m.group(1), 16) - int(m.group(2), 16), m.group(3), []))
    out = [LICENSE, '',
           '// Every register and constant of docs/Hardware/AMD/R600R700.Registers.md, one namespace per section of that file. Generated by',
           '// generate_tables.py beside this file: change the document and generate again; do not edit this file.',
           '//',
           '// k<Name> is the row (a register offset in BAR 2, or a constant of the header); k<Name>_<Field> a driver::RegisterField for a',
           '// field `NAME [hi:lo]` or `NAME [n]`; k<Name>_<Field> = value for a constant `NAME = v` (shifted for `= v at bit n`). A field',
           '// written `NAME(x) [from n]` has no width in the table: its width is taken from a `NAME_MASK [hi:lo]` field of the same row',
           '// when there is one, else it runs up to the next field of the row above it (or bit 31), which is enough for place() and take().',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/Driver/RegisterSpace.hpp"',
           '',
           'namespace hardware::amd_r600 {',
           'using Field = driver::RegisterField;',
           '']
    counts = []
    for key in sorted(SECTIONS):
        namespace, title = SECTIONS[key]
        out.append('// --- Section %d: %s' % (key, title))
        out.append('namespace %s {' % namespace)
        seen = {}
        emitted = 0
        for offset, name, fields in rows[key]:
            pname = pascal(name)
            if pname in seen:
                # A header that defines the same name twice: the document repeats the row. Keep the first; the value must agree.
                assert seen[pname] == offset, (namespace, name, seen[pname], offset)
                continue
            seen[pname] = offset
            out.append('inline constexpr uint32_t k%s = 0x%X;' % (pname, offset))
            emitted += 1
            masks = {f[1]: (f[2], f[3]) for f in fields if f[0] == 'range'}
            lows = sorted(set(f[2] for f in fields if f[0] in ('range', 'from')))
            field_names = set()
            for kind, fname, a, b in fields:
                fpn = pascal(fname)
                if fpn in field_names:
                    continue
                field_names.add(fpn)
                if kind == 'range':
                    out.append('inline constexpr Field k%s_%s{%d, %d};' % (pname, fpn, a, b))
                elif kind == 'from':
                    if fname + '_MASK' in masks and masks[fname + '_MASK'][0] == a:
                        width = masks[fname + '_MASK'][1]
                    else:
                        above = [low for low in lows if low > a]
                        width = (above[0] if above else 32) - a
                    out.append('inline constexpr Field k%s_%s{%d, %d};' % (pname, fpn, a, width))
                else:
                    out.append('inline constexpr uint32_t k%s_%s = 0x%X;' % (pname, fpn, a & 0xFFFFFFFF))
        out.append('}  // namespace %s' % namespace)
        out.append('')
        counts.append((namespace, emitted))
    out.append('// Rows per namespace, as generated (a change of the document shows up here first).')
    for namespace, count in counts:
        out.append('inline constexpr uint32_t kGenerated_%s = %d;' % (pascal(namespace), count))
    out += ['', '}  // namespace hardware::amd_r600', '']
    with open(os.path.join(HERE, 'AmdR600Registers.hpp'), 'w') as handle:
        handle.write('\n'.join(out))
    return counts


# --- Golden registers --------------------------------------------------------------------------------------------------------------
def golden():
    lines = read('R600R700.GoldenRegisters.md')
    tables = []
    current = None
    for line in lines:
        m = re.match(r'^## `(\w+)` \((\d+) entries\)$', line)
        if m:
            current = [m.group(1), int(m.group(2)), []]
            tables.append(current)
            continue
        m = re.match(r'^\| (0x[0-9a-fA-F]{8}) \| (.*) \|$', line)
        if m and current is not None:
            mask = int(m.group(1), 16)
            for item in m.group(2).split():
                om = re.match(r'^(0x[0-9a-fA-F]+)=(0x[0-9a-fA-F]+)$', item)
                assert om, item
                current[2].append((int(om.group(1), 16), mask, int(om.group(2), 16)))
    out = [LICENSE, '',
           '// The golden-register and clock-gating tables of docs/Hardware/AMD/R600R700.GoldenRegisters.md as (offset, AND mask, OR value)',
           '// triples, in table order. Generated by generate_tables.py: do not edit. Included once, by AmdR600Golden.cpp.',
           '']
    for name, count, entries in tables:
        assert len(entries) == count, (name, len(entries), count)
        out.append('// %s: %d entries' % (name, count))
        out.append('inline constexpr AmdR600GoldenEntry k%s[] = {' % pascal(name))
        for offset, mask, value in entries:
            out.append('    {0x%05X, 0x%08X, 0x%08X},' % (offset, mask, value))
        out.append('};')
        out.append('static_assert(sizeof(k%s) / sizeof(k%s[0]) == %d);' % (pascal(name), pascal(name), count))
        out.append('')
    with open(os.path.join(HERE, 'AmdR600Golden.inc'), 'w') as handle:
        handle.write('\n'.join(out))
    return [(t[0], t[1]) for t in tables]


# --- PCI ids -----------------------------------------------------------------------------------------------------------------------
FAMILIES = ['R600', 'RV610', 'RV630', 'RV670', 'RV620', 'RV635', 'RS780', 'RS880', 'RV770', 'RV730', 'RV710', 'RV740']


def pci_ids():
    lines = read('R600R700.PciIds.md')
    family = None
    rows = []
    totals = {}
    in_totals = False
    for line in lines:
        m = re.match(r'^## (\w+)$', line)
        if m:
            family = m.group(1)
            in_totals = family == 'Totals'
            continue
        if in_totals:
            m = re.match(r'^\| (\w+) \| (\d+) \|$', line)
            if m:
                totals[m.group(1)] = int(m.group(2))
            continue
        m = re.match(r'^\| 0x([0-9A-F]{4}) \| ([^|]*) \| ([^|]*) \| ([^|]*) \|$', line)
        if m and family in FAMILIES:
            flags = m.group(2).split()
            rows.append((int(m.group(1), 16), family, 'M' in flags, 'IGP' in flags, m.group(4).strip()))
    for f in FAMILIES:
        assert sum(1 for r in rows if r[1] == f) == totals[f], f
    assert len(rows) == totals['all']
    rows.sort()
    out = [LICENSE, '',
           '// The device ids of docs/Hardware/AMD/R600R700.PciIds.md in ascending order: family (amd_radeon::Family), the Linux',
           '// mobility and IGP flags, and the product name. Generated by generate_tables.py: do not edit. Included by AmdR600Chip.cpp and AmdR600Registration.cpp.',
           '']
    out.append('inline constexpr AmdR600DeviceRow kDeviceRows[] = {')
    for device, fam, mobility, igp, name in rows:
        out.append('    {0x%04X, amd_radeon::Family::%s, %s, %s, "%s"},' % (device, fam, 'true' if mobility else 'false',
                                                                    'true' if igp else 'false', name.replace('"', '\\"')))
    out.append('};')
    out.append('inline constexpr uint32_t kDeviceRowCount = %d;' % len(rows))
    out.append('static_assert(sizeof(kDeviceRows) / sizeof(kDeviceRows[0]) == kDeviceRowCount);')
    out.append('')
    with open(os.path.join(HERE, 'AmdR600PciIds.inc'), 'w') as handle:
        handle.write('\n'.join(out))
    return len(rows)


# --- Command-stream checker tables ------------------------------------------------------------------------------------------------
SAFE_ROW = re.compile(r'^\| `0x([0-9A-Fa-f]+)` \| `(\w+)` \| ([a-z ]+) \|$')


def enum_list(lines, register, field):
    # The value list `FIELD [h:l] (NAME=v, ...)` of a register row of the StateRegisters companion.
    for line in lines:
        m = re.match(r'^\| 0x[0-9A-Fa-f]+ \| `%s` \| (.*) \|$' % register, line)
        if not m:
            continue
        m = re.search(r'\b%s \[\d+:\d+\] \(([^)]*)\)' % field, m.group(1))
        assert m, (register, field)
        out = []
        for item in m.group(1).split(','):
            name, value = item.strip().split('=')
            out.append((name, int(value, 0)))
        return out
    raise AssertionError(register)


def element_bytes(code_name):
    # The bytes of one element of a format code named by its fields (8_8_8_8, X24_8_32_FLOAT, 32_32_32_FLOAT; 11.14 "Format codes"):
    # the sum of the field widths. 0 for a size no surface of these chips uses (1-bit, 24-bit and 48-bit elements).
    bits = sum(int(n) for n in re.findall(r'\d+', code_name.replace('_FLOAT', '')))
    return {8: 1, 16: 2, 32: 4, 64: 8, 96: 12, 128: 16}.get(bits, 0)


def safe_registers():
    lines = read('R600R700.SafeRegisters.md')
    section = 0
    checked, safe = [], []
    for line in lines:
        if line.startswith('## 1.'):
            section = 1
        elif line.startswith('## 2.'):
            section = 2
        m = SAFE_ROW.match(line)
        if m and section:
            (checked if section == 1 else safe).append((int(m.group(1), 16), m.group(2), m.group(3)))
    offsets = [o for o, _, _ in safe]
    assert len(safe) == 755 and len(set(offsets)) == 755, len(safe)
    words = (max(offsets) >> 7) + 1
    assert words == 1952, words
    bitmap = [0xFFFFFFFF] * words
    for offset in offsets:
        bitmap[offset >> 7] ^= 1 << ((offset >> 2) & 31)
    assert not set(o for o, _, _ in checked) & set(offsets)

    state = read('R600R700.StateRegisters.md')
    colour = enum_list(state, 'CB_COLOR0_INFO', 'FORMAT')
    depth = enum_list(state, 'DB_DEPTH_INFO', 'FORMAT')
    data = enum_list(state, 'SQ_TEX_RESOURCE_WORD1_0', 'DATA_FORMAT')
    # 11.14: the data-format codes only the texture and fetch units accept, named in the main document's text.
    main = '\n'.join(read('R600R700.md'))
    start = main.index('**Format codes.**')
    text = main[start:main.index('**Component order', start)]
    extra = [(n, int(v, 16)) for v, n in re.findall(r'(0x[0-9A-F]{2})\s+`(\w+)`', text)]
    assert '0x31 to 0x35 `BC1` to `BC5`' in text
    extra += [('BC%d' % (i + 1), 0x31 + i) for i in range(5)]
    known = {v for _, v in data}
    data = [(('COLOR_' + n), v) for n, v in extra if v not in known] + data

    def texel(name):
        # (block width, block height, bytes) of a data format (9.4 "Element sizes"); (0, 0, 0) for one these checks refuse.
        n = name.replace('COLOR_', '')
        if n in ('BC1', 'BC4'):
            return (4, 4, 8)
        if n in ('BC2', 'BC3', 'BC5'):
            return (4, 4, 16)
        if n in ('GB_GR', 'BG_RG'):
            return (2, 1, 4)
        if n in ('INVALID', '1', '1_REVERSED'):
            return (0, 0, 0)
        if n.startswith('32_AS_'):
            return (1, 1, 4)
        if n == '5_9_9_9_SHAREDEXP':
            return (1, 1, 4)
        b = element_bytes(n)
        return (1, 1, b) if b else (0, 0, 0)

    def table(name, rows, size, comment):
        top = max(v for _, v in rows) + 1
        values = [0] * top
        for n, v in rows:
            values[v] = size(n)
        out = ['// %s' % comment, 'inline constexpr uint8_t %s[%d] = {' % (name, top)]
        for i in range(0, top, 16):
            out.append('    ' + ', '.join(str(x) for x in values[i:i + 16]) + ',')
        out.append('};')
        return out

    out = [LICENSE, '',
           '// The command-stream checker tables of docs/Hardware/AMD/R600R700.SafeRegisters.md (the register bitmap and the registers',
           '// checked one by one) and the element sizes of the format lists of R600R700.StateRegisters.md and R600R700.md section 11.14.',
           '// Generated by generate_tables.py: do not edit. Included once, by AmdR600Cs.cpp.',
           '',
           '// One bit per register (word = offset >> 7, bit = (offset >> 2) & 31): 0 safe, 1 checked or refused.',
           'inline constexpr uint32_t kSafeRegisterWords = %d;' % words,
           'inline constexpr uint32_t kSafeRegisterCount = %d;' % len(safe),
           'inline constexpr uint32_t kSafeBitmap[kSafeRegisterWords] = {']
    for i in range(0, words, 8):
        out.append('    ' + ', '.join('0x%08X' % w for w in bitmap[i:i + 8]) + ',')
    out.append('};')
    out.append('')
    out.append('// Section 1 of the companion: the registers the checker handles one by one.')
    out.append('namespace checked {')
    for offset, name, space in checked:
        out.append('inline constexpr uint32_t k%s = 0x%05X;   // %s' % (pascal(name), offset, space))
    out.append('}  // namespace checked')
    out.append('inline constexpr uint32_t kCheckedRegisterCount = %d;' % len(checked))
    out.append('inline constexpr uint32_t kCheckedRegisters[kCheckedRegisterCount] = {')
    for i in range(0, len(checked), 8):
        out.append('    ' + ', '.join('0x%05X' % o for o, _, _ in checked[i:i + 8]) + ',')
    out.append('};')
    out.append('')
    out += table('kColourFormatBytes', colour, element_bytes, 'Bytes per element of CB_COLORn_INFO.FORMAT (0: no colour buffer of that format).')
    out.append('')
    out += table('kDepthFormatBytes', depth, lambda n: element_bytes(n.replace('DEPTH_', '')),
                 'Bytes per element of DB_DEPTH_INFO.FORMAT (0: DEPTH_INVALID).')
    out.append('')
    for i, part in enumerate(('Width', 'Height', 'Bytes')):
        out += table('kDataFormatBlock%s' % part, data, lambda n, i=i: texel(n)[i],
                     'Block %s of a texture DATA_FORMAT code (0: a code these checks refuse).' % part.lower())
        out.append('')
    with open(os.path.join(HERE, 'AmdR600SafeRegisters.inc'), 'w') as handle:
        handle.write('\n'.join(out))
    return len(safe), len(checked)


if __name__ == '__main__':
    print('registers:', registers())
    print('golden:', golden())
    print('pci ids:', pci_ids())
    print('safe registers, checked registers:', safe_registers())

#!/usr/bin/env python3
# Writes AdrenoA2xxRegisters.hpp from docs/Hardware/Qualcomm/AdrenoA2xx.Registers.md and AdrenoA2xxPerfCounters.hpp from
# docs/Hardware/Qualcomm/AdrenoA2xx.PerfCounters.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/generate_registers.py
# The generated headers are checked in; change the documents and generate again, never edit the headers by hand.
import os
import re

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs', 'Hardware', 'Qualcomm')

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
    """CP_RB_CNTL -> CpRbCntl; FMT_8_8_8_8 -> Fmt8_8_8_8 (digit groups keep an underscore between them)."""
    out = ''
    prev_digit = False
    for part in re.split(r'[_.]', name):
        if not part:
            continue
        digit = part[0].isdigit()
        if digit and prev_digit:
            out += '_'
        out += part[0].upper() + part[1:].lower()
        prev_digit = part[-1].isdigit()
    if out and out[0].isdigit():
        out = 'Tex' + out
    return out


FIELD = re.compile(r'`\[(\d+)(?::(\d+))?\]` (\w+)')

# ---------------------------------------------------------------------------------------------------------------- registers
md = open(os.path.join(docs, 'AdrenoA2xx.Registers.md')).read()
lines = md.splitlines()

registers = []          # (domain, offset, name, [(name, low, bits)])
tex_dwords = []         # (dword, [(name, low, bits)])
enums = []              # (name, [(value, NAME)])
dumps = {}              # chip -> [(first, last)]
section = None
enum_name = None
dump_chip = None
for line in lines:
    if line.startswith('## '):
        section = line[3:].strip()
        enum_name = None
        dump_chip = None
        continue
    if line.startswith('### '):
        title = line[4:].strip()
        m = re.match(r'`(\w+)`$', title)
        enum_name = m.group(1) if m else None
        if enum_name:
            enums.append((enum_name, []))
        m = re.match(r'(A2\d\d) \((\d+) ranges\)$', title)
        dump_chip = m.group(1) if m else None
        if dump_chip:
            dumps[dump_chip] = (int(m.group(2)), [])
        continue
    if section and section.startswith('CP and RBBM') or section and section.startswith('A2xx registers'):
        m = re.match(r'\| (0x[0-9a-f]{4}) \| ([\w\[\].]+) \| ([^|]*) \| (.*) \|$', line)
        if m:
            fields = [(f[2], int(f[1] if f[1] else f[0]), int(f[0]) - int(f[1] if f[1] else f[0]) + 1) for f in FIELD.findall(m.group(4))]
            registers.append(('AXXX' if section.startswith('CP') else 'A2XX', int(m.group(1), 16), m.group(2), fields, m.group(4)))
        continue
    if section and section.startswith('Texture fetch constant'):
        m = re.match(r'\| (\d) \| (.*) \|$', line)
        if m:
            fields = [(f[2], int(f[1] if f[1] else f[0]), int(f[0]) - int(f[1] if f[1] else f[0]) + 1) for f in FIELD.findall(m.group(2))]
            tex_dwords.append((int(m.group(1)), fields))
        continue
    if enum_name:
        m = re.match(r'\| (0x[0-9a-f]+|\d+|-|\(none\)) \| (\w+) \|$', line)
        if m and m.group(1) not in ('-', '(none)'):
            enums[-1][1].append((int(m.group(1), 0), m.group(2)))
        continue
    if dump_chip and line and not line.startswith('|'):
        for item in line.split(','):
            item = item.strip()
            if not item:
                continue
            a = item.split('-')
            first = int(a[0], 16)
            last = int(a[1], 16) if len(a) > 1 else first
            dumps[dump_chip][1].append((first, last))

assert len(registers) == 371, len(registers)
assert len(tex_dwords) == 6, len(tex_dwords)
for chip, (count, ranges) in dumps.items():
    assert len(ranges) == count, (chip, len(ranges), count)
assert sorted(dumps) == ['A200', 'A220', 'A225'], sorted(dumps)

out = [LICENSE, '',
       '// Registers of the Adreno A2xx: every register and field of docs/Hardware/Qualcomm/AdrenoA2xx.Registers.md (domains AXXX and A2XX),',
       '// the texture fetch constant, every enumeration, and the register ranges a hang dump reads per chip. Generated from that file by',
       '// generate_registers.py beside this header, so that the two cannot drift: change the document and generate again; do not edit this file.',
       '//',
       '// Offsets are dword indices as the document gives them; the byte offset in the register space is offset x 4 (byte()).',
       '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
       'namespace hardware::adreno_a2xx::reg {', '',
       'using Field = driver::RegisterField;', '',
       'constexpr uint64_t byte(uint32_t dword_offset) { return uint64_t{dword_offset} * 4; }', '']
seen = set()
names = []
for domain, offset, name, fields, raw in registers:
    m = re.match(r'(\w+)\[i\]\.(\w+)$', name)
    if m:
        # VSC_PIPE[i].CONFIG: i = 0..7, stride 3 words.
        stride = re.search(r'stride (\d+)', raw)
        count = re.search(r'i = 0\.\.(\d+)', raw)
        assert stride and count, name
        pn = pascal(m.group(1) + '_' + m.group(2))
        out.append('inline constexpr uint32_t k%s0 = 0x%04x;   // %s, %s' % (pn, offset, name, raw.strip()))
        out.append('inline constexpr uint32_t k%sStride = %s, k%sCount = %d;' % (pn, stride.group(1), pn, int(count.group(1)) + 1))
        out.append('constexpr uint32_t %s(uint32_t i) { return k%s0 + i * k%sStride; }' % ((m.group(1) + '_' + m.group(2)).lower(), pn, pn))
        names.append((offset, name))
        continue
    pn = pascal(name)
    assert pn not in seen, name
    seen.add(pn)
    out.append('inline constexpr uint32_t k%s = 0x%04x;' % (pn, offset))
    names.append((offset, name))
    for fname, low, bits in fields:
        out.append('inline constexpr Field k%s_%s{%d, %d};' % (pn, pascal(fname), low, bits))

out += ['', '// --- The texture fetch constant: six dwords (dword 2 changes layout with dword 5 DIMENSION).']
for dword, fields in tex_dwords:
    for fname, low, bits in fields:
        out.append('inline constexpr Field kSqTex%d_%s{%d, %d};' % (dword, pascal(fname), low, bits))
out += ['inline constexpr uint32_t kSqTexDwords = 6;', '']

out += ['// --- Enumerations.', 'namespace e {']
for ename, values in enums:
    out.append('namespace %s {' % ename)
    used = set()
    for value, vname in values:
        pn = pascal(vname)
        assert pn not in used, (ename, vname)
        used.add(pn)
        out.append('inline constexpr uint32_t k%s = %d;' % (pn, value))
    out.append('inline constexpr uint32_t kValues[] = {%s};   // every defined value, ascending as listed' % ', '.join(str(v) for v, _ in values))
    out.append('}  // namespace %s' % ename)
out += ['}  // namespace e', '']

out += ['// --- Register ranges a hang dump reads (inclusive, dword offsets), per chip. A201 uses the A200 list.',
        'struct Range {', '  uint32_t first, last;', '};']
for chip in ['A200', 'A220', 'A225']:
    rs = dumps[chip][1]
    out.append('inline constexpr Range kDump%s[] = {' % chip)
    row = []
    for first, last in rs:
        row.append('{0x%04x, 0x%04x}' % (first, last))
        if len(row) == 8:
            out.append('    ' + ', '.join(row) + ',')
            row = []
    if row:
        out.append('    ' + ', '.join(row) + ',')
    out.append('};')
    out.append('static_assert(sizeof(kDump%s) / sizeof(kDump%s[0]) == %d);' % (chip, chip, len(rs)))
out += ['',
        '// Every named register by offset (ascending), for dumps.',
        'struct RegisterName {', '  uint32_t offset;', '  const char* name;', '};',
        'inline constexpr RegisterName kRegisterNames[] = {']
for offset, name in sorted(names):
    out.append('    {0x%04x, "%s"},' % (offset, name))
out += ['};', 'inline constexpr uint32_t kRegisterNameCount = %d;' % len(names),
        'static_assert(sizeof(kRegisterNames) / sizeof(kRegisterNames[0]) == kRegisterNameCount);', '',
        '}  // namespace hardware::adreno_a2xx::reg', '']
open(os.path.join(root, 'AdrenoA2xxRegisters.hpp'), 'w').write('\n'.join(out))

# ---------------------------------------------------------------------------------------------------------------- performance counters
md = open(os.path.join(docs, 'AdrenoA2xx.PerfCounters.md')).read()
groups = []      # (group, enum, [(select, lo, hi)])
countables = {}  # enum -> [(value, name)]
current = None
for line in md.splitlines():
    m = re.match(r'\| (\w+) \| (\d+) \| (.*) \| `(\w+)` \|$', line)
    if m:
        regs = re.findall(r'\d+: \w+ (0x[0-9a-f]{4}) / \w+ (0x[0-9a-f]{4}) / \w+ (0x[0-9a-f]{4})', m.group(3))
        assert len(regs) == int(m.group(2)), (m.group(1), len(regs))
        groups.append((m.group(1), m.group(4), [tuple(int(x, 16) for x in r) for r in regs]))
        continue
    m = re.match(r'### (?:\w+ \()?`(\w+)`\)?', line)
    if m:
        current = m.group(1)
        countables[current] = []
        continue
    if current:
        m = re.match(r'\| (0x[0-9a-f]+|\d+) \| (\w+) \|', line)
        if m:
            countables[current].append((int(m.group(1), 0), m.group(2)))
assert len(groups) == 13, len(groups)
for g in groups:
    assert countables.get(g[1]), g[1]

out = [LICENSE, '',
       '// Performance counters of the Adreno A2xx: every group, its select/LO/HI registers and every countable of',
       '// docs/Hardware/Qualcomm/AdrenoA2xx.PerfCounters.md. Generated by generate_registers.py; do not edit.',
       '#pragma once', '#include <stdint.h>', '',
       'namespace hardware::adreno_a2xx::perf {', '',
       'struct Counter {', '  uint32_t select, lo, hi;   // dword offsets', '};',
       'struct Countable {', '  uint32_t value;', '  const char* name;', '};',
       'struct Group {', '  const char* name;', '  const Counter* counters;', '  uint32_t counter_count;',
       '  const Countable* countables;', '  uint32_t countable_count;', '};', '']
for gname, ename, regs in groups:
    out.append('inline constexpr Counter k%sCounters[] = {%s};' % (pascal(gname), ', '.join('{0x%04x, 0x%04x, 0x%04x}' % r for r in regs)))
    out.append('inline constexpr Countable k%sCountables[] = {' % pascal(gname))
    for value, name in countables[ename]:
        out.append('    {%d, "%s"},' % (value, name))
    out.append('};')
out.append('inline constexpr Group kGroups[] = {')
for gname, ename, regs in groups:
    p = pascal(gname)
    out.append('    {"%s", k%sCounters, %d, k%sCountables, sizeof(k%sCountables) / sizeof(Countable)},' % (gname, p, len(regs), p, p))
out += ['};', 'inline constexpr uint32_t kGroupCount = %d;' % len(groups), '', '}  // namespace hardware::adreno_a2xx::perf', '']
open(os.path.join(root, 'AdrenoA2xxPerfCounters.hpp'), 'w').write('\n'.join(out))
print('AdrenoA2xxRegisters.hpp: %d registers, %d enumerations; AdrenoA2xxPerfCounters.hpp: %d groups' % (len(registers), len(enums), len(groups)))

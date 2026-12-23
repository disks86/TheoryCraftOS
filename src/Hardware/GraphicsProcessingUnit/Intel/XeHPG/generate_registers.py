#!/usr/bin/env python3
# Writes IntelXeHpgRegisters.hpp from docs/Hardware/Intel/XeHPG.Registers.md (the register companion of XeHPG.md). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/XeHPG/generate_registers.py
# The header is generated so that the offsets and fields cannot drift from the document: change the document and generate again.
#
# What the companion holds and how it is turned into C++:
#  - "- Constant `NAME` = `value`" lines: `inline constexpr uint32_t kName = value;` when the value is a number or an expression of
#    numbers, REG_BIT and REG_GENMASK; macro-like constants with arguments are skipped (counted at the end of the header).
#  - A bold register row with a fixed offset: `inline constexpr uint32_t kName = offset;` in namespace reg.
#  - A register at `base + offset` (an engine register): `inline constexpr uint32_t kName = offset;` in namespace reg::engine (offset from
#    the engine's MMIO base).
#  - A register whose offset has an index (`0x1083a0 + (_idx) * 4`): `constexpr uint32_t Name(uint32_t i)` (engine-relative if it has base).
#  - Its field rows: `kName_Field` as a driver::RegisterField {shift, bits} (bits above 31 of a 64-bit register: a Field64), and
#    'value n' rows as `kName_Value` constants.
#  - A table of every fixed-offset register with its notes (MCR, masked, VF-accessible) for checks at run time and in tests.
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
source = os.path.join(repo, 'docs/Hardware/Intel/XeHPG.Registers.md')
target = os.path.join(here, 'IntelXeHpgRegisters.hpp')
text = open(source, encoding='utf-8').read()


def pascal(name):
    name = re.sub(r'\(.*\)$', '', name)
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[^A-Za-z0-9]+', name) if p)


def reg_bit(n):
    return 1 << n


def reg_genmask(h, l):
    return ((1 << (h - l + 1)) - 1) << l


constants = {}
skipped_constants = []
order = []          # (kind, payload) in document order

ENV = {'REG_BIT': reg_bit, 'REG_GENMASK': reg_genmask, '__builtins__': {}}


def evaluate(expression, extra=None):
    env = dict(ENV)
    env.update(constants)
    if extra:
        env.update(extra)
    try:
        value = eval(expression, env)  # the document's own arithmetic on numbers and the macros above only
    except Exception:
        return None
    return value if isinstance(value, int) else None


def parse(document):
    """Reads the companion into `constants` and `order` (also used by generate_workarounds.py)."""
    section = None
    current = None      # the register a field row belongs to
    for line in document.splitlines():
        if line.startswith('## '):
            section = line[3:].strip()
            order.append(('section', section))
            continue
        m = re.match(r'^- Constant `([A-Za-z0-9_]+)(\([^)]*\))?` = `(.*)`$', line)
        if m:
            name, args, value = m.group(1), m.group(2), m.group(3)
            if args:
                skipped_constants.append(name)
                continue
            number = evaluate(value)
            if number is None:
                skipped_constants.append(name)
                continue
            constants[name] = number
            order.append(('constant', (name, number)))
            continue
        m = re.match(r'^\| `([^`]+)` \| \*\*([^*]+)\*\* \| *\| *(.*?) *\|$', line)
        if m:
            offset_text, name, notes = m.group(1), m.group(2), m.group(3)
            current = {'name': name, 'offset': offset_text, 'notes': notes, 'fields': [], 'values': []}
            order.append(('register', current))
            continue
        m = re.match(r'^\| \| ([A-Za-z0-9_() ,+*\-]+?) \| *([^|]*?) *\| *(.*?) *\|$', line)
        if m and current is not None:
            fname, bits, notes = m.group(1).strip(), m.group(2).strip(), m.group(3).strip()
            if re.match(r'^\d+(:\d+)?$', bits):
                parts = [int(p) for p in bits.split(':')]
                hi, lo = parts[0], parts[-1]
                current['fields'].append((fname, hi, lo))
            elif notes.startswith('value '):
                current['values'].append((fname, notes[6:].strip()))
            else:
                current.setdefault('skipped', []).append(fname)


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

def main():
    parse(text)
    used = set()


    def unique(name):
        base = name
        n = 2
        while name in used:
            name = '%s_%d' % (base, n)
            n += 1
        used.add(name)
        return name


    global_lines = []
    engine_lines = []
    table_rows = []
    counts = {'registers': 0, 'fields': 0, 'values': 0, 'skipped_fields': 0, 'skipped_values': 0}
    VARIABLES = ('_idx', 'n', 'i', 'x')


    def field_lines(prefix, register, out):
        for fname, hi, lo in register['fields']:
            cname = unique('%s_%s' % (prefix, pascal(fname)))
            width = hi - lo + 1
            if hi > 31:
                out.append('inline constexpr Field64 %s{%d, %d};' % (cname, lo, width))
            else:
                out.append('inline constexpr Field %s{%d, %d};' % (cname, lo, width))
            counts['fields'] += 1
        for vname, value in register['values']:
            number = evaluate(value)
            if number is None:
                counts['skipped_values'] += 1
                continue
            out.append('inline constexpr uint64_t %s = 0x%x;' % (unique('%s_%s' % (prefix, pascal(vname))), number))
            counts['values'] += 1
        counts['skipped_fields'] += len(register.get('skipped', []))


    for kind, payload in order:
        if kind == 'section':
            global_lines.append('')
            global_lines.append('// --- %s' % payload)
            engine_lines.append('')
            engine_lines.append('// --- %s' % payload)
            continue
        if kind == 'constant':
            name, number = payload
            global_lines.append('inline constexpr uint64_t %s = 0x%x;' % (unique('k' + pascal(name) + 'Constant'), number))
            continue
        register = payload
        counts['registers'] += 1
        expression = register['offset'].replace('MCHBAR_MIRROR_BASE_SNB', str(constants['MCHBAR_MIRROR_BASE_SNB']))
        for cname, value in constants.items():
            expression = re.sub(r'\b%s\b' % cname, str(value), expression)
        has_base = re.search(r'\bbase\b', expression) is not None
        variable = None
        for v in VARIABLES:
            if re.search(r'(?<![A-Za-z0-9_])%s(?![A-Za-z0-9_])' % re.escape(v), expression):
                variable = v
        out = engine_lines if has_base else global_lines
        notes = register['notes']
        flags = []
        if 'MCR' in notes:
            flags.append('kMcr')
        if 'masked' in notes:
            flags.append('kMasked')
        if 'VF' in notes:
            flags.append('kVfAccessible')
        comment = (' // ' + notes) if notes else ''
        if variable is None:
            offset = evaluate(expression, {'base': 0})
            assert offset is not None, register
            name = unique('k' + pascal(register['name']))
            out.append('inline constexpr uint32_t %s = 0x%x;%s' % (name, offset, comment))
            if not has_base:
                table_rows.append((offset, name, '|'.join(flags) if flags else '0', register['name']))
            field_lines(name, register, out)
        else:
            cexpr = expression.replace('base', '0')
            cexpr = re.sub(r'(?<![A-Za-z0-9_])%s(?![A-Za-z0-9_])' % re.escape(variable), 'i', cexpr)
            check = evaluate(cexpr, {'i': 1})
            assert check is not None, register
            fname = unique(pascal(register['name']))
            out.append('constexpr uint32_t %s(uint32_t i) { return static_cast<uint32_t>(%s); }%s' % (fname, cexpr, comment))
            field_lines('k' + fname, register, out)

    assert counts['registers'] > 350, counts
    table_rows.sort()

    lines = [LICENSE, '',
             '// Every register and field of docs/Hardware/Intel/XeHPG.Registers.md (Intel graphics 12.55 to 12.74: DG2, ATS-M, Meteor Lake, Arrow Lake).',
             '// Generated by generate_registers.py beside this file from that table; do not edit: change the document and generate again.',
             '//',
             '// Offsets are from the start of BAR 0. reg::engine holds the registers the companion gives as `base + offset`: add the engine\'s MMIO',
             '// base (XeHPG.md 5.2). On the media GT of Meteor Lake and Arrow Lake a GT register below 0x40000 is reached at offset + 0x380000.',
             '// Fields above bit 31 of a 64-bit register are Field64 (the 64-bit value read as two halves, low first).',
             '#pragma once',
             '#include <stdint.h>',
             '#include "Hardware/Driver/RegisterSpace.hpp"',
             '',
             'namespace hardware::intel_xehpg::reg {',
             '',
             'using Field = driver::RegisterField;',
             '// A field of a 64-bit register.',
             'struct Field64 {',
             '  uint8_t shift = 0;',
             '  uint8_t bits = 0;',
             '  constexpr uint64_t mask() const { return (bits >= 64 ? ~uint64_t{0} : ((uint64_t{1} << bits) - 1)) << shift; }',
             '  constexpr uint64_t place(uint64_t value) const { return (value << shift) & mask(); }',
             '  constexpr uint64_t take(uint64_t value) const { return (value & mask()) >> shift; }',
             '};',
             '',
             '// Notes of the companion for a register (the flags of RegisterInfo).',
             'inline constexpr uint8_t kMcr = 1, kMasked = 2, kVfAccessible = 4;',
             ]
    lines += global_lines
    lines += ['', 'namespace engine {', '// Offsets from an engine\'s MMIO base.']
    lines += engine_lines
    lines += ['}  // namespace engine', '',
              '// Every fixed-offset register of the companion, sorted by offset (several names may share an offset).',
              'struct RegisterInfo {',
              '  uint32_t offset;',
              '  uint8_t flags;',
              '  const char* name;',
              '};',
              'inline constexpr RegisterInfo kRegisterTable[] = {']
    for offset, name, flags, rname in table_rows:
        lines.append('    {0x%x, %s, "%s"},' % (offset, flags, rname))
    lines += ['};',
              'inline constexpr uint32_t kRegisterCount = %d;   // registers in the companion (fixed, engine and indexed)' % counts['registers'],
              'inline constexpr uint32_t kFieldCount = %d;' % counts['fields'],
              '// Not turned into constants: %d field rows without a bit position, %d values that are macros, constants with arguments (%s).'
              % (counts['skipped_fields'], counts['skipped_values'], ', '.join(skipped_constants) or 'none'),
              '',
              '}  // namespace hardware::intel_xehpg::reg', '']

    open(target, 'w', encoding='utf-8').write('\n'.join(lines))
    print('wrote %s: %d registers, %d fields, %d values' % (os.path.relpath(target, repo), counts['registers'], counts['fields'], counts['values']))
    sys.exit(0)


if __name__ == '__main__':
    main()

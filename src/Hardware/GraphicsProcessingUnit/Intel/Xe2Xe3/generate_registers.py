#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify it under the terms of the GNU Affero General Public License as
# published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version. See
# <https://www.gnu.org/licenses/>.
#
# Writes IntelXe2Registers.hpp from docs/Hardware/Intel/Xe2Xe3.Registers.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/generate_registers.py
#
# Every row of the companion becomes a constant:
#   - a register at a fixed offset:            inline constexpr uint32_t kName = 0x...;
#   - a register relative to an engine base:   in namespace `engine`, the offset from the base
#   - an indexed register `NAME(n)`:           kName (index 0) and kNameStride (the distance between two indices)
#   - a field `bits h:l`:                      inline constexpr Field kName{l, h - l + 1};
#   - a field `bit n`:                         inline constexpr uint32_t kName = 1u << n;  (64-bit where n > 31)
#   - a named value, `v in FIELD`:             the value, shifted into the field when the field is known
# Rows whose offset is not a linear expression of their index (a choice by severity, a parameterised field macro) are listed at the end
# of the header as skipped, so that nothing is lost silently. The script checks that no name is defined twice with different values.
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
SOURCE = os.path.join(REPO, 'docs/Hardware/Intel/Xe2Xe3.Registers.md')
TARGET = os.path.join(HERE, 'IntelXe2Registers.hpp')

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
    parts = [p for p in name.split('_') if p]
    out = ''
    for i, p in enumerate(parts):
        if i and p[:1].isdigit() and parts[i - 1][-1:].isdigit():
            out += '_'   # 19_2_MHZ stays readable: k..19_2Mhz
        out += p[:1].upper() + p[1:].lower()
    return 'k' + out


class Unresolved(Exception):
    pass


def make_env(known):
    def pick_even(x, a, b):
        return a + x * (b - a)

    def genmask(h, l):
        return ((1 << (h - l + 1)) - 1) << l

    env = dict(known)
    env.update({'_PICK_EVEN': pick_even, 'GENMASK_ULL': genmask, 'GENMASK': genmask, 'REG_BIT': lambda n: 1 << n, 'REG_GENMASK': genmask, 'BIT': lambda n: 1 << n})
    return env


def evaluate(expr, known, variables):
    text = expr.strip()
    if '?' in text or '\\' in text:
        raise Unresolved(text)
    text = re.sub(r'sizeof\(u32\)', '4', text)
    text = re.sub(r'\b(0x[0-9A-Fa-f]+|\d+)(?:ULL|UL|U|L)\b', r'\1', text)
    env = make_env(known)
    env.update(variables)
    for name in re.findall(r'\b[A-Za-z_][A-Za-z0-9_]*', text):
        if name not in env:
            raise Unresolved(text)
    try:
        value = eval(text, {'__builtins__': {}}, env)   # the companion is the repository's own generated table
    except Exception as error:   # noqa: BLE001 - any failure means the row cannot be expressed as a constant
        raise Unresolved(text) from error
    if not isinstance(value, int):
        raise Unresolved(text)
    return value


def parse_rows():
    rows = []
    section = None
    for line in open(SOURCE, encoding='utf-8'):
        line = line.rstrip('\n')
        if line.startswith('## '):
            section = line[3:].strip()
            continue
        match = re.match(r'^\| `([^`]+)` \| (.*?) \| (.*?) \| (.*) \|$', line)
        if match and section:
            rows.append((section, match.group(1), match.group(2).strip(), match.group(3).strip(), match.group(4).strip()))
    return rows


def split_macro(name):
    match = re.match(r'^([A-Za-z0-9_]+)(?:\((.*)\))?$', name)
    if not match:
        raise Unresolved(name)
    params = [p.strip() for p in match.group(2).split(',')] if match.group(2) is not None else []
    return match.group(1), params


def field_value(text, fields):
    """A field cell: returns ('field', lo, width) | ('bit', n) | ('value', v)."""
    text = text.strip()
    m = re.match(r'^bits (\d+):(\d+)$', text)
    if m:
        hi, lo = int(m.group(1)), int(m.group(2))
        return ('field', lo, hi - lo + 1)
    m = re.match(r'^bit (\d+)$', text)
    if m:
        return ('bit', int(m.group(1)))
    m = re.match(r'^(\S+) in ([A-Za-z0-9_]+)$', text)
    if m and m.group(2) in fields:
        lo, width = fields[m.group(2)]
        value = evaluate(m.group(1), {}, {})
        return ('value', (value << lo) & (((1 << width) - 1) << lo))
    m = re.match(r'^REG_FIELD_GET\(bits (\d+):(\d+), x\)$', text)
    if m:
        hi, lo = int(m.group(1)), int(m.group(2))
        return ('field', lo, hi - lo + 1)
    return ('value', evaluate(text, {}, {}))


def main():
    rows = parse_rows()
    # A name may be used before the row that defines it (SOC_BASE): run the pass until no new name resolves, then emit from the last one.
    known, fields = {}, {}
    while True:
        before = len(known) + len(fields)
        result = run_pass(rows, dict(known), dict(fields))
        known, fields = result[0], result[1]
        if len(known) + len(fields) == before:
            break
    emit(*result[2:])


def run_pass(rows, known, fields):
    symbols = {}          # C++ name -> value, to catch clashes
    out_sections = []     # (section, [lines])
    skipped = []
    counts = {'reg': 0, 'engine': 0, 'indexed': 0, 'field': 0, 'const': 0}

    def define(cpp, value, line, sink):
        if cpp in symbols:
            if symbols[cpp] != value:
                skipped.append('%s: %s defined again with another value' % (cpp, line))
            return False
        symbols[cpp] = value
        sink.append(line)
        return True

    for section, raw_name, offset, kind, cell in rows:
        lines = []
        engine_lines = []
        try:
            name, params = split_macro(raw_name)
        except Unresolved:
            skipped.append(raw_name)
            continue
        cpp = pascal(name)
        is_const = kind == 'const'
        try:
            if is_const:
                fv = None
                if re.match(r'^bits? ', offset) or ' in ' in offset:
                    fv = field_value(offset, fields)
                if fv is None and params:
                    raise Unresolved(offset)
                if fv is None:
                    value = evaluate(offset, known, {})
                    known[name] = value
                    define(cpp, value, 'inline constexpr uint64_t %s = 0x%X;' % (cpp, value), lines)
                elif fv[0] == 'field':
                    fields[name] = (fv[1], fv[2])
                    ftype = 'Field' if fv[1] + fv[2] <= 32 else 'Field64'
                    define(cpp, ('f', fv[1], fv[2]), 'inline constexpr %s %s{%d, %d};' % (ftype, cpp, fv[1], fv[2]), lines)
                elif fv[0] == 'bit':
                    known[name] = 1 << fv[1]
                    define(cpp, 1 << fv[1], 'inline constexpr uint64_t %s = uint64_t{1} << %d;' % (cpp, fv[1]), lines)
                else:
                    known[name] = fv[1]
                    define(cpp, fv[1], 'inline constexpr uint64_t %s = 0x%X;' % (cpp, fv[1]), lines)
                counts['const'] += 1
            else:
                engine_relative = '(base)' in offset or params[:1] == ['base']
                index_params = [p for p in params if p != 'base']
                if len(index_params) > 1:
                    raise Unresolved(offset)
                variables = {'base': 0}
                if index_params:
                    variables[index_params[0]] = 0
                    first = evaluate(offset, known, variables)
                    variables[index_params[0]] = 1
                    second = evaluate(offset, known, variables)
                    variables[index_params[0]] = 2
                    third = evaluate(offset, known, variables)
                    if third - second != second - first:
                        raise Unresolved(offset)
                    stride = second - first
                else:
                    first = evaluate(offset, known, variables)
                    stride = None
                    if not engine_relative:
                        known[name] = first
                note = kind.replace('reg', '').strip()
                comment = ('   // ' + note) if note else ''
                sink = engine_lines if engine_relative else lines
                define(('engine::' if engine_relative else '') + cpp, first,
                       'inline constexpr uint32_t %s = 0x%X;%s' % (cpp, first, comment), sink)
                if stride is not None:
                    stride_text = ('inline constexpr uint32_t %sStride = 0x%X;' % (cpp, stride)) if stride >= 0 else \
                        ('inline constexpr int32_t %sStride = -0x%X;' % (cpp, -stride))
                    define(('engine::' if engine_relative else '') + cpp + 'Stride', stride, stride_text, sink)
                    counts['indexed'] += 1
                counts['engine' if engine_relative else 'reg'] += 1
        except Unresolved:
            skipped.append('%s = %s' % (raw_name, offset))
        # Fields and values of the row.
        if cell:
            for part in cell.split('<br>'):
                part = part.strip()
                m = re.match(r'^`([^`]+)` = (.*)$', part)
                if not m:
                    if part:
                        skipped.append('%s field: %s' % (raw_name, part))
                    continue
                fname, ftext = m.group(1), m.group(2).strip()
                if '(' in fname:
                    skipped.append('%s field: %s' % (raw_name, part))   # a parameterised macro: the field constant covers it
                    continue
                try:
                    fv = field_value(ftext, fields)
                except Unresolved:
                    skipped.append('%s field: %s' % (raw_name, part))
                    continue
                fcpp = pascal(fname)
                if fv[0] == 'field':
                    fields[fname] = (fv[1], fv[2])
                    ftype = 'Field' if fv[1] + fv[2] <= 32 else 'Field64'
                    if not define(fcpp, ('f', fv[1], fv[2]), 'inline constexpr %s %s{%d, %d};' % (ftype, fcpp, fv[1], fv[2]), lines):
                        alt = fcpp + '_' + cpp[1:]
                        define(alt, ('f', fv[1], fv[2]), 'inline constexpr %s %s{%d, %d};' % (ftype, alt, fv[1], fv[2]), lines)
                elif fv[0] == 'bit':
                    known[fname] = 1 << fv[1]
                    typ = 'uint64_t' if fv[1] > 31 else 'uint32_t'
                    one = 'uint64_t{1}' if fv[1] > 31 else '1u'
                    text = 'inline constexpr %s %s = %s << %d;' % (typ, fcpp, one, fv[1])
                    if not define(fcpp, 1 << fv[1], text, lines):
                        alt = fcpp + '_' + cpp[1:]
                        define(alt, 1 << fv[1], text.replace(fcpp, alt, 1), lines)
                else:
                    known[fname] = fv[1]
                    typ = 'uint64_t' if fv[1] > 0xFFFFFFFF else 'uint32_t'
                    text = 'inline constexpr %s %s = 0x%X;' % (typ, fcpp, fv[1])
                    if not define(fcpp, fv[1], text, lines):
                        alt = fcpp + '_' + cpp[1:]
                        define(alt, fv[1], text.replace(fcpp, alt, 1), lines)
                counts['field'] += 1
        if lines or engine_lines:
            out_sections.append((section, lines, engine_lines))

    return known, fields, symbols, out_sections, skipped, counts


def emit(symbols, out_sections, skipped, counts):
    # Consistency checks against the main document (5): a few offsets every later file relies on.
    expect = {'kGmdId': 0xD8C, 'kMtlMcrSelector': 0xFD4, 'kSteerSemaphore': 0xFD0, 'kRpmConfig0': 0xD00, 'kGdrst': 0x941C,
              'kPcodeMailbox': 0x138124, 'kPcodeData0': 0x138128, 'kPcodeData1': 0x13812C, 'kVfCapReg': 0x1901F8,
              'kGuCntl': 0x101010, 'kGuDebug': 0x101018, 'kGsmbase': 0x108100, 'kDsmbase': 0x1080C0, 'kGgc': 0x108040,
              'kStolenReserved': 0x1082C0, 'kMirrorFuse3': 0x9118, 'kXehpFuse4': 0x9114, 'kXe2FlatCcsBaseRangeLower': 0x8800,
              'kRcuMode': 0x14800, 'kCcsMode': 0x14804}
    for key, value in expect.items():
        if symbols.get(key) != value:
            sys.exit('generate_registers.py: %s is %r, the main document says 0x%X' % (key, symbols.get(key), value))

    out = [LICENSE, '',
           '// The MMIO registers of Intel Xe2, Xe3 and Xe3P (graphics IP 20, 30, 35 and their media IP): every register, field and named value of',
           '// docs/Hardware/Intel/Xe2Xe3.Registers.md. Generated by generate_registers.py beside this file, so that the two cannot drift:',
           '// change the document and generate again; do not edit this file.',
           '//',
           '// Offsets are inside the 4 MiB register window of BAR 0. A register of the media GT whose offset is below 0x40000 is reached at the',
           '// offset plus 0x380000 (Xe2Xe3.md 6.1). Registers in namespace `engine` are offsets from an engine\'s MMIO base (Xe2Xe3.md 3.1).',
           '// An indexed register NAME(n) is kName + n * kNameStride. The comment after a register gives its kind: MCR (replicated: steer reads,',
           '// Xe2Xe3.md 6.3), masked (the upper 16 bits enable the lower 16), VF (reachable from a virtual function).',
           '//',
           '// %d registers, %d engine registers, %d indexed, %d fields and values, %d constants.' % (
               counts['reg'], counts['engine'], counts['indexed'], counts['field'], counts['const']),
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::intel_xe2::reg {', '', 'using Field = driver::RegisterField;', '',
           '// A field of a 64-bit register that reaches above bit 31 (driver::RegisterField is 32 bits wide).',
           'struct Field64 {',
           '  uint8_t shift = 0;',
           '  uint8_t bits = 0;',
           '  constexpr uint64_t mask() const { return (bits >= 64 ? ~uint64_t{0} : ((uint64_t{1} << bits) - 1)) << shift; }',
           '  constexpr uint64_t place(uint64_t value) const { return (value << shift) & mask(); }',
           '  constexpr uint64_t take(uint64_t reg) const { return (reg & mask()) >> shift; }',
           '};', '']
    engine_out = []
    last, last_engine = None, None
    for section, lines, engine_lines in out_sections:
        if lines:
            if section != last:
                out.append('// --- ' + section)
                last = section
            out.extend(lines)
        if engine_lines:
            if section != last_engine:
                engine_out.append('// --- ' + section)
                last_engine = section
            engine_out.extend(engine_lines)
    out += ['', 'namespace engine {', ''] + engine_out + ['', '}  // namespace engine', '']
    out.append('// Rows of the companion that are not a constant (a register chosen by severity, a parameterised macro, a clash):')
    for item in skipped:
        out.append('//   ' + item.replace('\\', ''))
    out += ['', '}  // namespace hardware::intel_xe2::reg', '']
    with open(TARGET, 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    print('generate_registers.py: wrote %s (%d constants, %d skipped)' % (os.path.relpath(TARGET, REPO), len(symbols), len(skipped)))


if __name__ == '__main__':
    main()

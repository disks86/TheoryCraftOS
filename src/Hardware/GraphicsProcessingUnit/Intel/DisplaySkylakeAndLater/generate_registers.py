#!/usr/bin/env python3
# Writes IntelDisplaySklRegisters.hpp and IntelDisplaySklPhyRegisters.hpp from the register companions of
# docs/Hardware/Intel/DisplaySkylakeAndLater.md (DisplaySkylakeAndLater.Registers.md and DisplaySkylakeAndLater.PhyRegisters.md).
# Run from anywhere:
#   python3 src/Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/generate_registers.py
#
# What a table row becomes (names: the Linux macro name in PascalCase):
#   `NAME` | 0xOFFSET                     -> inline constexpr uint32_t kName = 0xOFFSET;
#   `NAME(a,b)` | 0xBASE + a*0xS + b*0xT  -> constexpr uint32_t Name(uint32_t a, uint32_t b)
#   `NAME(x)` | 0xBASE; x: {0:.., 1:..}   -> the same through a table (kNoRegister for an index the table lacks)
#   `NAME(x)` | ver<20: ...; ver>=20: ... -> the same with the display version as the first argument
#   `not MMIO:` rows                      -> the same forms (they are values: pcode commands, PHY bus addresses, shifts)
#   fields: `F` [h:l] -> Field kF{l, bits}; `F = v in [h:l]` / `F = v<<n` / `F = v` -> uint32_t kF (the placed value);
#           `F(x) = x in [h:l]` -> uint32_t F(uint32_t x) placing x; `F(x) = bit b + x*s` -> uint32_t F(uint32_t x); `F 0xMASK` -> uint32_t kF
# A name that is already taken (Linux reuses some, and fields can share a name with a register) keeps its first definition; the header lists every
# row or field that the script could not turn into code (offsets written as C expressions in the document) so that nothing is dropped silently.
import os, re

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

KEYWORDS = {'register', 'default', 'int', 'char', 'class', 'new', 'delete', 'this', 'auto', 'case', 'do', 'for', 'if', 'else', 'switch', 'union',
            'struct', 'enum', 'template', 'typename', 'operator', 'private', 'public', 'protected', 'friend', 'virtual', 'static', 'const', 'volatile',
            'signed', 'unsigned', 'short', 'long', 'float', 'double', 'bool', 'true', 'false', 'void', 'return', 'goto', 'sizeof', 'and', 'or', 'not',
            'xor', 'bitand', 'bitor', 'compl', 'export', 'extern', 'inline', 'mutable', 'namespace', 'using', 'try', 'catch', 'throw', 'while', 'break',
            'continue', 'asm', 'module', 'import', 'concept', 'requires'}


def pascal(name):
    parts = [p for p in name.split('_') if p]
    out = ''.join(p[:1].upper() + p[1:].lower() for p in parts)
    return out if out[:1].isalpha() else 'R' + out


def param(name):
    name = name.strip()
    return name + '_' if name in KEYWORDS else name


def number(text):
    text = text.strip()
    return int(text, 16) if text.lower().startswith('0x') else int(text)


class Unparsed(Exception):
    pass


def parse_segment(segment):
    """One offset rule without a version split: returns (index names used, C expression)."""
    tokens = [t.strip() for t in segment.split('; ')]
    first = tokens[0]
    m = re.fullmatch(r'(0x[0-9A-Fa-f]+)((?: \+ \w+\*0x[0-9A-Fa-f]+)*)', first)
    if not m:
        raise Unparsed(segment)
    base = number(m.group(1))
    strides = re.findall(r'(\w+)\*(0x[0-9A-Fa-f]+)', m.group(2))
    table = None
    for t in tokens[1:]:
        mm = re.fullmatch(r'(\w+): \{(.*)\}', t)
        if mm:
            if table is not None:
                raise Unparsed(segment)
            pairs = [p.split(':') for p in mm.group(2).split(', ')]
            # (an entry beyond 32 bits is an instance the generating script extrapolated past the last real one: left out)
            table = (mm.group(1), {int(k): number(v) for k, v in pairs if number(v) <= 0xFFFFFFFF})
            continue
        ms = re.fullmatch(r'(\w+)\*(0x[0-9A-Fa-f]+)', t)
        if ms:
            strides.append((ms.group(1), ms.group(2)))
            continue
        raise Unparsed(segment)
    used = []
    terms = []
    for name, stride in strides:
        terms.append('%s * 0x%Xu' % (param(name), number(stride)))
        used.append(name)
    if table:
        name, entries = table
        size = max(entries) + 1
        values = ', '.join('0x%X' % entries.get(i, 0xFFFFFFFF) for i in range(size))
        used.append(name)
        return used, 'pick({%s}, %s, %s)' % (values, param(name), ' + '.join(terms) if terms else '0'), True
    return used, ' + '.join(['0x%Xu' % base] + terms), False


def offset_function(name, params, rule):
    """C++ for one register or value. `params` from the name's parentheses (may be empty)."""
    rule = rule.strip()
    if rule.startswith('not MMIO:'):
        rule = rule[len('not MMIO:'):].strip()
        rule = re.sub(r' \(\d+\)$', '', rule)
    if rule.startswith('ver<'):
        m = re.fullmatch(r'ver<(\d+): (.*); ver>=\1: (.*)', rule)
        if not m:
            raise Unparsed(rule)
        split = int(m.group(1))
        _, low, low_table = parse_segment(m.group(2))
        _, high, high_table = parse_segment(m.group(3))
        args = ', '.join(['uint32_t display_version'] + ['uint32_t %s' % param(p) for p in params])
        return ('constexpr uint32_t %s(%s) { return display_version < %du ? %s : %s; }' % (pascal(name), args, split, guard(low, low_table), guard(high, high_table)))
    used, expr, has_table = parse_segment(rule)
    for u in used:
        if u not in params:
            raise Unparsed(rule)
    if not params:
        if not has_table and not used and number(rule.split(';')[0]) > 0xFFFFFFFF:
            return 'inline constexpr uint64_t k%s = 0x%Xull;' % (pascal(name), number(rule.split(';')[0]))
        return 'inline constexpr uint32_t k%s = %s;' % (pascal(name), expr.rstrip('u') if expr.endswith('u') else expr)
    args = ', '.join('uint32_t %s' % param(p) for p in params)
    unused = [p for p in params if p not in used]
    body = guard(expr, has_table)
    pre = ''.join('(void)%s; ' % param(p) for p in unused)
    return 'constexpr uint32_t %s(%s) { %sreturn %s; }' % (pascal(name), args, pre, body)


def guard(expr, has_table):
    return expr


def parse_field(text):
    """One field of the Fields column: returns a C++ line."""
    text = text.strip()
    m = re.fullmatch(r'`(\w+)` \[(\d+)(?::(\d+))?\]', text)
    if m:
        hi = int(m.group(2)); lo = int(m.group(3)) if m.group(3) else hi
        if hi < lo or hi > 31:
            raise Unparsed(text)
        return m.group(1), 'inline constexpr Field k%s{%d, %d};' % (pascal(m.group(1)), lo, hi - lo + 1)
    m = re.fullmatch(r'`(\w+)` = (0x[0-9A-Fa-f]+|\d+) in \[(\d+)(?::(\d+))?\]', text)
    if m:
        lo = int(m.group(4)) if m.group(4) else int(m.group(3))
        value = number(m.group(2)) << lo
        if value > 0xFFFFFFFF:
            raise Unparsed(text)
        return m.group(1), 'inline constexpr uint32_t k%s = 0x%Xu;' % (pascal(m.group(1)), value)
    m = re.fullmatch(r'`(\w+)` = (0x[0-9A-Fa-f]+|\d+)<<(\d+)', text)
    if m:
        value = number(m.group(2)) << int(m.group(3))
        if value > 0xFFFFFFFF:
            raise Unparsed(text)
        return m.group(1), 'inline constexpr uint32_t k%s = 0x%Xu;' % (pascal(m.group(1)), value)
    m = re.fullmatch(r'`(\w+)` = (0x[0-9A-Fa-f]+|\d+)', text)
    if m:
        value = number(m.group(2))
        if value > 0xFFFFFFFF:
            raise Unparsed(text)
        return m.group(1), 'inline constexpr uint32_t k%s = 0x%Xu;' % (pascal(m.group(1)), value)
    m = re.fullmatch(r'`(\w+)` (0x[0-9A-Fa-f]+)', text)
    if m:
        return m.group(1), 'inline constexpr uint32_t k%s = 0x%Xu;' % (pascal(m.group(1)), number(m.group(2)))
    m = re.fullmatch(r'`(\w+)\((\w+)\)` = (\w+) in \[(\d+)(?::(\d+))?\]', text)
    if m and m.group(2) == m.group(3):
        hi = int(m.group(4)); lo = int(m.group(5)) if m.group(5) else hi
        mask = ((1 << (hi - lo + 1)) - 1) << lo
        return m.group(1), 'constexpr uint32_t %s(uint32_t %s) { return (%s << %d) & 0x%Xu; }' % (pascal(m.group(1)), param(m.group(2)), param(m.group(2)), lo, mask)
    m = re.fullmatch(r'`(\w+)\((\w+)\)` = bit (\d+) \+ (\w+)\*(-?\d+)', text)
    if m and m.group(2) == m.group(4):
        p = param(m.group(2))
        bit, step = int(m.group(3)), int(m.group(5))
        if step >= 0:
            return m.group(1), 'constexpr uint32_t %s(uint32_t %s) { return %s < (32u - %du + %du - 1u) / %du ? 1u << (%du + %s * %du) : 0u; }' % (
                pascal(m.group(1)), p, p, bit, max(step, 1), max(step, 1), bit, p, step) if step else \
                'constexpr uint32_t %s(uint32_t %s) { (void)%s; return 1u << %du; }' % (pascal(m.group(1)), p, p, bit)
        return m.group(1), 'constexpr uint32_t %s(uint32_t %s) { return %s <= %du / %du ? 1u << (%du - %s * %du) : 0u; }' % (
            pascal(m.group(1)), p, p, bit, -step, bit, p, -step)
    raise Unparsed(text)


def split_fields(column):
    if not column.strip():
        return []
    out, depth, cur = [], 0, ''
    for ch in column:
        if ch in '({':
            depth += 1
        elif ch in ')}':
            depth -= 1
        if ch == ';' and depth == 0:
            out.append(cur); cur = ''
        else:
            cur += ch
    out.append(cur)
    return [f.strip() for f in out if f.strip()]


def generate(md_name, out_name, namespace, title):
    lines = open(os.path.join(repo, 'docs/Hardware/Intel', md_name)).read().splitlines()
    taken = set()
    body, skipped = [], []
    header = None
    rows = fields = 0
    for line in lines:
        if line.startswith('## `'):
            header = line[3:].strip('`')
            body.append('')
            body.append('// --- %s' % header)
            continue
        m = re.match(r'^\| `([^`]+)` \| (.*?) \| (.*) \|$', line)
        if not m or header is None:
            continue
        rows += 1
        full = m.group(1)
        mm = re.fullmatch(r'(\w+)(?:\(([\w, ]*)\))?', full)
        if not mm:
            skipped.append('%s: %s' % (full, m.group(2))); continue
        name = mm.group(1)
        params = [p.strip() for p in mm.group(2).split(',')] if mm.group(2) else []
        params = [p for p in params if p not in ('i915__', 'display', 'dev_priv', 'i915')]   # the device: display_version stands for it
        if name in taken:
            skipped.append('%s (name taken)' % full)
        else:
            try:
                body.append(offset_function(name, params, m.group(2)))
                taken.add(name)
            except Unparsed:
                skipped.append('%s: %s' % (full, m.group(2)[:150]))
        for f in split_fields(m.group(3)):
            try:
                fname, code = parse_field(f)
            except Unparsed:
                skipped.append('field of %s: %s' % (name, f[:150]))
                continue
            if fname in taken:
                skipped.append('field %s of %s (name taken)' % (fname, name))
                continue
            taken.add(fname)
            body.append(code)
            fields += 1
    out = [LICENSE, '',
           '// %s' % title,
           '// Generated from docs/Hardware/Intel/%s by generate_registers.py beside this file, so the two cannot drift: change the' % md_name,
           '// document and generate again; do not edit this file. Names are the Linux macro names in PascalCase (the document keeps the Linux names so',
           '// that the table can be searched). Constants k<Name> are offsets in BAR 0 (or, for rows the table marks "not MMIO", values: commands, PHY',
           '// addresses, shifts); <Name>(index...) computes an instance\'s offset; k<Field> is a driver::RegisterField or a placed value.',
           '// %d rows, %d fields turned into code; %d items the table writes as C expressions or reuses a name for are listed at the end.' % (rows, fields, len(skipped)),
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::intel_display_skl::%s {' % namespace, '',
           'using Field = driver::RegisterField;',
           '// The offset an indexed register has for an index its table does not list (no such instance).',
           'inline constexpr uint32_t kNoRegister = 0xFFFFFFFFu;',
           '// table[index] + add for an index the table has; kNoRegister (whatever is added) for one it does not.',
           'template <uint32_t N>',
           'constexpr uint32_t pick(const uint32_t (&table)[N], uint32_t index, uint32_t add) {',
           '  return index < N && table[index] != kNoRegister ? table[index] + add : kNoRegister;',
           '}']
    out += body
    out += ['', '// Not generated (offset written as a C expression in the document, or a name defined twice: the first definition is kept):']
    out += ['//   ' + s for s in skipped]
    out += ['', '}  // namespace hardware::intel_display_skl::%s' % namespace, '']
    open(os.path.join(root, out_name), 'w').write('\n'.join(out))
    return rows, fields, len(skipped)


if __name__ == '__main__':
    print(generate('DisplaySkylakeAndLater.Registers.md', 'IntelDisplaySklRegisters.hpp', 'reg',
                   'The display engine registers of Intel display versions 9 to 35 (display core and features).'))
    print(generate('DisplaySkylakeAndLater.PhyRegisters.md', 'IntelDisplaySklPhyRegisters.hpp', 'phy',
                   'The PHY and DSI registers of Intel display versions 9 to 35 (DPIO, combo, MG, Dekel, Synopsys, C10/C20, LT, DSI).'))

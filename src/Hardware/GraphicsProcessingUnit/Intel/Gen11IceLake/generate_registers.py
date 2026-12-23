#!/usr/bin/env python3
# Writes IntelIclRegisters.hpp from docs/Hardware/Intel/Gen11IceLake.Registers.md. Run from the repository root:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/generate_registers.py
# The companion is itself generated from the reference driver's headers and Mesa's genxml; this script turns its tables into constants so
# that the unit and the document cannot drift. Do not edit the output by hand.
import os
import re
import sys

root = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(root, '..', '..', '..', '..', '..'))
md_path = os.path.join(repo, 'docs/Hardware/Intel/Gen11IceLake.Registers.md')
md = open(md_path, encoding='utf-8').read()

ABSOLUTE = {'GT registers', 'Core device registers', 'Top-level interrupt registers', 'PCODE mailbox',
            'MCHBAR mirror (offsets 0x140000 + MCHBAR offset)', 'Observability (OA) registers'}
ENGINE = 'Per-engine registers (offset relative to the engine MMIO base)'
GENXML = 'Registers described by the Mesa genxml database'
DOMAINS = {'-': 'kNone', 'R': 'kRender', 'GT': 'kGt', 'VD0': 'kVd0', 'VD2': 'kVd2', 'VE0': 'kVe0', 'engine': 'kEngine'}


def camel(name):
    parts = [p for p in re.split(r'[^0-9A-Za-z]+', name) if p]
    return ''.join(p[:1].upper() + p[1:].lower() for p in parts)


def snake(name):
    return '_'.join(p.lower() for p in re.split(r'[^0-9A-Za-z]+', name) if p)


def cname(name):
    c = camel(name)
    return 'k' + c


def unescape(text):
    return text.replace('&lt;', '<').replace('&gt;', '>').replace('&amp;', '&')


section = None
absolute, engine, genxml = [], [], []
for line in md.splitlines():
    if line.startswith('## '):
        section = line[3:].strip()
        continue
    if not line.startswith('| `'):
        continue
    cells = [c.strip() for c in line.strip()[1:-1].split(' | ')]
    if section in ABSOLUTE or section == ENGINE:
        assert len(cells) == 5, line
        name = cells[0].strip('`')
        (absolute if section in ABSOLUTE else engine).append((section, name, cells[1], cells[2] == 'MCR', cells[3], cells[4]))
    elif section == GENXML:
        assert len(cells) == 5, line
        genxml.append((cells[0].strip('`'), cells[1], int(cells[2]), cells[3], cells[4]))
    else:
        sys.exit('row in an unknown section: %s' % section)

assert len(absolute) + len(engine) > 280, (len(absolute), len(engine))
assert len(genxml) > 40, len(genxml)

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

out = [LICENSE, '',
       '// The GT, engine, interrupt, PCODE, MCHBAR and OA registers of Gen11 (Ice Lake, Elkhart Lake, Jasper Lake), generated from',
       '// docs/Hardware/Intel/Gen11IceLake.Registers.md by generate_registers.py beside this file. Do not edit: change the document and',
       '// generate again.',
       '//',
       '// reg::     registers at a fixed offset from BAR 0 (k<Name>), parameterised ones as functions (<name>(n)), and kRegisterTable with the',
       '//           companion\'s MCR flag and forcewake domain of every fixed register;',
       '// ring::    per-engine registers, offsets relative to the engine base (the RING_ prefix dropped);',
       '// field::   the plain fields of the i915 headers (bit n, bits hi:lo as RegisterField; masks and values as constants);',
       '// genxml::  the registers Mesa\'s genxml database describes field by field (k<Register>_<Field>).',
       '// Fields given as formulas or as "value v in MASK" are left out; the unit spells those out where it uses them.',
       '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
       'namespace hardware::intel_icl {', '', 'using RegisterField = driver::RegisterField;', '',
       '// The forcewake column of the companion: the domain that must be awake to access a register on Gen11.',
       'enum class FwDomain : uint8_t { kNone, kRender, kGt, kVd0, kVd2, kVe0, kEngine };', '',
       'struct RegisterInfo {', '  uint32_t offset;', '  bool mcr;', '  FwDomain domain;', '  const char* name;', '};', '']

seen_consts = {}
fields_out = []
field_seen = {}
field_conflicts = 0
skipped_fields = 0
table = []


def parse_offset(text):
    text = unescape(text)
    m = re.fullmatch(r'0x([0-9a-fA-F]+)', text)
    if m:
        return int(m.group(1), 16), None
    return None, text


def emit_fields(fields_text):
    global field_conflicts, skipped_fields
    if not fields_text:
        return
    for item in fields_text.split('<br>'):
        m = re.fullmatch(r'`(\w+)` = (.*)', item.strip())
        if not m:
            assert re.fullmatch(r'`\w+\([\w, ]+\)` = .*', item.strip()), item   # a field with parameters: a formula
            skipped_fields += 1
            continue
        name, value = m.group(1), unescape(m.group(2)).strip()
        mb = re.fullmatch(r'bit (\d+)', value)
        mr = re.fullmatch(r'bits (\d+):(\d+)', value)
        mn = re.fullmatch(r'(0x[0-9a-fA-F]+|\d+)', value)
        if mb:
            decl = 'inline constexpr RegisterField %s{%d, 1};' % (cname(name), int(mb.group(1)))
        elif mr:
            hi, lo = int(mr.group(1)), int(mr.group(2))
            assert hi >= lo, item
            decl = 'inline constexpr RegisterField %s{%d, %d};' % (cname(name), lo, hi - lo + 1)
        elif mn:
            v = int(mn.group(1), 0)
            assert v < (1 << 32), item
            decl = 'inline constexpr uint32_t %s = 0x%X;' % (cname(name), v)
        else:
            skipped_fields += 1
            continue
        key = cname(name)
        if key in field_seen:
            if field_seen[key] != decl:
                field_conflicts += 1
            continue
        field_seen[key] = decl
        fields_out.append(decl)


out.append('namespace reg {')
last_section = None
for sec, name, offset, mcr, fw, fields in absolute:
    if sec != last_section:
        out.append('// --- ' + sec)
        last_section = sec
    value, formula = parse_offset(offset)
    m = re.fullmatch(r'(\w+)\((\w+)\)', name)
    if value is not None:
        assert '(' not in name, name
        key = cname(name)
        if key in seen_consts:
            assert seen_consts[key] == value, name
            continue
        seen_consts[key] = value
        out.append('inline constexpr uint32_t %s = 0x%X;' % (key, value))
        assert fw in DOMAINS, (name, fw)
        table.append((value, mcr, DOMAINS[fw], name))
    else:
        assert m, (name, offset)
        fn, param = snake(m.group(1)), m.group(2)
        body = formula
        assert re.fullmatch(r'[0-9a-fA-Fx+*/%() \w]+', body), body
        used = set(re.findall(r'\(([a-z]+)\)', body))
        assert used <= {param}, (name, body)
        out.append('constexpr uint32_t %s(uint32_t %s) { return %s; }' % (fn, param, body))
    emit_fields(fields)
out.append('}  // namespace reg')
out.append('')

out.append('namespace ring {')
ring_seen = {}
for sec, name, offset, mcr, fw, fields in engine:
    m = re.fullmatch(r'(\w+)\(base(?:, ?(\w+))?\)', name)
    assert m, name
    base = m.group(1)
    if base.startswith('RING_'):
        base = base[5:]
    text = unescape(offset)
    expr = text.replace('((base) + ', '(').replace('(base) + ', '')
    assert 'base' not in expr, (name, offset)
    param = m.group(2)
    if param is None:
        mm = re.search(r'\((\w+)\)', expr)
        if mm and not re.fullmatch(r'0x[0-9a-fA-F]+', mm.group(1)):
            param = mm.group(1)
    if param:
        fn = snake(base)
        if fn in ring_seen:
            continue
        ring_seen[fn] = True
        out.append('constexpr uint32_t %s(uint32_t %s) { return %s; }' % (fn, param, expr))
    else:
        value = eval(expr, {'__builtins__': {}})
        key = cname(base)
        if key in ring_seen:
            assert ring_seen[key] == value, name
            continue
        ring_seen[key] = value
        out.append('inline constexpr uint32_t %s = 0x%X;' % (key, value))
    emit_fields(fields)
out.append('}  // namespace ring')
out.append('')

out.append('namespace field {')
out += fields_out
out.append('}  // namespace field')
out.append('')

out.append('namespace genxml {')
gx_seen = set()
for name, offset, length, origin, fields in genxml:
    value = int(offset, 16)
    key = cname(name)
    if key in gx_seen:
        continue
    gx_seen.add(key)
    out.append('inline constexpr uint32_t %s = 0x%X;   // %d dword(s), %s' % (key, value, length, origin))
    for item in fields.split('<br>'):
        mf = re.fullmatch(r'DW(\d+)\[(\d+):(\d+)\] (.*)', unescape(item.strip()))
        assert mf, item
        dw, hi, lo, rest = int(mf.group(1)), int(mf.group(2)), int(mf.group(3)), mf.group(4)
        fname = re.split(r' \(| \{', rest)[0]
        if dw != 0 or hi - lo + 1 >= 32:
            continue
        fk = key + '_' + camel(fname)
        out.append('inline constexpr RegisterField %s{%d, %d};' % (fk, lo, hi - lo + 1))
out.append('}  // namespace genxml')
out.append('')

out.append('namespace reg {')
out.append('// Every fixed-offset register of the companion with its MCR flag and forcewake domain, in the companion\'s order.')
out.append('inline constexpr RegisterInfo kRegisterTable[] = {')
for value, mcr, dom, name in table:
    out.append('    {0x%X, %s, FwDomain::%s, "%s"},' % (value, 'true' if mcr else 'false', dom, name))
out.append('};')
out.append('inline constexpr uint32_t kRegisterTableCount = %d;' % len(table))
out.append('}  // namespace reg')
out.append('')
out.append('}  // namespace hardware::intel_icl')
out.append('')

dst = os.path.join(root, 'IntelIclRegisters.hpp')
open(dst, 'w', encoding='utf-8').write('\n'.join(out))
print('IntelIclRegisters.hpp: %d fixed registers, %d engine registers, %d genxml registers, %d fields (%d formulas left out, %d '
      'duplicate names with another value left out)' % (len(table), len(ring_seen), len(gx_seen), len(fields_out), skipped_fields,
                                                       field_conflicts))

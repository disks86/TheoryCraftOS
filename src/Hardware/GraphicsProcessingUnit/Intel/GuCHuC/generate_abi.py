#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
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
# Writes IntelUcAbi.hpp (from docs/Hardware/Intel/GuCHuC.Abi.md) and IntelUcRegisters.hpp (from the register tables of sections 5.1 to 5.4 of
# docs/Hardware/Intel/GuCHuC.md) beside this file, so that the constants cannot drift from the documents. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/GuCHuC/generate_abi.py
# Change the documents and generate again; do not edit the two headers.
import os
import re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
abi_md = open(os.path.join(repo, 'docs/Hardware/Intel/GuCHuC.Abi.md'), encoding='utf-8').read()
main_md = open(os.path.join(repo, 'docs/Hardware/Intel/GuCHuC.md'), encoding='utf-8').read()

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
    name = re.sub(r'[^A-Za-z0-9_]', '_', name)
    out = ''.join(part[:1].upper() + part[1:].lower() for part in name.split('_') if part)
    return out if not out[:1].isdigit() else 'N' + out


def sections(md, level):
    """Splits a markdown text into {heading: body} at the given heading level."""
    result = {}
    current = None
    marker = '#' * level + ' '
    for line in md.splitlines():
        if line.startswith(marker):
            current = line[len(marker):].strip()
            result[current] = []
        elif current is not None:
            if line.startswith('#'):
                current = None
                continue
            result[current].append(line)
    return result


def table_rows(lines):
    rows = []
    for line in lines:
        if not line.startswith('|') or set(line.replace('|', '').strip()) <= set('-: '):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if cells and cells[0] in ('Value', 'Key', 'Id', 'Offset'):
            continue
        rows.append(cells)
    return rows


def code(cell):
    m = re.search(r'`([^`]+)`', cell)
    return m.group(1) if m else cell


# ------------------------------------------------------------------------------------------------------------------- IntelUcAbi.hpp
sec2 = sections(abi_md, 2)
sec3 = sections(abi_md, 3)


def find(secs, prefix):
    for k, v in secs.items():
        if k.startswith(prefix):
            return v
    raise SystemExit('missing section ' + prefix)


groups = []   # (prefix, type, lookup function or None, [(value, name, comment)])


def simple(lines, prefix, ctype, lookup, strip=None, expect=None):
    seen = set()
    entries = []
    for cells in table_rows(lines):
        value = int(code(cells[0]), 16)
        name = code(cells[1])
        comment = ''
        if strip and name.startswith(strip):
            name = name[len(strip):]
        extra = cells[1].replace('`' + code(cells[1]) + '`', '').strip()
        if extra:
            comment = extra.strip('() ')
        key = pascal(name)
        assert key not in seen, key
        seen.add(key)
        entries.append((value, name, key, comment))
    if expect is not None:
        assert len(entries) == expect, (prefix, len(entries))
    groups.append((prefix, ctype, lookup, entries))


simple(find(sec2, '1. GuC action'), 'kAction', 'uint16_t', 'action_name', expect=81)
simple(find(sec2, '2. GuC response'), 'kError', 'uint16_t', 'error_name', expect=45)
simple(find(sec2, '3. GuC load'), 'kLoad', 'uint8_t', 'load_status_name', expect=23)
simple(find(sec2, '4. Boot ROM'), 'kBootRom', 'uint8_t', 'boot_rom_status_name', expect=12)
simple(find(sec3, 'Parameters'), 'kSlpcParam', 'uint8_t', 'slpc_parameter_name', expect=30)
simple(find(sec3, 'Events'), 'kSlpcEvent', 'uint8_t', 'slpc_event_name', expect=8)
simple(find(sec3, 'Global state'), 'kSlpcState', 'uint8_t', 'slpc_state_name', expect=6)
simple(find(sec3, 'GuC RC mode'), 'kSlpcRcMode', 'uint8_t', None, expect=4)
simple(find(sec3, 'Media ratio'), 'kSlpcMediaRatio', 'uint8_t', None, expect=3)
simple(find(sec3, '`guc_lic_type`'), 'kLic', 'uint16_t', None, strip='GUC_LIC_TYPE_', expect=5)
simple(find(sec3, '`guc_lfd_type`'), 'kLfd', 'uint16_t', None, strip='GUC_LFD_TYPE_', expect=22)
simple(find(sec3, '`guc_lfd_os_type`'), 'kLfdOs', 'uint16_t', None, strip='GUC_LFD_OS_TYPE_', expect=4)
simple(find(sec2, '8. Hardware configuration'), 'kHwconfig', 'uint16_t', 'hwconfig_key_name', expect=83)
simple(find(sec3, 'Memory type'), 'kHwconfig', 'uint8_t', None, expect=5)
simple(find(sec3, 'Cache type'), 'kHwconfig', 'uint8_t', None, expect=3)
simple(find(sec2, '9. SR-IOV'), 'kSriov', 'uint16_t', None, expect=58)

# KLV keys carry a length column.
klvs = []
for cells in table_rows(find(sec2, '5. KLV keys')):
    key = int(code(cells[0]), 16)
    length = cells[1]
    length_value = int(length) if length.isdigit() else -1
    name = code(cells[2])
    klvs.append((key, name, length_value))
assert len(klvs) == 60, len(klvs)

out = [LICENSE, '',
       '// The constant lists of the GuC, HuC and GSC interface: every row of docs/Hardware/Intel/GuCHuC.Abi.md. Generated from that document by',
       '// generate_abi.py beside this file, so that the two cannot drift: change the document and generate again; do not edit this file.',
       '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_uc::abi {', '',
       'struct ConstantName {', '  uint32_t value;', '  const char* name;', '};', '']
titles = {'kAction': 'GuC action codes (HXG ACTION field)', 'kError': 'Response error codes (RESPONSE_FAILURE ERROR field)',
          'kLoad': 'GuC load status (GUC_STATUS bits 15:8)', 'kBootRom': 'Boot ROM status (GUC_STATUS bits 7:1)',
          'kSlpcParam': 'SLPC parameter ids', 'kSlpcEvent': 'SLPC events', 'kSlpcState': 'SLPC global state', 'kSlpcRcMode': 'PWRGATE_RC_MODE values',
          'kSlpcMediaRatio': 'MEDIA_FF_RATIO_MODE values', 'kLic': 'Log init config types', 'kLfd': 'Log format descriptor types',
          'kLfdOs': 'Log format descriptor OS types', 'kHwconfig': 'Hardware configuration table keys and values', 'kSriov': 'SR-IOV and relay constants'}
for prefix, ctype, lookup, entries in groups:
    out.append('// --- ' + titles[prefix])
    for value, name, key, comment in entries:
        line = 'inline constexpr %s %s%s = 0x%X;' % (ctype, prefix, key, value)
        if comment:
            line += '   // ' + comment
        out.append(line)
    if lookup:
        table = 'k' + pascal(lookup.replace('_name', '')) + 'Names'
        out.append('inline constexpr ConstantName %s[] = {' % table)
        for value, name, key, comment in entries:
            out.append('    {0x%X, "%s"},' % (value, name))
        out.append('};')
    out.append('')
out.append('// --- KLV keys (header dword: key in bits 31:16, value length in dwords in bits 15:0). kKlvLength*: -1 where the length varies or is')
out.append('// given in the main document.')
seen = set()
for key, name, length in klvs:
    n = pascal(name)
    assert n not in seen, n
    seen.add(n)
    out.append('inline constexpr uint16_t kKlv%s = 0x%04X;' % (n, key))
    out.append('inline constexpr int32_t kKlvLength%s = %d;' % (n, length))
out.append('inline constexpr uint16_t kKlvReservedFirst = 0xF000, kKlvReservedLast = 0xF3FF;')
out.append('')
out.append('// The name of a value, or nullptr when the document lists none.')
out.append('constexpr const char* constant_name(const ConstantName* table, uint32_t count, uint32_t value) {')
out.append('  for (uint32_t i = 0; i < count; ++i)')
out.append('    if (table[i].value == value) return table[i].name;')
out.append('  return nullptr;')
out.append('}')
for prefix, ctype, lookup, entries in groups:
    if lookup:
        table = 'k' + pascal(lookup.replace('_name', '')) + 'Names'
        out.append('constexpr const char* %s(uint32_t value) { return constant_name(%s, sizeof(%s) / sizeof(%s[0]), value); }' % (lookup, table, table, table))
out += ['', '}  // namespace hardware::intel_uc::abi', '']
open(os.path.join(here, 'IntelUcAbi.hpp'), 'w', encoding='utf-8').write('\n'.join(out))

# ------------------------------------------------------------------------------------------------------------------- IntelUcRegisters.hpp
reg_sections = sections(main_md, 3)
register_tables = ['5.1 GuC shim', '5.2 Doorbells and TLB', '5.3 GSC', '5.4 Interrupt and reset registers used']
registers = []   # (name, kind, base, stride, count, fields, section, heci_relative)
for title in register_tables:
    for cells in table_rows(reg_sections[title]):
        offset_cell, name_cell = cells[0], cells[1]
        fields_cell = cells[-1]
        names = re.findall(r'`([A-Z0-9_]+(?:\([a-z]\))?(?:/[A-Z]+)?)`', name_cell)
        name = names[0]
        offsets = re.findall(r'`((?:base \+ )?0x[0-9a-fA-F]+(?: \+ \d+[a-z])?)`', offset_cell)
        heci = offsets[0].startswith('base + ')
        def parse(text):
            text = text.replace('base + ', '')
            m = re.match(r'(0x[0-9a-fA-F]+)(?: \+ (\d+)([a-z]))?$', text)
            return int(m.group(1), 16), (int(m.group(2)) if m.group(2) else 0), m.group(3)
        count_m = re.search(r'[a-z] = 0\.\.(\d+)', offset_cell + ' ' + name_cell)
        fields = []
        seen_fields = set()
        for m in re.finditer(r'(?<![\w:])(\d+)(?::(\d+))? `([A-Z0-9_]+)`', fields_cell):
            hi = int(m.group(1)); lo = int(m.group(2)) if m.group(2) else hi
            if m.group(2):
                hi, lo = max(hi, lo), min(hi, lo)
            fname = m.group(3)
            if fname in seen_fields or hi > 31:
                continue
            seen_fields.add(fname)
            fields.append((fname, lo, hi - lo + 1))
        if len(offsets) == 2 and len(names) == 2:              # `HECI_FWSTS3`, `HECI_FWSTS4`
            for o, n in zip(offsets, names):
                base, stride, var = parse(o)
                registers.append((n, 'single', base, 0, 0, [], title, heci))
            continue
        if len(offsets) == 2 and '/' in name:                    # `GUC_PMTIMESTAMP_LO/HI`
            stem, suffixes = name.split('/')[0].rsplit('_', 1)[0], [name.split('/')[0].rsplit('_', 1)[1], name.split('/')[1]]
            for o, s in zip(offsets, suffixes):
                base, stride, var = parse(o)
                registers.append((stem + '_' + s, 'single', base, 0, 0, [], title, heci))
            continue
        base, stride, var = parse(offsets[0])
        clean = re.sub(r'\([a-z]\)$', '', name)
        if stride:
            count = int(count_m.group(1)) + 1 if count_m else 0
            registers.append((clean, 'indexed', base, stride, count, fields, title, heci))
        else:
            registers.append((clean, 'single', base, 0, 0, fields, title, heci))
assert len(registers) == 61, len(registers)

out = [LICENSE, '',
       '// The registers of the GuC shim, the doorbells and TLB controls, the GSC HECI blocks and the interrupt and reset registers the GuC code uses:',
       '// every row of the register tables in sections 5.1 to 5.4 of docs/Hardware/Intel/GuCHuC.md, with every field the document names. Generated',
       '// from that document by generate_abi.py beside this file, so that the two cannot drift: change the document and generate again; do not edit',
       '// this file.',
       '//',
       '// Offsets are bytes from the GT\'s MMIO base (add 0x380000 for a standalone media GT: GuCHuC.md 4). The HECI registers (kHeci*) are offsets',
       '// from a HECI block\'s base (GuCHuC.md 5.3: 0x116000/0x117000 on Meteor Lake and later, ...). An indexed register is a function of its index;',
       '// k<Name>Count is the number of instances where the document gives it (0: it does not).',
       '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
       'namespace hardware::intel_uc::reg {', '', 'using Field = driver::RegisterField;', '']
current = None
for name, kind, base, stride, count, fields, section, heci in registers:
    if section != current:
        out.append('// --- ' + section)
        current = section
    n = ('Heci' + pascal(name[len('HECI_'):]) if heci and name.startswith('HECI_') else pascal(name))
    if kind == 'single':
        out.append('inline constexpr uint32_t k%s = 0x%X;' % (n, base))
    else:
        out.append('constexpr uint32_t k%s(uint32_t index) { return 0x%Xu + %du * index; }' % (n, base, stride))
        out.append('inline constexpr uint32_t k%sCount = %d;' % (n, count))
    for fname, shift, bits in fields:
        out.append('inline constexpr Field k%s_%s{%d, %d};' % (n, pascal(fname), shift, bits))
out += ['', '}  // namespace hardware::intel_uc::reg', '']
open(os.path.join(here, 'IntelUcRegisters.hpp'), 'w', encoding='utf-8').write('\n'.join(out))
print('IntelUcAbi.hpp: %d constants, %d KLV keys; IntelUcRegisters.hpp: %d registers' % (sum(len(g[3]) for g in groups), len(klvs), len(registers)))

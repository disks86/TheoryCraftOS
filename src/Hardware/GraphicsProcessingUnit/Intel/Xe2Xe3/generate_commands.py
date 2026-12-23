#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI x86_64 operating system.
# Copyright (C) 2026 Christopher Schaefer
#
# This program is free software: you can redistribute it and/or modify it under the terms of the GNU Affero General Public License as
# published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version. See
# <https://www.gnu.org/licenses/>.
#
# Writes IntelXe2CommandTables.hpp from docs/Hardware/Intel/Xe2Xe3.Commands.md. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/generate_commands.py
#
# Each packet row becomes a namespace `pkt_<name>` inside `cmd::xe2`, `cmd::xe3` or `cmd::xe3p` (the tables of the companion: the
# complete Xe2 set, then the packets Xe3 and Xe3P add or redefine) with
#   kDw0      the DW0 opcode bits of the companion (every other field zero)
#   kHeader   kDw0 with the DWord Length field at its default (the first dword of a fixed-length packet as emitted)
#   kLength   the total length in dwords (0: variable), kBias
#   kField    a CmdField {dword, shift, bits} for each field (a field wider than the rest of its dword continues into the next ones)
#   kFieldValue  each named value of a field (the raw value, not shifted)
# A repeated group is not expanded; its start and stride are given as kGroupDword and kGroupBits with the group's fields relative to it.
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
SOURCE = os.path.join(REPO, 'docs/Hardware/Intel/Xe2Xe3.Commands.md')
TARGET = os.path.join(HERE, 'IntelXe2CommandTables.hpp')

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

def fail(message):
    sys.stderr.write('generate_commands.py: ' + message + '\n')
    sys.exit(1)


def pascal(text):
    words = re.findall(r'[A-Za-z0-9]+', text)
    out = ''.join(w[:1].upper() + w[1:].lower() for w in words)
    if not out:
        out = 'Unnamed'
    if out[0].isdigit():
        out = 'N' + out
    return out


def snake(text):
    s = re.sub(r'[^A-Za-z0-9]+', '_', text).strip('_').lower()
    return s


FIELD = re.compile(r'^dw(\d+)\[(\d+):(\d+)\]\s+(.*?)\s*(\((.*)\))?\s*(=\s*(-?\w+))?$')


def parse_field(text):
    m = FIELD.match(text.strip())
    if not m:
        return None
    dw, high, low, name, _, typ, _, default = m.groups()
    dw, high, low = int(dw), int(high), int(low)
    if high < low:
        fail('field %r: high below low' % text)
    values = []
    if typ and ':' in typ:
        kind, rest = typ.split(':', 1)
        for item in rest.split(','):
            item = item.strip()
            vm = re.match(r'^(-?\d+)=(.+)$', item)
            if vm:
                values.append((int(vm.group(1)), vm.group(2).strip()))
    return {'dw': dw + low // 32, 'shift': low % 32, 'bits': high - low + 1, 'name': name.strip(), 'values': values,
            'default': default}


def parse_rows(lines, start, end):
    rows = []
    for line in lines[start:end]:
        if not line.startswith('| ') or line.startswith('| Command') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if len(cells) < 7:
            fail('short row: ' + line[:80])
        name, dw0, length, bias, engines, defined, fields = cells[:7]
        rows.append({'name': name, 'dw0': int(dw0, 16), 'length': 0 if length == 'var' else int(length), 'bias': int(bias),
                     'engines': engines, 'defined': defined, 'fields': fields})
    return rows


def emit_packet(out, row):
    ns = 'pkt_' + snake(row['name'])
    out.append('namespace %s {   // %s (%s; %s)' % (ns, row['name'], row['engines'] or 'every engine', row['defined']))
    used = {'kDw0': True, 'kHeader': True, 'kLength': True, 'kBias': True}   # the packet's own constants keep their names
    header = row['dw0']
    group_lines = []
    parts = row['fields'].split('<br>')
    for part in parts:
        part = part.strip()
        if not part:
            continue
        gm = re.match(r'^group x(\d+) at dw(\d+), (\d+) bits each \{(.*)\}$', part)
        if gm:
            tag = 'Group' if not group_lines else 'Group%d' % (len(group_lines) // 2 + 1)
            group_lines.append(('k%sDword' % tag, int(gm.group(2))))
            group_lines.append(('k%sBits' % tag, int(gm.group(3))))
            for sub in gm.group(4).split(';'):
                f = parse_field(sub)
                if f:
                    emit_field(out, f, used, tag)
            continue
        f = parse_field(part)
        if not f:
            fail('%s: cannot read field %r' % (row['name'], part))
        if f['dw'] == 0 and f['default'] is not None and re.match(r'^(DWord )?Length$', f['name']) and re.match(r'^\d+$', f['default']):
            header |= (int(f['default']) & ((1 << f['bits']) - 1)) << f['shift']
        emit_field(out, f, used, '')
    out.append('inline constexpr uint32_t kDw0 = 0x%08X;' % row['dw0'])
    out.append('inline constexpr uint32_t kHeader = 0x%08X;' % header)
    out.append('inline constexpr uint32_t kLength = %d;' % row['length'])
    out.append('inline constexpr uint32_t kBias = %d;' % row['bias'])
    for name, value in group_lines:
        out.append('inline constexpr uint32_t %s = %d;' % (name, value))
    out.append('}  // namespace ' + ns)


def emit_field(out, f, used, prefix):
    base = 'k' + prefix + pascal(f['name'])
    name = base
    if name in used:
        name = '%sDw%d' % (base, f['dw'])
        n = 2
        while name in used:
            name = '%sDw%d_%d' % (base, f['dw'], n)
            n += 1
    used[name] = True
    out.append('inline constexpr CmdField %s{%d, %d, %d};' % (name, f['dw'], f['shift'], f['bits']))
    seen = set()
    for value, label in f['values']:
        vname = name + pascal(label)
        if vname in used or vname in seen:
            continue
        seen.add(vname)
        used[vname] = True
        out.append('inline constexpr uint32_t %s = %d;' % (vname, value & 0xFFFFFFFF))


def main():
    with open(SOURCE, encoding='utf-8') as f:
        lines = f.read().split('\n')
    heads = [i for i, line in enumerate(lines) if line.startswith('## ')]
    sections = {}
    for k, i in enumerate(heads):
        end = heads[k + 1] if k + 1 < len(heads) else len(lines)
        title = lines[i]
        if title.startswith('## Xe2 command packets'):
            sections['xe2'] = parse_rows(lines, i, end)
        elif title.startswith('## Xe3 command packets'):
            sections['xe3'] = parse_rows(lines, i, end)
        elif title.startswith('## Xe3P command packets'):
            sections['xe3p'] = parse_rows(lines, i, end)
    for key in ('xe2', 'xe3', 'xe3p'):
        if not sections.get(key):
            fail('table for %s not found' % key)
    out = [LICENSE, '',
           '// The command packets of docs/Hardware/Intel/Xe2Xe3.Commands.md (Mesa\'s genxml for Xe2, Xe3, Xe3P). Generated by',
           '// generate_commands.py beside this file: change the document and generate again; do not edit this file.',
           '//',
           '// %d Xe2 packets; %d Xe3 and %d Xe3P packets that differ (a packet absent from xe3/xe3p is the Xe2 one).' % (
               len(sections['xe2']), len(sections['xe3']), len(sections['xe3p'])),
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_xe2::cmd {', '',
           '// A field of a packet: `bits` bits from bit `shift` of dword `dw` on (continuing into the next dwords when wider).',
           'struct CmdField {', '  uint8_t dw;', '  uint8_t shift;', '  uint16_t bits;', '};', '']
    for key in ('xe2', 'xe3', 'xe3p'):
        out.append('namespace %s {' % key)
        names = set()
        for row in sections[key]:
            if row['name'] in names:
                fail('%s: %s listed twice' % (key, row['name']))
            names.add(row['name'])
            emit_packet(out, row)
        out.append('}  // namespace %s' % key)
        out.append('')
    out += ['}  // namespace hardware::intel_xe2::cmd', '']
    with open(TARGET, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out))
    print('wrote %s: %d + %d + %d packets' % (os.path.relpath(TARGET, REPO), len(sections['xe2']), len(sections['xe3']), len(sections['xe3p'])))


if __name__ == '__main__':
    main()

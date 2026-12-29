#!/usr/bin/env python3
# Writes the generated headers of the NvMaxwell unit from the companion files of docs/Hardware/Nvidia/MaxwellPascal.md:
#   NvMaxwellPciIds.hpp   the four product-name tables (nouveau, nouveau by subsystem, NVIDIA, NVIDIA by subsystem)  (MaxwellPascal.PciIds.md)
#   NvMaxwellGrLists.hpp  the GM107/GM108 PGRAPH init, context, bundle and method-default lists                        (MaxwellPascal.GrInit.md)
#   NvMaxwellKinds.hpp    the two memory kind tables (GM107/GM108, and GM200 onwards)                                   (MaxwellPascal.KindTables.md)
#   NvMaxwellMethods.hpp  every method of the 3D, compute, copy and channel classes, with its fields and named values
#                         (MaxwellPascal.Methods3D.md, MaxwellPascal.MethodsOther.md)
#   NvMaxwellDescriptors.hpp  the QMD 1.7 / 2.1, TIC (five header layouts, Maxwell and Pascal) and TSC field tables (MaxwellPascal.Descriptors.md)
# Run from anywhere:  python3 src/Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/generate_tables.py
# The script checks what it reads against the counts the companions state (147 + 162 NVIDIA entries, "Writes in this pack: N"), so a table
# that was edited by hand without its count fails here instead of producing a wrong header.
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
PCI_IDS = os.path.join(REPO, 'docs/Hardware/Nvidia/MaxwellPascal.PciIds.md')
GR_INIT = os.path.join(REPO, 'docs/Hardware/Nvidia/MaxwellPascal.GrInit.md')
KIND_TABLES = os.path.join(REPO, 'docs/Hardware/Nvidia/MaxwellPascal.KindTables.md')
METHODS_3D = os.path.join(REPO, 'docs/Hardware/Nvidia/MaxwellPascal.Methods3D.md')
METHODS_OTHER = os.path.join(REPO, 'docs/Hardware/Nvidia/MaxwellPascal.MethodsOther.md')
DESCRIPTORS = os.path.join(REPO, 'docs/Hardware/Nvidia/MaxwellPascal.Descriptors.md')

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

CHIPS = ('GM107', 'GM108', 'GM200', 'GM204', 'GM206', 'GM20B', 'GP100', 'GP102', 'GP104', 'GP106', 'GP107', 'GP108', 'GP10B')


def fail(message):
    sys.stderr.write('generate_tables.py: ' + message + '\n')
    sys.exit(1)


def read(path):
    with open(path, encoding='utf-8') as handle:
        return handle.read()


def cells(line):
    return [c.strip() for c in line.strip().strip('|').split('|')]


def tables(lines):
    """Every markdown table in `lines` as (header cells, [row cells], index of the header line)."""
    out = []
    i = 0
    while i < len(lines):
        if lines[i].startswith('|') and i + 1 < len(lines) and re.match(r'^\|(\s*-+\s*\|)+\s*$', lines[i + 1]):
            header = cells(lines[i])
            rows = []
            j = i + 2
            while j < len(lines) and lines[j].startswith('|'):
                rows.append(cells(lines[j]))
                j += 1
            out.append((header, rows, i))
            i = j
        else:
            i += 1
    return out


def hex_value(text, bits, where):
    if not re.match(r'^0x[0-9a-fA-F]+$', text):
        fail('%s: not a hexadecimal value: %r' % (where, text))
    value = int(text, 16)
    if value >= 1 << bits:
        fail('%s: %s does not fit %d bits' % (where, text, bits))
    return value


def c_string(text):
    if '"' in text or '\\' in text:
        fail('unexpected character in name %r' % text)
    return '"' + text + '"'


def chip_of(text, where):
    """The chip column: a die name, optionally followed by a note in parentheses."""
    match = re.match(r'^(GM\d{3}|GM20B|GP\d{3}|GP10B)\b', text)
    if not match or match.group(1) not in CHIPS:
        fail('%s: unknown chip %r' % (where, text))
    return match.group(1)


# ---- PCI IDs ----------------------------------------------------------------------------------------------------------------------

def pci_ids():
    lines = read(PCI_IDS).splitlines()
    found = tables(lines)
    base = [t for t in found if t[0] == ['Device ID', 'Product name', 'Chip']]
    subsystem = [t for t in found if t[0] == ['Device ID', 'Subsystem vendor', 'Subsystem device', 'Product name']]
    if len(base) != 2 or len(subsystem) != 2:
        fail('PciIds: expected two name tables and two subsystem tables, found %d and %d' % (len(base), len(subsystem)))
    out = {}
    for label, table in (('nouveau', base[0]), ('nvidia', base[1])):
        entries = []
        seen = set()
        for row in table[1]:
            where = 'PciIds %s 0x%s' % (label, row[0])
            device = hex_value(row[0], 16, where)
            if device in seen:
                fail(where + ': device listed twice')
            seen.add(device)
            if not 0x1340 <= device <= 0x1d7f:
                fail(where + ': outside the Maxwell/Pascal range 0x1340..0x1d7f')
            entries.append((device, row[1], chip_of(row[2], where)))
        if [e[0] for e in entries] != sorted(e[0] for e in entries):
            fail('PciIds %s: device IDs not in ascending order' % label)
        out[label] = entries
    for label, table in (('nouveau_subsystem', subsystem[0]), ('nvidia_subsystem', subsystem[1])):
        entries = []
        for row in table[1]:
            where = 'PciIds %s 0x%s' % (label, row[0])
            entries.append((hex_value(row[0], 16, where), hex_value(row[1], 16, where), hex_value(row[2], 16, where), row[3]))
        keys = [(e[0], e[1], e[2]) for e in entries]
        if len(set(keys)) != len(keys):
            fail('PciIds %s: a device/subsystem pair is listed twice' % label)
        out[label] = sorted(entries, key=lambda e: (e[0], e[1], e[2]))   # the companion lists them by name groups
    # The companion states the size of NVIDIA's table for this range.
    if len(out['nvidia']) != 147 or len(out['nvidia_subsystem']) != 162:
        fail('PciIds: NVIDIA table has %d base and %d subsystem entries, the companion says 147 and 162'
             % (len(out['nvidia']), len(out['nvidia_subsystem'])))
    return out


def write_pci_ids(data):
    out = [LICENSE, '',
           '// GENERATED by generate_tables.py from docs/Hardware/Nvidia/MaxwellPascal.PciIds.md. Do not edit by hand.',
           '// The product-name tables of the Maxwell and Pascal device IDs. The die column is what envytools and pci.ids give for the ID; the',
           '// driver identifies the chip from PMC_BOOT_0 and uses these only for the marketing name.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"', '',
           'namespace hardware::nv_maxwell {', '',
           'struct NvMaxwellPciName {', '  uint16_t device;', '  NvMaxwellChipId chip;', '  const char* name;', '};',
           'struct NvMaxwellPciSubsystemName {', '  uint16_t device;', '  uint16_t subsystem_vendor;', '  uint16_t subsystem_device;',
           '  const char* name;', '};', '']
    for label, symbol in (('nouveau', 'kNvMaxwellNouveauNames'), ('nvidia', 'kNvMaxwellNvidiaNames')):
        entries = data[label]
        out.append('// %d entries, ascending by device ID.' % len(entries))
        out.append('inline constexpr NvMaxwellPciName %s[] = {' % symbol)
        for device, name, chip in entries:
            out.append('    {0x%04x, NvMaxwellChipId::%s, %s},' % (device, chip.capitalize(), c_string(name)))
        out.append('};')
        out.append('')
    for label, symbol in (('nouveau_subsystem', 'kNvMaxwellNouveauSubsystemNames'), ('nvidia_subsystem', 'kNvMaxwellNvidiaSubsystemNames')):
        entries = data[label]
        out.append('// %d entries, ascending by device, subsystem vendor, subsystem device.' % len(entries))
        out.append('inline constexpr NvMaxwellPciSubsystemName %s[] = {' % symbol)
        for device, vendor, subdevice, name in entries:
            out.append('    {0x%04x, 0x%04x, 0x%04x, %s},' % (device, vendor, subdevice, c_string(name)))
        out.append('};')
        out.append('')
    out.append('}  // namespace hardware::nv_maxwell')
    return '\n'.join(out) + '\n'


# ---- GR lists ---------------------------------------------------------------------------------------------------------------------

PACKS = (
    # (heading prefix, symbol, kind)
    ('PGRAPH MMIO init', 'kNvMaxwellGm107GrInit', 'mmio'),
    ('Context: HUB registers', 'kNvMaxwellGm107CtxHub', 'mmio'),
    ('Context: GPC registers, first part', 'kNvMaxwellGm107CtxGpc0', 'mmio'),
    ('Context: ZCULL registers', 'kNvMaxwellGm107CtxZcull', 'mmio'),
    ('Context: GPC registers, second part', 'kNvMaxwellGm107CtxGpc1', 'mmio'),
    ('Context: TPC registers', 'kNvMaxwellGm107CtxTpc', 'mmio'),
    ('Context: PPC registers', 'kNvMaxwellGm107CtxPpc', 'mmio'),
    ('Context: bundle (icmd) list', 'kNvMaxwellGm107Bundles', 'bundle'),
    ('Context: class method defaults', 'kNvMaxwellGm107Methods', 'method'),
)
HEADERS = {
    'mmio': ['Register', 'Count', 'Stride', 'Value'],
    'bundle': ['Bundle address', 'Count', 'Step', 'Data'],
    'method': ['Method', 'Count', 'Stride', 'Value'],
}


def gr_lists():
    lines = read(GR_INIT).splitlines()
    starts = [i for i, line in enumerate(lines) if line.startswith('## ')]
    packs = []
    for prefix, symbol, kind in PACKS:
        match = [i for i in starts if lines[i][3:].startswith(prefix)]
        if len(match) != 1:
            fail('GrInit: heading %r found %d times' % (prefix, len(match)))
        begin = match[0]
        end = min([i for i in starts if i > begin] + [len(lines)])
        body = lines[begin + 1:end]
        stated = [re.match(r'^Writes in this pack: (\d+)\.$', line) for line in body]
        stated = [m for m in stated if m]
        if len(stated) != 1:
            fail('GrInit %s: no "Writes in this pack" line' % prefix)
        entries = []
        for header, rows, at in tables(body):
            if header != HEADERS[kind]:
                fail('GrInit %s: unexpected table header %r' % (prefix, header))
            titles = [l for l in body[:at] if l.startswith('### ')]
            if not titles:
                fail('GrInit %s: a table without a list heading' % prefix)
            title = titles[-1][4:]
            group = title.split(',')[0]
            found_class = re.search(r'\(class (0x[0-9a-f]{4})\)', title)
            if kind == 'method' and not found_class:
                fail('GrInit %s: method list without a class: %r' % (prefix, title))
            klass = int(found_class.group(1), 16) if found_class else 0
            for row in rows:
                where = 'GrInit %s %s %s' % (prefix, group, row[0])
                address = hex_value(row[0], 32, where)
                count = int(row[1])
                stride = hex_value(row[2], 16, where)
                value = hex_value(row[3], 32, where)
                if count < 1 or count > 0xffff:
                    fail(where + ': bad count')
                entries.append((address, count, stride, value, klass, group))
        total = sum(e[1] for e in entries)
        if total != int(stated[0].group(1)):
            fail('GrInit %s: %d writes, the companion says %s' % (prefix, total, stated[0].group(1)))
        packs.append((prefix, symbol, kind, entries))
    return packs


def write_gr_lists(packs):
    out = [LICENSE, '',
           '// GENERATED by generate_tables.py from docs/Hardware/Nvidia/MaxwellPascal.GrInit.md. Do not edit by hand.',
           '// The GM107/GM108 PGRAPH lists used with the driver\'s own context-switch firmware (sections 7.9, 7.10, 11.1). Entry i of a row',
           '// writes `value` to `address + i * stride` for i < count. Method entries carry their class; their address is the method byte offset.',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::nv_maxwell {', '',
           'struct NvMaxwellGrListEntry {', '  uint32_t address;', '  uint32_t value;', '  uint16_t count;', '  uint16_t stride;',
           '  uint16_t klass;   // method lists: the class; 0 otherwise', '};', '']
    for prefix, symbol, kind, entries in packs:
        total = sum(e[1] for e in entries)
        out.append('// "%s": %d rows, %d writes.' % (prefix, len(entries), total))
        out.append('inline constexpr NvMaxwellGrListEntry %s[] = {' % symbol)
        group = None
        for address, count, stride, value, klass, name in entries:
            if name != group:
                out.append('    // %s' % name)
                group = name
            out.append('    {0x%06x, 0x%08x, %d, 0x%x, 0x%04x},' % (address, value, count, stride, klass))
        out.append('};')
        out.append('inline constexpr uint32_t %sWrites = %d;' % (symbol, total))
        out.append('')
    out.append('}  // namespace hardware::nv_maxwell')
    return '\n'.join(out) + '\n'


KIND_SECTIONS = (
    ('GM107 and GM108 (Fermi/Kepler kind set)', 'kNvMaxwellKindsGm107'),
    ('GM200, GM204, GM206, GM20B and all Pascal chips', 'kNvMaxwellKindsGm200'),
)


def kind_tables():
    lines = read(KIND_TABLES).splitlines()
    starts = [i for i, line in enumerate(lines) if line.startswith('## ')]
    out = []
    for heading, symbol in KIND_SECTIONS:
        match = [i for i in starts if lines[i][3:] == heading]
        if len(match) != 1:
            fail('KindTables: heading %r found %d times' % (heading, len(match)))
        begin = match[0]
        end = min([i for i in starts if i > begin] + [len(lines)])
        body = lines[begin + 1:end]
        found = tables(body)
        if len(found) != 1:
            fail('KindTables %s: %d tables' % (heading, len(found)))
        header, rows, _ = found[0]
        if header != ['k'] + ['x%X' % i for i in range(16)]:
            fail('KindTables %s: unexpected header %r' % (heading, header))
        if len(rows) != 16:
            fail('KindTables %s: %d rows' % (heading, len(rows)))
        table = []
        for r, row in enumerate(rows):
            if row[0] != '0x%X0' % r and row[0] != '0x%x0' % r:
                fail('KindTables %s: row %r out of order' % (heading, row[0]))
            if len(row) != 17:
                fail('KindTables %s: row %s has %d cells' % (heading, row[0], len(row)))
            for c, cell in enumerate(row[1:]):
                if cell == '--':
                    table.append(0xff)
                elif re.match(r'^[0-9a-f]{2}$', cell):
                    table.append(int(cell, 16))
                else:
                    fail('KindTables %s: bad cell %r at 0x%02x' % (heading, cell, r * 16 + c))
        stated = [re.match(r'^Valid kinds: (\d+), of which compressed: (\d+)\.$', line) for line in body]
        stated = [m for m in stated if m]
        if len(stated) != 1:
            fail('KindTables %s: no "Valid kinds" line' % heading)
        valid = sum(1 for v in table if v != 0xff)
        compressed = sum(1 for k, v in enumerate(table) if v != 0xff and v != k)
        if valid != int(stated[0].group(1)) or compressed != int(stated[0].group(2)):
            fail('KindTables %s: %d valid, %d compressed; the companion says %s, %s' %
                 (heading, valid, compressed, stated[0].group(1), stated[0].group(2)))
        for k, v in enumerate(table):
            if v != 0xff and table[v] != v:
                fail('KindTables %s: kind 0x%02x falls back to 0x%02x, which is not an uncompressed kind' % (heading, k, v))
        out.append((heading, symbol, table, valid, compressed))
    return out


def write_kinds(data):
    out = [LICENSE, '',
           '// GENERATED by generate_tables.py from docs/Hardware/Nvidia/MaxwellPascal.KindTables.md. Do not edit by hand.',
           '// For a PTE kind k (section 9.3): table[k] == 0xff: invalid; table[k] == k: valid, not compressed; otherwise k is compressed and',
           '// table[k] is the uncompressed kind with the same layout, used when no compression tags back the mapping.',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::nv_maxwell {', '',
           'inline constexpr uint8_t kNvMaxwellKindInvalid = 0xff;', '']
    for heading, symbol, table, valid, compressed in data:
        out.append('// %s: %d valid kinds, %d of them compressed.' % (heading, valid, compressed))
        out.append('inline constexpr uint8_t %s[256] = {' % symbol)
        for r in range(16):
            out.append('    ' + ', '.join('0x%02x' % v for v in table[r * 16:r * 16 + 16]) + ',')
        out.append('};')
        out.append('inline constexpr uint32_t %sValid = %d, %sCompressed = %d;' % (symbol, valid, symbol, compressed))
        out.append('')
    out.append('}  // namespace hardware::nv_maxwell')
    return '\n'.join(out) + '\n'


# ---- Class methods ----------------------------------------------------------------------------------------------------------------
#
# A class section is "## NAME (0xNNNN), all methods" (a full list, its count stated as "N methods." or "N definitions.") or
# "## NAME (0xNNNN) compared with BASE" (differences: "#### Added in", "#### Changed in" replace or add by offset, "#### Present in BASE,
# absent from NAME" removes; the result is checked against "Methods in NAME: N"). Offsets are "0xH", "0xH + i*0xS", "0xH + j*0xS" or
# "0xH + i*0xS + j*0xT"; fields are "NAME[hi:lo] {VALUE=v, ...}" separated by "; ". "(format)" rows of the channel class are the GPFIFO
# entry and push-buffer header words: one field each, given as "bits[hi:lo]".

IDENT = re.compile(r'^[A-Za-z_][A-Za-z0-9_]*$')
RESERVED = {'NULL', 'TRUE', 'FALSE', 'EOF', 'DOMAIN', 'OVERFLOW', 'UNDERFLOW', 'MIN', 'MAX', 'ERROR', 'DELETE', 'IN', 'OUT', 'OPTIONAL'}


def identifier(text, where):
    name = text.strip()
    if re.match(r'^[0-9]', name):
        name = 'V' + name
    if not IDENT.match(name):
        fail('%s: not an identifier: %r' % (where, text))
    return name


def number(text, where):
    text = text.strip()
    if re.match(r'^0x[0-9a-fA-F]+$', text):
        return int(text, 16)
    if re.match(r'^[0-9]+$', text):
        return int(text)
    fail('%s: not a number: %r' % (where, text))


def parse_values(text, where):
    out = []
    seen = set()
    if not text.strip():
        return out
    for part in text.split(','):
        if '=' not in part:
            fail('%s: value without "=": %r' % (where, part))
        name, value = part.split('=', 1)
        name = identifier(name, where)
        if name in seen:
            fail('%s: value %s twice' % (where, name))
        seen.add(name)
        out.append((name, number(value, where)))
    return out


def parse_field(text, where):
    # A field may end in a note in parentheses (the hand-checked PASCAL_CHANNEL_GPFIFO_A rows): it is not part of the definition.
    text = re.sub(r'\s*\([^(){}]*\)$', '', text.strip())
    match = re.match(r'^([A-Za-z0-9_]+)\[(\d+):(\d+)\](?:\s*\{(.*)\})?$', text)
    if not match:
        fail('%s: not a field: %r' % (where, text))
    hi, lo = int(match.group(2)), int(match.group(3))
    if hi < lo or hi > 31:
        fail('%s: bad bit range %r' % (where, text))
    values = parse_values(match.group(4) or '', where)
    for name, value in values:
        if value >= 1 << (hi - lo + 1):
            fail('%s: value %s = %d does not fit %s' % (where, name, value, text))
    return (identifier(match.group(1), where), lo, hi, values)


def parse_fields(text, where):
    if text.strip() in ('', '(no fields)'):
        return []
    fields = [parse_field(part, where) for part in text.split(';')]
    names = [f[0] for f in fields]
    if len(set(names)) != len(names):
        fail('%s: a field name twice' % where)
    return fields


def parse_offset(text, where):
    text = text.strip()
    match = re.match(r'^(0x[0-9a-fA-F]+)((?:\s*\+\s*[ij]\*0x[0-9a-fA-F]+)*)$', text)
    if not match:
        fail('%s: not an offset: %r' % (where, text))
    base = int(match.group(1), 16)
    strides = tuple((m.group(1), int(m.group(2), 16)) for m in re.finditer(r'([ij])\*(0x[0-9a-fA-F]+)', match.group(2)))
    if base % 4 != 0 or any(s % 4 != 0 for _, s in strides) or base > 0x7ffc:
        fail('%s: offset not a method address: %r' % (where, text))
    return (base, strides)


def method_rows(rows, header, where):
    out = []
    for row in rows:
        if len(row) != len(header):
            fail('%s: row with %d cells: %r' % (where, len(row), row))
        if row[0] == '(format)':
            name = row[1].split(' ')[0]
            fields = parse_fields(row[2].replace('bits[', name + '['), where) if len(row) > 2 else []
            out.append(('format', identifier(name, where), None, fields))
            continue
        offset = parse_offset(row[0], where)
        fields = parse_fields(row[2], where) if len(row) > 2 else []
        out.append(('method', identifier(row[1], where), offset, fields))
    return out


def method_classes(path):
    lines = read(path).splitlines()
    classes = []
    current = None
    for index, line in enumerate(lines):
        match = re.match(r'^## ([A-Z0-9_]+) \((0x[0-9A-Fa-f]{4})\)(?:, all methods| compared with ([A-Z0-9_]+))$', line)
        if match:
            current = {'name': match.group(1), 'id': int(match.group(2), 16), 'base': match.group(3), 'start': index, 'parts': [],
                       'count': None}
            classes.append(current)
            continue
        if current is None:
            continue
        stated = re.match(r'^(\d+) (?:methods|definitions)\.$', line)
        if stated:
            current['count'] = int(stated.group(1))
        stated = re.match(r'^Methods in ([A-Z0-9_]+): (\d+)\.', line)
        if stated and stated.group(1) == current['name']:
            current['count'] = int(stated.group(2))
        part = re.match(r'^#### (Added in|Changed in|Present in) ', line)
        if part:
            current['parts'].append([part.group(1), index])
    found = tables(lines)
    by_name = {}
    for cls in classes:
        where = '%s %s' % (os.path.basename(path), cls['name'])
        # PASCAL_CHANNEL_GPFIFO_A was written by hand and states no count: its parts are checked one by one instead.
        if cls['count'] is None and cls['base'] is None:
            fail('%s: no stated method count' % where)
        end = min([c['start'] for c in classes if c['start'] > cls['start']] or [len(lines)])
        mine = [t for t in found if cls['start'] < t[2] < end]
        if cls['base'] is None:
            if len(mine) != 1 or mine[0][0][:2] != ['Offset', 'Method']:
                fail('%s: expected one method table' % where)
            methods = method_rows(mine[0][1], mine[0][0], where)
        else:
            if cls['base'] not in by_name:
                fail('%s: base class %s not defined before it' % (where, cls['base']))
            methods = list(by_name[cls['base']]['methods'])
            for kind, at in cls['parts']:
                table = [t for t in mine if t[2] > at][0]
                rows = method_rows(table[1], table[0], where + ' ' + kind)
                if kind == 'Present in':
                    gone = {r[2] for r in rows}
                    names = {r[1] for r in rows}
                    before = len(methods)
                    methods = [m for m in methods if not (m[0] == 'method' and m[2] in gone and m[1] in names)]
                    if before - len(methods) != len(rows):
                        fail('%s: %d removals, %d methods matched' % (where, len(rows), before - len(methods)))
                    continue
                for row in rows:
                    same = [k for k, m in enumerate(methods) if m[0] == 'method' and m[2] == row[2]]
                    if kind == 'Changed in':
                        if len(same) != 1 or methods[same[0]][1] != row[1]:
                            fail('%s: changed method %s not in the base' % (where, row[1]))
                        methods[same[0]] = row
                    else:
                        if same:
                            fail('%s: added method %s already present' % (where, row[1]))
                        methods.append(row)
            methods.sort(key=lambda m: (m[0] != 'method', m[2][0] if m[2] else 0, m[1]))
        if cls['count'] is None:
            cls['count'] = len(methods)
        if len(methods) != cls['count']:
            fail('%s: %d methods, the companion says %d' % (where, len(methods), cls['count']))
        # The channel header defines DMA_IMMD_DATA twice, identically: an identical repeated format row is kept once in the output.
        names = [m[1] for m in methods if m[0] == 'method']
        formats = {}
        for m in methods:
            if m[0] == 'format' and formats.setdefault(m[1], m) != m:
                fail('%s: format %s defined twice, differently' % (where, m[1]))
        if len(set(names)) != len(names):
            dup = sorted(n for n in set(names) if names.count(n) > 1)
            fail('%s: method names twice: %s' % (where, ', '.join(dup)))
        cls['methods'] = methods
        by_name[cls['name']] = cls
    return classes


def member(name, owner):
    """A field or value name as a C++ member of struct `owner`: a trailing underscore for one that a header may define as a macro or
    that equals the struct's own name."""
    return name + '_' if name in RESERVED or name == owner else name


def method_struct(kind, name, offset, fields):
    out = ['struct %s {' % name]
    if kind == 'method':
        base, strides = offset
        if not strides:
            out.append('  static constexpr uint32_t kOffset = 0x%04x;' % base)
        else:
            params = ', '.join('uint32_t %s' % v for v, _ in strides)
            body = ' + '.join(['0x%04xu' % base] + ['%s * 0x%xu' % (v, st) for v, st in strides])
            out.append('  static constexpr uint32_t offset(%s) { return %s; }' % (params, body))
    used = set()
    for field, lo, hi, values in fields:
        fname = member(field, name)
        if fname in used:
            fail('method %s: member %s twice' % (name, fname))
        used.add(fname)
        out.append('  static constexpr Field %s{%d, %d};' % (fname, lo, hi))
        for value_name, value in values:
            vname = member(field + '_' + value_name, name)
            if vname in used:
                fail('method %s: member %s twice' % (name, vname))
            used.add(vname)
            out.append('  static constexpr uint32_t %s = 0x%x;' % (vname, value))
    out.append('};')
    return out


def write_methods(groups):
    out = [LICENSE, '',
           '// GENERATED by generate_tables.py from docs/Hardware/Nvidia/MaxwellPascal.Methods3D.md and MaxwellPascal.MethodsOther.md.',
           '// Do not edit by hand.',
           '// One namespace per class, one struct per method: kOffset (or offset(i[, j]) for an array) is the byte method address inside the',
           '// subchannel (a method header carries it >> 2); each field is a Field (bits lo..hi of the data word) with its named values beside it.',
           '// The classes given as differences in the companions are written out in full here. The channel class adds `format`: the words of',
           '// a GPFIFO entry and of a push-buffer method header. A trailing underscore marks a name that a header may define as a macro',
           '// (NULL, TRUE, FALSE, MIN, MAX, ...) or that equals its method\'s own name.',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::nv_maxwell::methods {', '',
           'struct Field {',
           '  uint8_t lo, hi;',
           '  constexpr uint32_t mask() const { return (hi - lo == 31 ? 0xffffffffu : ((1u << (hi - lo + 1)) - 1)) << lo; }',
           '  // `value` placed in the field (bits above the width are dropped).',
           '  constexpr uint32_t put(uint32_t value) const { return (value << lo) & mask(); }',
           '  constexpr uint32_t get(uint32_t word) const { return (word & mask()) >> lo; }',
           '};', '']
    for cls in groups:
        ns = cls['name'].lower()
        out.append('// %s (0x%04X): %d methods.' % (cls['name'], cls['id'], cls['count']))
        out.append('namespace %s {' % ns)
        out.append('inline constexpr uint32_t kClass = 0x%04x;' % cls['id'])
        out.append('inline constexpr uint32_t kMethodCount = %d;' % cls['count'])
        formats = []
        for m in cls['methods']:
            if m[0] == 'format' and m not in formats:
                formats.append(m)
        for m in cls['methods']:
            if m[0] == 'method':
                out.extend(method_struct(*m))
        if formats:
            out.append('namespace format {')
            for _, name, _, fields in formats:
                for field, lo, hi, values in fields:
                    out.append('inline constexpr Field %s{%d, %d};' % (member(field, ''), lo, hi))
                    for value_name, value in values:
                        out.append('inline constexpr uint32_t %s = 0x%x;' % (member(field + '_' + value_name, ''), value))
            out.append('}  // namespace format')
        out.append('}  // namespace %s' % ns)
        out.append('')
    out.append('}  // namespace hardware::nv_maxwell::methods')
    return '\n'.join(out) + '\n'


# ---- Descriptors ------------------------------------------------------------------------------------------------------------------
#
# QMD and TIC: "### <layout>" with "N fields." and a table "Bits (whole structure) | Dword | Bits in dword | Field | Values"; a TIC layout
# may be followed by "Pascal ... differences for <layout>:" (fields replaced or added by name) and "Fields not present in the Pascal
# header: A, B." (removed). TSC: "### Dword n" tables "Bits | Field | Values", with "Pascal ... adds or changes in dword n:".

def descriptor_rows(header, rows, where, dword=None):
    out = []
    for row in rows:
        if len(row) != len(header):
            fail('%s: row with %d cells: %r' % (where, len(row), row))
        if dword is None:
            whole = re.match(r'^(\d+):(\d+)$', row[0])
            local = re.match(r'^(\d+):(\d+)$', row[2])
            if not whole or not local or not re.match(r'^\d+$', row[1]):
                fail('%s: bad bit columns %r' % (where, row))
            first, last = int(whole.group(2)), int(whole.group(1))
            d, lo, hi = int(row[1]), int(local.group(2)), int(local.group(1))
            if first != d * 32 + lo or last != d * 32 + hi or hi > 31 or lo > hi:
                fail('%s: %s: whole-structure bits %s disagree with dword %d bits %s' % (where, row[3], row[0], d, row[2]))
            name, values = row[3], row[4]
        else:
            local = re.match(r'^(\d+):(\d+)$', row[0])
            if not local:
                fail('%s: bad bit column %r' % (where, row))
            lo, hi = int(local.group(2)), int(local.group(1))
            if hi > 31 or lo > hi:
                fail('%s: bad bits %r' % (where, row))
            first, last = dword * 32 + lo, dword * 32 + hi
            name, values = row[1], row[2]
        parsed = parse_values(values, where + ' ' + name)
        for value_name, value in parsed:
            if value >= 1 << (last - first + 1):
                fail('%s: %s = %d does not fit %s' % (where, value_name, value, name))
        out.append((identifier(name, where), first, last, parsed))
    names = [f[0] for f in out]
    if len(set(names)) != len(names):
        fail('%s: a field twice' % where)
    return out


def descriptor_layouts():
    lines = read(DESCRIPTORS).splitlines()
    found = tables(lines)
    layouts = []
    heads = [(i, l) for i, l in enumerate(lines) if l.startswith('### ') or l.startswith('## ')]
    def section_end(start):
        later = [i for i, _ in heads if i > start]
        return later[0] if later else len(lines)
    for index, line in heads:
        qmd = re.match(r'^### QMD version (\d+)\.(\d+) ', line)
        tic = re.match(r'^### (TEXHEAD_[A-Z0-9]+): ', line)
        if not qmd and not tic:
            continue
        end = section_end(index)
        where = 'Descriptors ' + line[4:]
        stated = [re.match(r'^(\d+) fields\.$', l) for l in lines[index:end]]
        stated = [m for m in stated if m]
        mine = [t for t in found if index < t[2] < end]
        if not stated or not mine:
            fail('%s: no field count or table' % where)
        fields = descriptor_rows(mine[0][0], mine[0][1], where)
        if len(fields) != int(stated[0].group(1)):
            fail('%s: %d fields, the companion says %s' % (where, len(fields), stated[0].group(1)))
        if qmd:
            layouts.append(('qmd_v%s_%s' % (qmd.group(1), qmd.group(2)), line[4:], 64, fields))
            continue
        name = tic.group(1).lower()
        layouts.append((name, line[4:] + ', Maxwell', 8, fields))
        diff = [i for i in range(index, end) if re.match(r'^Pascal .*differences for %s:$' % tic.group(1), lines[i])]
        gone = [l for l in lines[index:end] if l.startswith('Fields not present in the Pascal header: ')]
        if len(diff) != 1 or len(gone) != 1:
            fail('%s: expected one Pascal difference table and one removal line' % where)
        table = [t for t in mine if t[2] > diff[0]][0]
        changes = descriptor_rows(table[0], table[1], where + ' Pascal')
        removed = [n.strip() for n in gone[0].split(':', 1)[1].strip().rstrip('.').split(',')]
        pascal = [f for f in fields if f[0] not in removed]
        if len(pascal) != len(fields) - len(removed):
            fail('%s: a removed Pascal field is not in the Maxwell layout' % where)
        for change in changes:
            same = [k for k, f in enumerate(pascal) if f[0] == change[0]]
            if same:
                pascal[same[0]] = change
            else:
                pascal.append(change)
        pascal.sort(key=lambda f: f[1])
        layouts.append((name + '_pascal', line[4:] + ', Pascal', 8, pascal))
    # TSC
    tsc, tsc_pascal = [], []
    for index, line in heads:
        dw = re.match(r'^### Dword (\d)$', line)
        if not dw:
            continue
        end = section_end(index)
        d = int(dw.group(1))
        mine = [t for t in found if index < t[2] < end]
        if not mine:
            fail('Descriptors TSC dword %d: no table' % d)
        base = descriptor_rows(mine[0][0], mine[0][1], 'TSC dword %d' % d, d)
        tsc.extend(base)
        extra = []
        if len(mine) > 1:
            extra = descriptor_rows(mine[1][0], mine[1][1], 'TSC dword %d Pascal' % d, d)
        merged = list(base)
        for change in extra:
            same = [k for k, f in enumerate(merged) if f[0] == change[0]]
            if same:
                merged[same[0]] = change
            else:
                merged.append(change)
        tsc_pascal.extend(sorted(merged, key=lambda f: f[1]))
    if len(set(f[0] for f in tsc)) != len(tsc) or not tsc:
        fail('Descriptors TSC: no dwords, or a field twice')
    layouts.append(('tsc', 'TSC (texture sampler), Maxwell', 8, tsc))
    layouts.append(('tsc_pascal', 'TSC (texture sampler), Pascal', 8, tsc_pascal))
    return layouts


def write_descriptors(layouts):
    out = [LICENSE, '',
           '// GENERATED by generate_tables.py from docs/Hardware/Nvidia/MaxwellPascal.Descriptors.md. Do not edit by hand.',
           '// One namespace per layout: kDwords, then each field as a Field (bits first..last of the whole structure, counted from bit 0 of',
           '// dword 0) with its named values beside it. The Pascal TIC and TSC layouts are written out in full (the companion gives them as',
           '// differences). Every field lies inside one dword. A trailing underscore marks a name that a header may define as a macro.',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::nv_maxwell::descriptors {', '',
           'struct Field {',
           '  uint16_t first, last;',
           '  constexpr uint32_t dword() const { return first / 32; }',
           '  constexpr uint32_t lo() const { return first % 32; }',
           '  constexpr uint32_t mask() const { return (last - first == 31 ? 0xffffffffu : ((1u << (last - first + 1)) - 1)) << lo(); }',
           '  constexpr uint32_t put(uint32_t value) const { return (value << lo()) & mask(); }',
           '  constexpr uint32_t get(uint32_t word) const { return (word & mask()) >> lo(); }',
           '};', '']
    for ns, title, dwords, fields in layouts:
        out.append('// %s: %d fields.' % (title, len(fields)))
        out.append('namespace %s {' % ns)
        out.append('inline constexpr uint32_t kDwords = %d;' % dwords)
        used = set()
        for name, first, last, values in fields:
            if last >= dwords * 32:
                fail('%s: %s past the end' % (ns, name))
            fname = member(name, '')
            if fname in used:
                fail('%s: %s twice' % (ns, fname))
            used.add(fname)
            out.append('inline constexpr Field %s{%d, %d};' % (fname, first, last))
            for value_name, value in values:
                vname = member(name + '_' + value_name, '')
                if vname in used:
                    fail('%s: %s twice' % (ns, vname))
                used.add(vname)
                out.append('inline constexpr uint32_t %s = 0x%x;' % (vname, value))
        out.append('}  // namespace %s' % ns)
        out.append('')
    out.append('}  // namespace hardware::nv_maxwell::descriptors')
    return '\n'.join(out) + '\n'


def store(name, text):
    path = os.path.join(HERE, name)
    old = read(path) if os.path.exists(path) else None
    if old != text:
        with open(path, 'w', encoding='utf-8') as handle:
            handle.write(text)
        print('wrote ' + name)
    else:
        print('unchanged ' + name)


def main():
    store('NvMaxwellPciIds.hpp', write_pci_ids(pci_ids()))
    store('NvMaxwellGrLists.hpp', write_gr_lists(gr_lists()))
    store('NvMaxwellKinds.hpp', write_kinds(kind_tables()))
    store('NvMaxwellMethods.hpp', write_methods(method_classes(METHODS_3D) + method_classes(METHODS_OTHER)))
    store('NvMaxwellDescriptors.hpp', write_descriptors(descriptor_layouts()))


if __name__ == '__main__':
    main()

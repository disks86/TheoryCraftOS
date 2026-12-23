#!/usr/bin/env python3
# Writes the generated headers of the NvMaxwell unit from the companion files of docs/Hardware/Nvidia/MaxwellPascal.md:
#   NvMaxwellPciIds.hpp   the four product-name tables (nouveau, nouveau by subsystem, NVIDIA, NVIDIA by subsystem)  (MaxwellPascal.PciIds.md)
#   NvMaxwellGrLists.hpp  the GM107/GM108 PGRAPH init, context, bundle and method-default lists                        (MaxwellPascal.GrInit.md)
#   NvMaxwellKinds.hpp    the two memory kind tables (GM107/GM108, and GM200 onwards)                                   (MaxwellPascal.KindTables.md)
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


if __name__ == '__main__':
    main()

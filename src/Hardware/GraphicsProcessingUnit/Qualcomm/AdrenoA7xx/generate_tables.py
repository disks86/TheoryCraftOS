#!/usr/bin/env python3
# Writes AdrenoA7xxRegisters.hpp and AdrenoA7xxTables.hpp from the Adreno A7xx documents. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/generate_tables.py
#
# AdrenoA7xxRegisters.hpp: every register, field, array and enumeration of docs/Hardware/Qualcomm/AdrenoA7xx.Registers.md.
# AdrenoA7xxTables.hpp:    the protect tables of docs/Hardware/Qualcomm/AdrenoA7xx.md section 7.4 (each encoded value is recomputed from its
#                          mode, first and last register and must agree with the document) and the user-space static register table of 7.5.
#
# The script asserts the row counts it parsed, so an edit of the documents that it does not understand fails here instead of dropping rows.
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'Qualcomm')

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
    return ''.join(part[:1].upper() + part[1:].lower() for part in re.split(r'[^A-Za-z0-9]+', name) if part)


def ident(name):
    text = pascal(name)
    return 'k' + text if not text[:1].isdigit() else 'k_' + text


# ------------------------------------------------------------------------------------------------------------------------------ registers

SECTIONS = [
    ('## GPU registers', 'gpu'),
    ('## GMU registers', 'gmu'),
    ('## RSCC registers', 'rscc'),
    ('## GPU PDC registers', 'pdc'),
    ('## PDC sequencer memory', 'pdc_seq'),
    ('## CX debug controller, A7XX field layout', 'cx_dbgc_a7xx'),
    ('## CX debug controller', 'cx_dbgc'),
    ('## CX MISC block', 'cx_misc'),
    ('## Enumerations', None),
]
ROW = re.compile(r'^\| (0x[0-9a-f]+) \| (0x[0-9a-f]+) \| ([^|]+?) \| (32|64) \| ([^|]*) \| (.*) \|$')
NAME = re.compile(r'^([A-Z0-9_]+?)(?:\((\d+)\.\.(\d+)\)([A-Z0-9_]*))?(?: \(stride (\d+)\))?$')
FIELD = re.compile(r'^([A-Za-z0-9_]+)\[(\d+)(?::(\d+))?\]')


def parse_registers(text):
    blocks = {}
    enums = []
    block = None
    in_enums = False
    enum_name = None
    for line in text.splitlines():
        if line.startswith('## '):
            in_enums = False
            block = None
            for prefix, key in SECTIONS:
                if line.startswith(prefix):
                    block = key
                    in_enums = key is None
                    break
            continue
        if in_enums:
            if line.startswith('### '):
                enum_name = line[4:].strip()
                enums.append((enum_name, []))
                continue
            m = re.match(r'^\| (-?(?:0x[0-9a-fA-F]+|\d+)) \| ([A-Za-z0-9_]+) \|$', line)
            if m and enum_name:
                enums[-1][1].append((int(m.group(1), 0), m.group(2)))
            continue
        if block is None:
            continue
        m = ROW.match(line)
        if not m:
            continue
        offset = int(m.group(1), 16)
        raw_name = m.group(3).strip()
        nm = NAME.match(raw_name)
        assert nm, raw_name
        name = nm.group(1) + (nm.group(4) or '')
        first = int(nm.group(2)) if nm.group(2) else None
        last = int(nm.group(3)) if nm.group(3) else None
        stride = int(nm.group(5)) if nm.group(5) else None
        if first is not None:
            assert first == 0, raw_name
        fields = []
        for part in m.group(6).split(';'):
            part = part.strip()
            fm = FIELD.match(part)
            if not fm:
                continue
            hi = int(fm.group(2))
            lo = int(fm.group(3)) if fm.group(3) else hi
            if fm.group(3):
                hi, lo = int(fm.group(2)), int(fm.group(3))
            assert hi >= lo and hi < int(m.group(4)), part
            if hi >= 32:
                continue   # an address field of a 64-bit pair: the register is written as a whole
            fields.append((fm.group(1), lo, hi - lo + 1))
        blocks.setdefault(block, []).append(
            dict(offset=offset, name=name, width=int(m.group(4)), count=(last + 1) if last is not None else None, stride=stride, fields=fields))
    return blocks, enums


def emit_registers(blocks, enums):
    out = [LICENSE, '',
           '// Every register of the Adreno A7xx register database as docs/Hardware/Qualcomm/AdrenoA7xx.Registers.md lists it. Generated by',
           '// generate_tables.py beside this file; change the document and generate again, do not edit this file. The namespace `a6xx` holds the A6xx',
           '// registers of the A702 path (AdrenoA6xx.Registers.md).',
           '//',
           '// Offsets are dword offsets (byte offset = offset * 4). `gpu` and `gmu` are both counted from the start of the GPU block, as the',
           '// database counts them (a GMU register is reached through adreno_gmu::AdrenoGmuRegisterMap); the other namespaces count from their',
           '// own window. Arrays have k<Name> (element 0), k<Name>Count and k<Name>Stride; fields are driver::RegisterField {shift, bits}',
           '// named k<Register>_<Field> (fields of 64-bit pairs that reach past bit 31 are left out). A 64-bit register is a low/high dword pair (k<Name>Width64 = true).',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/Driver/RegisterSpace.hpp"',
           '',
           'namespace hardware::adreno_a7xx::reg {',
           '',
           'using Field = driver::RegisterField;',
           '']
    order = ['gpu', 'gmu', 'rscc', 'pdc', 'pdc_seq', 'cx_dbgc', 'cx_dbgc_a7xx', 'cx_misc']
    counts = {}
    for key in order:
        rows = blocks.get(key, [])
        out.append('namespace %s {' % key)
        seen = {}
        emitted = 0
        for row in rows:
            name = ident(row['name'])
            if name in seen:
                assert seen[name] == row['offset'], row['name']   # the database repeats a few GMU rows verbatim
                continue
            seen[name] = row['offset']
            emitted += 1
            out.append('inline constexpr uint32_t %s = 0x%05x;' % (name, row['offset']))
            if row['width'] == 64:
                out.append('inline constexpr bool %sWidth64 = true;' % name)
            if row['count'] is not None:
                out.append('inline constexpr uint32_t %sCount = %d;' % (name, row['count']))
                out.append('inline constexpr uint32_t %sStride = %d;' % (name, row['stride'] or 1))
            fseen = set()
            for fname, shift, bits in row['fields']:
                fid = '%s_%s' % (name, pascal(fname) or 'Field')
                if fid in fseen:
                    continue
                fseen.add(fid)
                out.append('inline constexpr Field %s{%d, %d};' % (fid, shift, bits))
        out.append('}  // namespace %s' % key)
        out.append('')
        counts[key] = emitted
    out.append('namespace enums {')
    total_values = 0
    for enum_name, values in enums:
        base = pascal(enum_name)
        vseen = set()
        for value, vname in values:
            vid = 'k%s_%s' % (base, pascal(vname))
            if vid in vseen:
                continue
            vseen.add(vid)
            total_values += 1
            out.append('inline constexpr int32_t %s = %d;' % (vid, value))
    out.append('}  // namespace enums')
    out.append('')
    out.append('// Rows parsed from the companion (generate_tables.py asserts them).')
    for key in order:
        out.append('inline constexpr uint32_t kParsed_%s = %d;' % (key, counts[key]))
    out.append('inline constexpr uint32_t kParsedEnumerations = %d, kParsedEnumerationValues = %d;' % (len(enums), total_values))
    out.append('')
    out.append('}  // namespace hardware::adreno_a7xx::reg')
    out.append('')
    return '\n'.join(out), counts, total_values


# ------------------------------------------------------------------------------------------------------------------------------ main document tables

def table_after(text, heading):
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if line.strip() == heading:
            rows = []
            j = i + 1
            while j < len(lines) and not lines[j].startswith('|'):
                j += 1
            while j < len(lines) and lines[j].startswith('|'):
                rows.append([c.strip() for c in lines[j].strip().strip('|').split('|')])
                j += 1
            return rows[2:]   # drop the header and the separator
    raise AssertionError('missing ' + heading)


def parse_protect(rows):
    slots = []
    for row in rows:
        slot, mode, first, last, encoded = row
        slot = int(slot)
        if mode == 'not written':
            continue
        read = {'read only': 0, 'no read, no write': 1}[mode]
        first_v = int(first, 16)
        if last.startswith('open-ended'):
            count = 0
        else:
            count = int(last, 16) - first_v
        value = (read << 31) | ((count & 0x1fff) << 18) | (first_v & 0x3ffff)
        # The document's MASK_LEN field is 13 bits wide (30:18); 7.4 writes (count & 0x3fff) << 18, which is the same for every count that fits.
        assert count <= 0x1fff, row
        assert value == int(encoded, 16), (row, hex(value))
        slots.append((slot, value, first_v, count, read))
    return slots


def parse_static(text):
    marker = 'Non-context registers written once per command buffer start by user space'
    start = text.index(marker)
    lines = text[start:].splitlines()
    i = 0
    while not lines[i].startswith('| Register |'):
        i += 1
    header = [c.strip() for c in lines[i].strip().strip('|').split('|')]
    assert header[:2] == ['Register', 'Offset'], header
    columns = header[2:]
    rows = []
    i += 2
    while i < len(lines) and lines[i].startswith('|'):
        cells = [c.strip() for c in lines[i].strip().strip('|').split('|')]
        assert len(cells) == len(header), cells
        rows.append((cells[0], int(cells[1], 16), [None if c == '-' else int(c, 16) for c in cells[2:]]))
        i += 1
    return columns, rows


def parse_perf_groups(text):
    # The groups table of AdrenoA7xx.PerfCounters.md: name, pipe, counters, reserved index, counter base and stride, select base and stride.
    groups = []
    for row in table_after(text, '## Groups'):
        name, pipe, num, reserved, counter, select, countables = row
        cm = re.match(r'^([A-Z0-9_]+) (0x[0-9a-f]+), stride (\d+)$', counter)
        sm = re.match(r'^([A-Z0-9_]+) (0x[0-9a-f]+), stride (\d+)$', select)
        assert cm and sm and pipe in ('global', 'BR', 'BV'), row
        groups.append((name, pipe, int(num), -1 if reserved == '-' else int(reserved), int(cm.group(2), 16), int(cm.group(3)),
                       int(sm.group(2), 16), int(sm.group(3)), countables))
    return groups


def emit_tables(a7xx, a702, columns, static_rows, perf_groups):
    out = [LICENSE, '',
           '// Tables of docs/Hardware/Qualcomm/AdrenoA7xx.md: the protect tables (section 7.4) and the non-context registers user space writes at',
           '// every command-buffer start (section 7.5), the performance-counter groups (PerfCounters companion). Generated by generate_tables.py beside this file; do not edit.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::adreno_a7xx::tables {',
           '',
           '// One CP_PROTECT(n) slot: READ[31] | count << 18 | first register (dword offset). `count` 0 on the last slot with LAST_SPAN_INF_RANGE',
           '// means "to the end of the register space". `blocks_reads`: READ = 1 (reads and writes blocked).',
           'struct ProtectSlot {',
           '  uint8_t slot;',
           '  bool blocks_reads;',
           '  uint32_t first;',
           '  uint32_t count;',
           '  uint32_t value;',
           '};',
           '']
    for name, slots in (('kA7xxProtect', a7xx), ('kA702Protect', a702)):
        out.append('inline constexpr ProtectSlot %s[] = {' % name)
        for slot, value, first, count, read in slots:
            out.append('    {%d, %s, 0x%05x, 0x%04x, 0x%08x},' % (slot, 'true' if read else 'false', first, count, value))
        out.append('};')
        out.append('inline constexpr uint32_t %sCount = %d;' % (name, len(slots)))
        out.append('')
    out += ['// The columns of the static-register table (section 7.5), in the document\'s order.',
            'enum class StaticColumn : uint8_t {']
    names = []
    for c in columns:
        n = {'A730, A722, A725': 'A730', 'A740, X1-85': 'A740', 'A750': 'A750', 'X1-45 / A735': 'X145', 'A710': 'A710', 'A720': 'A720'}[c]
        names.append(n)
        out.append('  %s,   // %s' % (n, c))
    out += ['};', 'inline constexpr uint32_t kStaticColumns = %d;' % len(columns), '',
            '// One register of the table: its dword offset and the value per column; `written` bit c clear means "-" (not written) for column c.',
            'struct StaticRegister {', '  const char* name;', '  uint32_t offset;', '  uint8_t written;', '  uint32_t value[kStaticColumns];', '};',
            'inline constexpr StaticRegister kStaticRegisters[] = {']
    for name, offset, values in static_rows:
        mask = 0
        for c, v in enumerate(values):
            if v is not None:
                mask |= 1 << c
        out.append('    {"%s", 0x%05x, 0x%02x, {%s}},' % (name, offset, mask, ', '.join('0x%08x' % (v or 0) for v in values)))
    out += ['};', 'inline constexpr uint32_t kStaticRegisterCount = %d;' % len(static_rows), '']
    out += ['// The performance-counter groups (AdrenoA7xx.PerfCounters.md "Groups"). Counter i: the 64-bit pair at counter + counter_stride x i;',
            '// its select register at select + select_stride x i, banked per pipe when `pipe` is not Global. `reserved`: the index the kernel keeps',
            '// for itself (CP 0 counts ALWAYS_COUNT at every submission), -1 for none.',
            'enum class PerfPipe : uint8_t { Global, Br, Bv };',
            'struct PerfGroup {', '  const char* name;', '  PerfPipe pipe;', '  uint8_t counters;', '  int8_t reserved;', '  uint32_t counter;',
            '  uint8_t counter_stride;', '  uint32_t select;', '  uint8_t select_stride;', '};',
            'inline constexpr PerfGroup kPerfGroups[] = {']
    for name, pipe, num, reserved, counter, cstride, select, sstride, _ in perf_groups:
        out.append('    {"%s", PerfPipe::%s, %d, %d, 0x%05x, %d, 0x%05x, %d},' %
                   (name, {'global': 'Global', 'BR': 'Br', 'BV': 'Bv'}[pipe], num, reserved, counter, cstride, select, sstride))
    out += ['};', 'inline constexpr uint32_t kPerfGroupCount = %d;' % len(perf_groups), '', '}  // namespace hardware::adreno_a7xx::tables', '']
    return '\n'.join(out)


# The A702 is an A6xx design (section 1.1, 7.3): the few registers its init writes that the A7xx database lacks come from the A6xx register
# database (docs/Hardware/Qualcomm/AdrenoA6xx.Registers.md), by name.
A6XX_ONLY = ['CP_ADDR_MODE_CNTL', 'VSC_ADDR_MODE_CNTL', 'GRAS_ADDR_MODE_CNTL', 'RB_ADDR_MODE_CNTL', 'PC_ADDR_MODE_CNTL', 'HLSQ_ADDR_MODE_CNTL',
             'VFD_ADDR_MODE_CNTL', 'VPC_ADDR_MODE_CNTL', 'UCHE_ADDR_MODE_CNTL', 'SP_ADDR_MODE_CNTL', 'TPL1_ADDR_MODE_CNTL',
             'RBBM_SECVID_TSB_ADDR_MODE_CNTL', 'UCHE_WRITE_RANGE_MAX', 'CP_ROQ_THRESHOLDS_1', 'CP_ROQ_THRESHOLDS_2', 'CP_MEM_POOL_SIZE']


def parse_a6xx(text):
    found = {}
    for line in text.splitlines():
        m = re.match(r'^\| (0x[0-9a-f]+) \| ([A-Z0-9_]+) \| (32|64) \|', line)
        if m and m.group(2) in A6XX_ONLY and m.group(2) not in found:
            found[m.group(2)] = (int(m.group(1), 16), int(m.group(3)))
    assert sorted(found) == sorted(A6XX_ONLY), sorted(set(A6XX_ONLY) - set(found))
    out = ['// A6xx registers the A702 init writes that the A7xx database does not list (AdrenoA6xx.Registers.md).', 'namespace a6xx {']
    for name in A6XX_ONLY:
        offset, width = found[name]
        out.append('inline constexpr uint32_t %s = 0x%05x;' % (ident(name), offset))
        if width == 64:
            out.append('inline constexpr bool %sWidth64 = true;' % ident(name))
    out += ['}  // namespace a6xx', '']
    return out


def main():
    regs_md = open(os.path.join(DOCS, 'AdrenoA7xx.Registers.md')).read()
    main_md = open(os.path.join(DOCS, 'AdrenoA7xx.md')).read()
    blocks, enums = parse_registers(regs_md)
    text, counts, values = emit_registers(blocks, enums)
    a6xx = parse_a6xx(open(os.path.join(DOCS, 'AdrenoA6xx.Registers.md')).read())
    tail = '}  // namespace hardware::adreno_a7xx::reg\n'
    assert text.endswith(tail)
    text = text[:-len(tail)] + '\n'.join(a6xx) + tail
    total_rows = sum(len(v) for v in blocks.values())
    assert total_rows == 1250, total_rows   # every register row of the companion
    assert counts['gpu'] > 1000 and counts['gmu'] > 100, counts
    assert len(enums) > 50, len(enums)
    open(os.path.join(HERE, 'AdrenoA7xxRegisters.hpp'), 'w').write(text)

    a7xx = parse_protect(table_after(main_md, '#### A7xx protect table (all A7xx chips, 48 slots)'))
    a702 = parse_protect(table_after(main_md, '#### A702 protect table (the A650 table, 48 slots)'))
    assert len(a7xx) == 46 and a7xx[-1][0] == 47, len(a7xx)
    assert len(a702) == 39 and a702[-1][0] == 47, len(a702)
    columns, static_rows = parse_static(main_md)
    assert len(columns) == 6 and len(static_rows) == 41, (columns, len(static_rows))
    perf_groups = parse_perf_groups(open(os.path.join(DOCS, 'AdrenoA7xx.PerfCounters.md')).read())
    assert len(perf_groups) > 25 and perf_groups[0][0] == 'CP' and perf_groups[0][3] == 0, perf_groups[:1]
    open(os.path.join(HERE, 'AdrenoA7xxTables.hpp'), 'w').write(emit_tables(a7xx, a702, columns, static_rows, perf_groups))
    print('registers: %s; enumerations %d (%d values); protect %d + %d slots; static registers %d; perf groups %d' %
          (counts, len(enums), values, len(a7xx), len(a702), len(static_rows), len(perf_groups)))


if __name__ == '__main__':
    main()

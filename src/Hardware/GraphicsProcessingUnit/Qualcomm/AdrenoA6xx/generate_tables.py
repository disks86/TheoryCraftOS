#!/usr/bin/env python3
# TheoryCraftOS - a minimal UEFI operating system.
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
# Writes AdrenoA6xxRegisters.hpp, AdrenoA6xxTables.hpp, AdrenoA6xxFormatTable.hpp, AdrenoA6xxDescriptorFields.hpp and AdrenoA6xxPerfCounterTable.hpp beside this file from the companions of docs/Hardware/Qualcomm/AdrenoA6xx.md:
#   AdrenoA6xx.Registers.md  every register of the GPU space, CX_MISC, CX_DBGC and the PDC, with array strides and fields
#   AdrenoA6xx.Tables.md     section 1 (HWCG and GBIF lists: only a count and a hash, the lists themselves are AdrenoGmu's), section 2 (CP protect
#                            tables), section 3 (the Mesa device table, its property templates resolved per row, and the "magic" register
#                            values), section 4 (UBWC per SoC)
#   AdrenoA6xx.Formats.md    the hardware format and swap codes and the API-format rows (AdrenoA6xxFormatTable.hpp)
#   AdrenoA6xx.CpAndDescriptors.md  the sampler, texture / image and UBO descriptor fields (AdrenoA6xxDescriptorFields.hpp) and the
#                            performance-counter countables (AdrenoA6xxPerfCounterTable.hpp)
#   AdrenoA6xx.Tables.md     section 5 (the debug and crash-dump register lists, the debug-bus blocks: AdrenoA6xxSnapshotTables.hpp)
#   AdrenoA7xx.Registers.md  the registers AdrenoA6xx.md names but the A6xx companion does not list (BORROWED below; same CP block)
# Run it from anywhere:  python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/generate_tables.py
import os
import re
import sys

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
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


def fail(message):
    sys.stderr.write('generate_tables.py: %s\n' % message)
    sys.exit(1)


def pascal(name):
    return ''.join(part[:1].upper() + part[1:].lower() for part in re.split(r'[_\s]+', name) if part)


def read(name):
    with open(os.path.join(docs, name), encoding='utf-8') as handle:
        return handle.read().splitlines()


# --------------------------------------------------------------------------------------------------------------------------------- registers

SPACES = [  # heading prefix -> namespace
    ('A6XX GPU register space', 'gpu'),
    ('CX_MISC', 'cx_misc'),
    ('CX debug controller', 'cx_dbgc'),
    ('PDC (GPU power domain controller', 'pdc'),
    ('PDC sequencer memory', 'pdc_seq'),
]

ROW = re.compile(r'^\| (0x[0-9a-f]+) \| ([^|]+?) \| (\d+) \| ([^|]*) \| (.*) \|$')
ARRAY_A = re.compile(r'^(\w+)\[i\]\.(\w+)$')                    # NAME[i].MEMBER
ARRAY_B = re.compile(r'^(\w+)\[(\d+)\] \(stride (0x[0-9a-f]+)\)$')  # NAME[n] (stride s)
ARRAY_OF = re.compile(r'array of (\d+), stride (0x[0-9a-f]+)')
FIELD = re.compile(r'`(\w+)` \[(\d+)(?::(\d+))?\]( \(([^)]*)\))?')


def parse_registers():
    lines = read('AdrenoA6xx.Registers.md')
    space = None
    rows = []
    for line in lines:
        if line.startswith('## '):
            space = None
            for prefix, ns in SPACES:
                if line[3:].startswith(prefix):
                    space = ns
            continue
        m = ROW.match(line)
        if not m or space is None:
            continue
        offset = int(m.group(1), 16)
        name, width, usage, fields = m.group(2).strip(), int(m.group(3)), m.group(4).strip(), m.group(5)
        count, stride = 1, 1
        a = ARRAY_A.match(name)
        b = ARRAY_B.match(name)
        if a:
            base, member = a.group(1), a.group(2)
            ident = pascal(base) + ('' if member == 'REG' else pascal(member))
            of = ARRAY_OF.search(fields)
            if not of:
                fail('array row without its size: %s' % name)
            count, stride = int(of.group(1)), int(of.group(2), 16)
        elif b:
            ident = pascal(b.group(1))
            count, stride = int(b.group(2)), int(b.group(3), 16)
        elif re.match(r'^\w+$', name):
            ident = pascal(name)
        else:
            fail('register name not understood: %r' % name)
        field_list = []
        for f in FIELD.finditer(fields):
            hi = int(f.group(2))
            lo = int(f.group(3)) if f.group(3) else hi
            if lo > hi or hi > 63:
                fail('bad field %s of %s' % (f.group(1), name))
            shr = re.search(r'value>>(\d+)', f.group(5) or '')
            field_list.append((pascal(f.group(1)), lo, hi - lo + 1, int(shr.group(1)) if shr else 0))
        rows.append((space, offset, name, ident, width, usage, count, stride, field_list))
    return rows


def write_registers(rows):
    counts = {}
    for r in rows:
        counts[r[0]] = counts.get(r[0], 0) + 1
    # The companion says 952 registers are valid on A6XX in the GPU space (AdrenoA6xx.md section 5); the array rows each stand for one entry.
    if counts.get('gpu', 0) < 900:
        fail('too few GPU registers parsed: %d' % counts.get('gpu', 0))
    out = [LICENSE, '',
           '// Every register of docs/Hardware/Qualcomm/AdrenoA6xx.Registers.md: offsets (dword indices), array sizes and strides, and fields. Generated',
           '// from that table by generate_tables.py beside this file, so that the two cannot drift: change the document and generate again; do not',
           '// edit this file.',
           '//',
           '// k<Name> is the dword offset (the byte offset in the region is 4 times it). An array gives its first element, k<Name>Count and',
           '// k<Name>Stride (in dwords). k<Name>_<Field> is the field as a driver::RegisterField (shift, bits). A field the companion marks',
           '// "value>>N" (it holds the value shifted right by N) also has k<Name>_<Field>Shr = N.',
           '#pragma once', '#include <stdint.h>', '#include "Hardware/Driver/RegisterSpace.hpp"', '',
           'namespace hardware::adreno_a6xx::reg {', '', 'using Field = driver::RegisterField;', '']
    totals = []
    for prefix, ns in SPACES:
        part = [r for r in rows if r[0] == ns]
        if not part:
            continue
        seen = set()
        out.append('namespace %s {' % ns)
        for space, offset, name, ident, width, usage, count, stride, fields in part:
            if ident in seen:
                ident = '%s_%05x' % (ident, offset)
            seen.add(ident)
            comment = '   // %s%s%s' % (name, ', 64-bit' if width == 64 else '', (', usage ' + usage) if usage else '')
            out.append('inline constexpr uint32_t k%s = 0x%05x;%s' % (ident, offset, comment))
            if count > 1:
                out.append('inline constexpr uint32_t k%sCount = %d, k%sStride = %d;' % (ident, count, ident, stride))
            field_seen = set()
            for fname, lo, bits, shr in fields:
                if fname in field_seen or bits > 32 or lo > 31:
                    continue
                field_seen.add(fname)
                out.append('inline constexpr Field k%s_%s{%d, %d};' % (ident, fname, lo, bits))
                if shr:
                    out.append('inline constexpr uint32_t k%s_%sShr = %d;' % (ident, fname, shr))
        out.append('inline constexpr uint32_t kRegisterRows = %d;' % len(part))
        out.append('}  // namespace %s' % ns)
        out.append('')
        totals.append((ns, len(part)))
    out += borrowed_registers(rows)
    out.append('}  // namespace hardware::adreno_a6xx::reg')
    out.append('')
    with open(os.path.join(here, 'AdrenoA6xxRegisters.hpp'), 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    return totals


# AdrenoA6xx.md 7.2 step 15 writes CP_LPAC_PROG_FIFO_SIZE on the a660 family, but AdrenoA6xx.Registers.md does not list it (the register
# database marks it A7XX). The A7xx companion lists the same CP block; the offset is taken from it rather than typed by hand.
BORROWED = ['CP_LPAC_PROG_FIFO_SIZE']
A7XX_ROW = re.compile(r'^\| (0x[0-9a-f]+) \| (0x[0-9a-f]+) \| (\w+) \| (\d+) \|')


def borrowed_registers(rows):
    known = {r[2] for r in rows}
    found = {}
    for line in read('AdrenoA7xx.Registers.md'):
        m = A7XX_ROW.match(line)
        if m and m.group(3) in BORROWED:
            found[m.group(3)] = int(m.group(1), 16)
    out = ['// Registers AdrenoA6xx.md uses that its Registers companion does not list, from AdrenoA7xx.Registers.md (the same CP block).',
           'namespace gpu {']
    for name in BORROWED:
        if name in known:
            fail('%s is now in the A6xx companion: remove it from BORROWED' % name)
        if name not in found:
            fail('%s not found in AdrenoA7xx.Registers.md' % name)
        out.append('inline constexpr uint32_t k%s = 0x%05x;   // %s (AdrenoA7xx.Registers.md)' % (pascal(name), found[name], name))
    out += ['}  // namespace gpu', '']
    return out


# ------------------------------------------------------------------------------------------------------------------------------------ tables

def sections(lines):
    """Splits the Tables companion by '## ' heading."""
    result = {}
    current = None
    for line in lines:
        if line.startswith('## '):
            current = line[3:].strip()
            result[current] = []
            continue
        if current is not None:
            result[current].append(line)
    return result


def fnv1a(pairs):
    h = 0xcbf29ce484222325
    for offset, value in pairs:
        for word in (offset, value):
            for shift in (0, 8, 16, 24):
                h ^= (word >> shift) & 0xff
                h = (h * 0x100000001b3) & 0xffffffffffffffff
    return h


def parse_hwcg(body):
    lists = []
    name = None
    entries = []
    declared = 0
    for line in body + ['### end']:
        m = re.match(r'^### (\w+) \((\d+) writes\)', line)
        if m or line.startswith('### '):
            if name is not None:
                if len(entries) != declared:
                    fail('%s: %d rows, heading says %d' % (name, len(entries), declared))
                lists.append((name, entries))
            name, entries, declared = (m.group(1), [], int(m.group(2))) if m else (None, [], 0)
            continue
        r = re.match(r'^\| (\d+) \| (0x[0-9a-f]+) \| (\w+) \| (0x[0-9a-f]+) \|$', line)
        if r and name is not None:
            if int(r.group(1)) != len(entries):
                fail('%s: row %s out of order' % (name, r.group(1)))
            entries.append((int(r.group(2), 16), int(r.group(4), 16)))
    return lists


MODES = {'no read/write': 1, 'read-only': 0}


def parse_protect(body):
    tables = []
    name = None
    for line in body + ['### end']:
        m = re.match(r'^### (\w+) \((\d+) entries, (\d+) slots\)', line)
        if m or line.startswith('### '):
            if name is not None:
                if len(entries) != declared:
                    fail('%s: %d entries, heading says %d' % (name, len(entries), declared))
                tables.append((name, slots, entries))
            if m:
                name, declared, slots, entries = m.group(1), int(m.group(2)), int(m.group(3)), []
            else:
                name = None
            continue
        r = re.match(r'^\| (\d+) \| (0x[0-9a-f]+) \| (0x[0-9a-f]+|end of space) \| ([a-z/ -]+) \| (0x[0-9a-f]+) \|$', line)
        if r and name is not None:
            slot, first = int(r.group(1)), int(r.group(2), 16)
            last = None if r.group(3) == 'end of space' else int(r.group(3), 16)
            mode = r.group(4).strip()
            if mode not in MODES:
                fail('%s: unknown mode %r' % (name, mode))
            value = int(r.group(5), 16)
            entries.append((slot, first, last, MODES[mode], value))
    # Slots 0 .. n-2 in order, the last entry in slot count_max - 1 (AdrenoA6xx.md 7.4).
    for name, slots, entries in tables:
        for i, e in enumerate(entries[:-1]):
            if e[0] != i:
                fail('%s: slot %d at position %d' % (name, e[0], i))
        if entries[-1][0] != slots - 1 or entries[-1][2] is not None:
            fail('%s: the last entry is not in slot %d or does not run to the end of the space' % (name, slots - 1))
    return tables


SIZE = re.compile(r'\((\d+) bytes\)')


def parse_matchers(cell):
    out = []
    for part in re.split(r'<br>|, (?=GPU |0x)', cell):
        part = part.strip().strip('*').strip()
        if not part:
            continue
        m = re.match(r'^GPU (\d+)$', part)
        if m:
            out.append(('gpu', int(m.group(1)), ''))
            continue
        m = re.match(r'^(0x[0-9a-f]{12}) "([^"]+)"$', part)
        if m:
            out.append(('chip', int(m.group(1), 16), m.group(2)))
            continue
        fail('device-table chip not understood: %r' % part)
    return out


def parse_device_table(body):
    rows = []
    for line in body:
        if not line.startswith('| GPU') and not line.startswith('| 0x'):
            if line.startswith('### '):
                break
            continue
        cells = [c.strip() for c in line.strip('|').split('|')]
        if len(cells) != 13:
            fail('device-table row with %d cells' % len(cells))
        matchers = parse_matchers(cells[0])
        gmem = int(SIZE.search(cells[2]).group(1))
        ccu = int(cells[3])
        tw, th = [int(x) for x in cells[4].split(' x ')]
        mw, mh = [int(x) for x in cells[5].split(' x ')]
        pipes = int(cells[6])
        shared = int(cells[7].split()[0]) * 1024
        wave = int(cells[8])
        fibers = int(cells[9])
        hbb = int(cells[10])
        swizzle = int(cells[11], 16)
        macrotile = int(cells[12])
        rows.append((matchers, cells[1], gmem, ccu, tw, th, mw, mh, pipes, shared, wave, fibers, hbb, swizzle, macrotile))
    if len(rows) != 14:
        fail('device table: %d rows' % len(rows))
    # The magic register values, one table per bold heading.
    magic = []
    current = None
    for line in body:
        m = re.match(r'^\*\*(.+)\*\*$', line)
        if m:
            current = (parse_matchers(m.group(1)), [])
            magic.append(current)
            continue
        if line.startswith('**'):   # a heading broken over two lines
            current = None
            fail('magic heading over two lines: %r' % line)
        r = re.match(r'^\| (0x[0-9a-f]+) \| (\w+) \| (0x[0-9a-f]+) \|$', line)
        if r and current is not None:
            current[1].append((int(r.group(1), 16), r.group(2), int(r.group(3), 16)))
    return rows, magic


def parse_magic_headings(body):
    """The 'Adreno 8c Gen 3' heading runs over two lines; join bold headings first."""
    joined = []
    pending = None
    for line in body:
        if pending is not None:
            pending += ' ' + line.strip()
            if pending.endswith('**'):
                joined.append(pending)
                pending = None
            continue
        if line.startswith('**') and not line.rstrip().endswith('**'):
            pending = line.rstrip()
            continue
        joined.append(line)
    return joined


UBWC_VERSIONS = {'none': 0, 'UBWC_1_0': 0x10000000, 'UBWC_2_0': 0x20000000, 'UBWC_3_0': 0x30000000, 'UBWC_3_1': 0x30010000,
                 'UBWC_4_0': 0x40000000}
UBWC_FLAGS = {'-': 0, 'UBWC_FLAG_DISABLE_SWIZZLE_LVL2': 1}


def parse_ubwc(body):
    rows = []
    for line in body:
        m = re.match(r'^\| (qcom,[\w-]+) \| ([^|]*) \| (\w+) \| (\d+) \| ([\w-]+) \|$', line)
        if not m:
            continue
        if m.group(3) not in UBWC_VERSIONS or m.group(5) not in UBWC_FLAGS:
            fail('UBWC row not understood: %r' % line)
        rows.append((m.group(1), m.group(2).strip(), UBWC_VERSIONS[m.group(3)], int(m.group(4)), UBWC_FLAGS[m.group(5)]))
    if len(rows) != 27:
        fail('UBWC table: %d rows' % len(rows))
    return rows


def write_tables():
    parts = sections(read('AdrenoA6xx.Tables.md'))
    hwcg = parse_hwcg(parts['1. Hardware clock-gating (HWCG) tables'])
    protect = parse_protect(parts['2. CP register-protection tables'])
    section3 = parse_magic_headings(parts['3. Device parameters (Mesa device table)'])
    device, magic = parse_device_table(section3)
    kinds, resolved = resolve_properties(device, parse_templates(section3))
    ubwc = parse_ubwc(parts['4. UBWC configuration per SoC'])
    if len(hwcg) != 10 or len(protect) != 4 or len(magic) != 14:
        fail('table counts: %d HWCG, %d protect, %d magic' % (len(hwcg), len(protect), len(magic)))

    out = [LICENSE, '',
           '// The per-chip tables of docs/Hardware/Qualcomm/AdrenoA6xx.Tables.md sections 1 to 4. Generated from that document by generate_tables.py',
           '// beside this file; do not edit by hand.',
           '//',
           '// Section 1 (HWCG and GBIF lists) is programmed from the AdrenoGmu unit\'s copy of the same lists (adreno_gmu::ChipInfo::clock_gating); this',
           '// file keeps only each list\'s length and an FNV-1a hash of its (offset, value) pairs so that a test can prove the two copies agree.',
           '#pragma once', '#include <stdint.h>', '#include "Utility/ArrayView.hpp"', '',
           'namespace hardware::adreno_a6xx::tables {', '']
    out += ['// ---- Section 1: HWCG / GBIF lists (length, hash over offset and value, each as 4 little-endian bytes).',
            'struct ListDigest {', '  const char* name;', '  uint32_t length;', '  uint64_t fnv1a;', '};',
            'inline constexpr ListDigest kHwcgDigests[] = {']
    for name, entries in hwcg:
        out.append('    {"%s", %d, 0x%016xull},' % (name, len(entries), fnv1a(entries)))
    out += ['};', '']

    out += ['// ---- Section 2: CP protect tables. entries[0 .. n-2] go to CP_PROTECT[0 .. n-2], entries[n-1] to CP_PROTECT[slots - 1] (AdrenoA6xx.md 7.4).',
            'struct ProtectRow {', '  uint32_t first;   // first register', '  uint32_t last;    // last register (0xffffffff: to the end of the space)',
            '  bool block_reads;', '  uint32_t value;   // the encoded CP_PROTECT value', '};',
            'struct ProtectTable {', '  const char* name;', '  uint32_t slots;   // count_max', '  ArrayView<const ProtectRow> rows;', '};']
    for name, slots, entries in protect:
        ident = pascal(name)
        out.append('inline constexpr ProtectRow k%sRows[] = {' % ident)
        for slot, first, last, mode, value in entries:
            out.append('    {0x%05x, 0x%08x, %s, 0x%08x},' % (first, 0xffffffff if last is None else last, 'true' if mode else 'false', value))
        out.append('};')
        out.append('inline constexpr ProtectTable k%s{"%s", %d, ArrayView<const ProtectRow>(k%sRows)};' % (ident, name, slots, ident))
    out.append('')

    out += ['// ---- Section 3: the Mesa device table. A matcher is a GPU id (gpu != 0) or a chip id whose top 16 bits 0xffff mean "any speed bin".',
            'struct DeviceMatcher {', '  uint32_t gpu_id;    // 0: match on chip_id', '  uint64_t chip_id;', '  const char* name;   // the Mesa name, or ""', '};',
            'struct DeviceParams {', '  ArrayView<const DeviceMatcher> matchers;', '  const char* templates;   // property templates applied in order (section 3)',
            '  uint32_t gmem_bytes;', '  uint8_t num_ccu;', '  uint16_t tile_align_w, tile_align_h;', '  uint16_t tile_max_w, tile_max_h;',
            '  uint8_t vsc_pipes;', '  uint32_t cs_shared_mem_bytes;', '  uint8_t wave_granularity;', '  uint32_t fibers_per_sp;',
            '  uint8_t highest_bank_bit;', '  uint8_t ubwc_swizzle;', '  uint8_t macrotile_mode;', '};']
    for i, row in enumerate(device):
        out.append('inline constexpr DeviceMatcher kDevice%dMatchers[] = {' % i)
        for kind, value, label in row[0]:
            if kind == 'gpu':
                out.append('    {%d, 0, ""},' % value)
            else:
                out.append('    {0, 0x%012xull, "%s"},' % (value, label))
        out.append('};')
    out.append('inline constexpr DeviceParams kDeviceTable[] = {')
    for i, row in enumerate(device):
        (_, templates, gmem, ccu, tw, th, mw, mh, pipes, shared, wave, fibers, hbb, swizzle, macrotile) = row
        out.append('    {ArrayView<const DeviceMatcher>(kDevice%dMatchers), "%s", %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, %d, 0x%x, %d},'
                   % (i, templates.replace('"', '\\"'), gmem, ccu, tw, th, mw, mh, pipes, shared, wave, fibers, hbb, swizzle, macrotile))
    out += ['};', '']
    property_count = write_properties(out, kinds, resolved)
    out += ['// The "magic" register values user space writes once per command stream (section 3), per device-table row.',
            'struct MagicRegister {', '  uint32_t offset;', '  uint32_t value;', '};',
            'struct MagicSet {', '  ArrayView<const DeviceMatcher> matchers;', '  ArrayView<const MagicRegister> registers;', '};']
    for i, (matchers, regs) in enumerate(magic):
        out.append('inline constexpr DeviceMatcher kMagic%dMatchers[] = {' % i)
        for kind, value, label in matchers:
            out.append('    {%d, 0, ""},' % value if kind == 'gpu' else '    {0, 0x%012xull, "%s"},' % (value, label))
        out.append('};')
        out.append('inline constexpr MagicRegister kMagic%dRegisters[] = {%s};' % (i, ', '.join('{0x%05x, 0x%08x}' % (o, v) for o, n, v in regs)))
    out.append('inline constexpr MagicSet kMagicSets[] = {')
    for i, (matchers, regs) in enumerate(magic):
        out.append('    {ArrayView<const DeviceMatcher>(kMagic%dMatchers), ArrayView<const MagicRegister>(kMagic%dRegisters)},' % (i, i))
    out += ['};', '']

    out += ['// ---- Section 4: UBWC per SoC. version 0: no UBWC (A702 / A704).',
            'inline constexpr uint32_t kUbwcFlagDisableSwizzleLevel2 = 1u << 0;',
            'struct UbwcSocRow {', '  const char* soc;          // machine compatible', '  const char* gpu;          // the GPU column, as written',
            '  uint32_t version;', '  uint8_t highest_bank_bit;', '  uint32_t flags;', '};', 'inline constexpr UbwcSocRow kUbwcSocs[] = {']
    for soc, gpu, version, hbb, flags in ubwc:
        out.append('    {"%s", "%s", 0x%08x, %d, %d},' % (soc, gpu.replace('"', '\\"'), version, hbb, flags))
    out += ['};', '', '}  // namespace hardware::adreno_a6xx::tables', '']
    with open(os.path.join(here, 'AdrenoA6xxTables.hpp'), 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    return len(hwcg), len(protect), len(device), len(magic), len(ubwc), property_count


# ------------------------------------------------------------------------------------------------------------------ device properties (A5)

FRACTIONS = {'FULL': 0, 'HALF': 1, 'QUARTER': 2, 'EIGHTH': 3}


def split_assignments(text):
    out = []
    for part in text.split(','):
        part = part.strip()
        if not part:
            continue
        m = re.match(r'^(\w+)=(.+)$', part)
        if not m:
            fail('property assignment not understood: %r' % part)
        out.append((m.group(1), m.group(2).strip()))
    return out


def property_value(name, text):
    """(kind, value): kind 'bool', 'u32' (integers and KiB sizes in bytes), 'fraction' (FRACTIONS) or 'milli' (decimals x 1000)."""
    if text in ('true', 'false'):
        return 'bool', 1 if text == 'true' else 0
    m = re.match(r'^(\d+) KiB$', text)
    if m:
        return 'u32', int(m.group(1)) * 1024
    if re.match(r'^\d+$', text):
        return 'u32', int(text)
    m = re.match(r'^(\d+)\.(\d{1,3})$', text)
    if m:
        return 'milli', int(m.group(1)) * 1000 + int(m.group(2).ljust(3, '0'))
    if text in FRACTIONS:
        return 'fraction', FRACTIONS[text]
    fail('property %s: value %r not understood' % (name, text))


def parse_templates(body):
    templates = {}
    current = None
    inside = False
    for line in body:
        if line.startswith('### Property templates'):
            inside = True
            continue
        if not inside:
            continue
        if line.startswith('### '):
            break
        m = re.match(r'^- `(\w+)`: (.*)$', line)
        if m:
            current = m.group(1)
            templates[current] = m.group(2)
            continue
        if current is not None and line.startswith('  '):
            templates[current] += ' ' + line.strip()
            continue
        current = None
    if sorted(templates) != ['a6xx_base', 'a6xx_gen1', 'a6xx_gen1_low', 'a6xx_gen2', 'a6xx_gen3', 'a6xx_gen4']:
        fail('property templates: %r' % sorted(templates))
    return {name: split_assignments(text) for name, text in templates.items()}


def resolve_properties(device_rows, templates):
    """Applies each row's templates and override() in order (later ones win). Returns the property kinds and one dict per row."""
    kinds = {}
    resolved = []
    for row in device_rows:
        spec = row[1]
        values = {}
        override = re.search(r'override\((.*)\)$', spec)
        names = [n.strip() for n in (spec[:override.start()] if override else spec).split(',') if n.strip()]
        steps = []
        for name in names:
            if name not in templates:
                fail('unknown property template %r' % name)
            steps += templates[name]
        if override:
            steps += split_assignments(override.group(1))
        for key, text in steps:
            kind, value = property_value(key, text)
            if kinds.setdefault(key, kind) != kind:
                fail('property %s has two kinds' % key)
            values[key] = value
        resolved.append(values)
    return kinds, resolved


def write_properties(out, kinds, resolved):
    names = sorted(kinds, key=lambda n: (kinds[n] != 'bool', n.lower()))
    out += ['// ---- Section 3, resolved: every property of the templates and override() lists, applied in order to each device-table row (later',
            '// assignments win). A property no template of a row names is false / 0. Sizes ("64 KiB") are bytes; fractions are kCcuFraction*;',
            '// decimals ("1.0") are thousandths.',
            'inline constexpr uint8_t kCcuFractionFull = 0, kCcuFractionHalf = 1, kCcuFractionQuarter = 2, kCcuFractionEighth = 3;',
            'struct DeviceProperties {']
    for n in names:
        ctype = {'bool': 'bool', 'u32': 'uint32_t', 'fraction': 'uint8_t', 'milli': 'uint32_t'}[kinds[n]]
        out.append('  %s %s;%s' % (ctype, n, '   // thousandths' if kinds[n] == 'milli' else ''))
    out += ['};', 'inline constexpr DeviceProperties kDeviceProperties[] = {']
    for values in resolved:
        cells = []
        for n in names:
            v = values.get(n, 0)
            cells.append(('true' if v else 'false') if kinds[n] == 'bool' else str(v))
        out.append('    {%s},' % ', '.join(cells))
    out += ['};', 'static_assert(sizeof(kDeviceProperties) / sizeof(kDeviceProperties[0]) == sizeof(kDeviceTable) / sizeof(kDeviceTable[0]));', '']
    return len(names)


# ----------------------------------------------------------------------------------------------------------------------------- formats (J1)

# Bytes per block, block size and planes of the API formats, derived from their names (the bit widths each name spells out, the
# compressed-format block sizes): Formats.md lists the hardware codes, not the sizes.
COMPRESSED = {  # name prefix -> bytes per 4x4 block
    'ETC1_RGB8': 8, 'ETC2_RGB8': 8, 'ETC2_SRGB8': 8, 'ETC2_RGB8A1': 8, 'ETC2_SRGB8A1': 8, 'ETC2_RGBA8': 16, 'ETC2_SRGBA8': 16,
    'ETC2_R11_UNORM': 8, 'ETC2_R11_SNORM': 8, 'ETC2_RG11_UNORM': 16, 'ETC2_RG11_SNORM': 16,
    'DXT1_RGB': 8, 'DXT1_SRGB': 8, 'DXT1_RGBA': 8, 'DXT1_SRGBA': 8, 'DXT3_RGBA': 16, 'DXT3_SRGBA': 16, 'DXT5_RGBA': 16, 'DXT5_SRGBA': 16,
    'BPTC_RGBA_UNORM': 16, 'BPTC_SRGBA': 16, 'BPTC_RGB_FLOAT': 16, 'BPTC_RGB_UFLOAT': 16,
    'RGTC1_UNORM': 8, 'RGTC1_SNORM': 8, 'RGTC2_UNORM': 16, 'RGTC2_SNORM': 16, 'LATC1_UNORM': 8, 'LATC1_SNORM': 8, 'LATC2_UNORM': 16,
    'LATC2_SNORM': 16,
}
# Packed 4:2:2 (two pixels share one 4-byte block) and planar YUV (bytes per pixel of each plane; planes after the first are 2 x 2
# subsampled).
PACKED_422 = ('G8B8_G8R8_UNORM', 'B8G8_R8G8_UNORM', 'YUYV')
PLANAR = {'NV12': (1, 2), 'R8_G8B8_420_UNORM': (1, 2), 'G8_B8R8_420_UNORM': (1, 2), 'G8_B8_R8_420_UNORM': (1, 1, 1),
          'X6R10_X6G10X6B10_420_UNORM': (2, 4)}
SPECIAL_BITS = {'Z24_UNORM_S8_UINT': 32, 'Z24_UNORM_S8_UINT_AS_R8G8B8A8': 32, 'Z32_FLOAT_S8X24_UINT': 32, 'X32_S8X24_UINT': 8}
DEPTH = {'Z16_UNORM': 'DEPTH6_16', 'Z24X8_UNORM': 'DEPTH6_24_8', 'X24S8_UINT': 'DEPTH6_24_8', 'Z24_UNORM_S8_UINT': 'DEPTH6_24_8',
         'Z32_FLOAT': 'DEPTH6_32', 'Z32_FLOAT_S8X24_UINT': 'DEPTH6_32'}
STENCIL = ('S8_UINT', 'X24S8_UINT', 'Z24_UNORM_S8_UINT', 'Z32_FLOAT_S8X24_UINT', 'X32_S8X24_UINT')
COMPONENT = re.compile(r'([RGBAXLISZE])(\d+)')

FORMAT_ROW = re.compile(r'^\| (\w+) \| ([^|]+) \| ([^|]+) \| ([^|]+) \| (\w+) \|$')
HW_CELL = re.compile(r'^(\w+) \((0x[0-9a-f]{2})\)$')


def format_sizes(name):
    """(block_bytes, block_w, block_h, components, flags) of an API format name."""
    flags = []
    if name in COMPRESSED:
        return COMPRESSED[name], 4, 4, 0, ['compressed']
    m = re.match(r'^ASTC_(\d+)x(\d+)(_SRGB|_FLOAT)?$', name)
    if m:
        f = ['compressed', 'astc']
        if m.group(3) == '_FLOAT':
            f.append('astc_float')
        return 16, int(m.group(1)), int(m.group(2)), 0, f
    if name in PACKED_422:
        return 4, 2, 1, 3, ['yuv']
    if name in PLANAR:
        return PLANAR[name][0], 1, 1, 1, ['yuv']
    if name == 'Y8_UNORM':
        return 1, 1, 1, 1, ['yuv']
    if name in SPECIAL_BITS:
        bits = SPECIAL_BITS[name]
        comps = 2
    else:
        stem = name.split('_')[0]
        parts = COMPONENT.findall(stem)
        if not parts or ''.join(c + d for c, d in parts) != stem:
            fail('format name %r: no bit widths' % name)
        bits = sum(int(d) for c, d in parts)
        comps = sum(1 for c, d in parts if c not in 'X')
    if bits % 8:
        fail('format %r: %d bits' % (name, bits))
    return bits // 8, 1, 1, comps, flags


def parse_formats():
    lines = read('AdrenoA6xx.Formats.md')
    codes = {}
    swaps = {}
    depths = {}
    text = '\n'.join(lines)
    sec1 = text.split('## 1.')[1].split('## 2.')[0]
    fmt_text = sec1.split('`a3xx_color_swap`')[0]
    for name, value in re.findall(r'(\w+) =\s*(0x[0-9a-f]{2})', fmt_text.replace('\n', ' ')):
        codes[name] = int(value, 16)
    swap_text = sec1.split('`a3xx_color_swap`')[1].split('`a6xx_depth_format`')[0]
    for name, value in re.findall(r'(\w+) = (\d+)', swap_text):
        swaps[name] = int(value)
    depth_text = sec1.split('`a6xx_depth_format`')[1]
    for name, value in re.findall(r'(DEPTH6_\w+) = (\d+)', depth_text):
        depths[name] = int(value)
    rows = []
    for line in lines:
        m = FORMAT_ROW.match(line)
        if not m or m.group(1) == 'API':
            continue
        cells = []
        for cell in (m.group(2).strip(), m.group(3).strip(), m.group(4).strip()):
            if cell == '-':
                cells.append(None)
                continue
            c = HW_CELL.match(cell)
            if not c or codes.get(c.group(1)) != int(c.group(2), 16):
                fail('format cell %r does not match section 1' % cell)
            cells.append(c.group(1))
        if m.group(5) not in swaps:
            fail('swap %r' % m.group(5))
        rows.append((m.group(1), cells, m.group(5)))
    if len(codes) != 131 or len(swaps) != 4 or len(depths) != 4 or len(rows) != 292:
        fail('formats: %d codes, %d swaps, %d depth formats, %d rows' % (len(codes), len(swaps), len(depths), len(rows)))
    return codes, swaps, depths, rows


def ident(name):
    return 'k' + name


HW_KINDS = {'UNORM': 'Unorm', 'SNORM': 'Snorm', 'UINT': 'Uint', 'SINT': 'Sint', 'FLOAT': 'Float', 'FIXED': 'Fixed'}
HW_NAME = re.compile(r'^(?:[AL]?\d+_)*[AL]?\d+(?:_X?\d+)*$')


def hardware_channels(codes):
    """The channel layout of every plain hardware format, read from its FMT6 name: the bit width of each channel in name order and the
    number class (the names do not say which end of the packed value the first channel sits at). YUV, compressed, depth/stencil and special formats
    are Other."""
    out = ['// The channels of each plain hardware format, read from its FMT6_* name (widths in name order; X padding has its width but is not',
           '// a component). The 2D engine chooses its internal format class from these (AdrenoA6xx.md 11.9).',
           'enum class ChannelKind : uint8_t { Other, Unorm, Snorm, Uint, Sint, Float, Fixed };',
           'struct HwChannels {', '  uint8_t code;', '  ChannelKind kind;', '  uint8_t channels;      // components that carry data',
           '  uint8_t bits[4];       // width of each component in name order, 0 past the last',
           '  uint8_t total_bits;    // including padding', '  bool padded;           // an X component (8_8_8_X8)', '};',
           'inline constexpr HwChannels kHwChannels[] = {']
    count = 0
    for name, value in sorted(codes.items(), key=lambda kv: kv[1]):
        parts = name.split('_')
        kind = parts[-1]
        body = parts[:-1]
        if kind == 'DEST' and parts[-2] == 'UNORM':   # 10_10_10_2_UNORM_DEST
            kind, body = 'UNORM', parts[:-2]
        if kind not in HW_KINDS or not body or not all(re.match(r'^[ALXE]?\d+$', b) for b in body):
            out.append('    {0x%02x, ChannelKind::Other, 0, {0, 0, 0, 0}, 0, false},   // %s' % (value, name))
            count += 1
            continue
        widths = [int(re.sub(r'^[ALXE]', '', b)) for b in body]
        padded = any(b.startswith('X') for b in body)
        shared = any(b.startswith('E') for b in body)   # 9_9_9_E5: a shared exponent
        if len(widths) > 4:
            fail('hardware format %s: %d channels' % (name, len(widths)))
        channels = sum(1 for b in body if not b.startswith('X'))
        k = 'Other' if shared else HW_KINDS[kind]
        bits = (widths + [0, 0, 0, 0])[:4]
        out.append('    {0x%02x, ChannelKind::%s, %d, {%s}, %d, %s},   // %s' % (value, k, channels, ', '.join(str(b) for b in bits),
                                                                         sum(widths), 'true' if padded else 'false', name))
        count += 1
    out += ['};', 'inline constexpr uint32_t kHwChannelRows = %d;' % count, '']
    return out


def write_formats(codes, swaps, depths, rows):
    out = [LICENSE, '',
           '// The format table of docs/Hardware/Qualcomm/AdrenoA6xx.Formats.md (hardware format and swap codes, the API-format rows). Generated from',
           '// that document by generate_tables.py beside this file; do not edit by hand. The rules that override the table (tiled swap, the',
           '// per-part limits, depth formats, GMEM) are applied by AdrenoA6xxFormat.cpp.',
           '//',
           '// Block bytes, block size, component count and planes come from the API format names (the bit widths each name spells out; 4 x 4',
           '// blocks of 8 or 16 bytes for ETC, DXT, RGTC/LATC and BPTC, 16 bytes for ASTC) because the document lists only the hardware codes.',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::adreno_a6xx::formats {', '',
           '// a6xx_format (FMT6_*).', 'namespace fmt6 {']
    for name, value in sorted(codes.items(), key=lambda kv: kv[1]):
        out.append('inline constexpr uint8_t %s = 0x%02x;' % (ident(name), value))
    out += ['}  // namespace fmt6', '']
    out += hardware_channels(codes)
    out += ['// a3xx_color_swap.', 'namespace swap {']
    for name, value in sorted(swaps.items(), key=lambda kv: kv[1]):
        out.append('inline constexpr uint8_t %s = %d;' % (ident(name), value))
    out += ['}  // namespace swap', '', '// a6xx_depth_format.', 'namespace depth {']
    for name, value in sorted(depths.items(), key=lambda kv: kv[1]):
        out.append('inline constexpr uint8_t %s = %d;' % (ident(name), value))
    out += ['}  // namespace depth', '',
            'enum class ApiFormat : uint16_t {']
    for name, cells, swap in rows:
        out.append('  %s,' % name)
    out += ['  Count', '};', '',
            'inline constexpr uint16_t kFlagSrgb = 1u << 0, kFlagCompressed = 1u << 1, kFlagAstc = 1u << 2, kFlagAstcFloat = 1u << 3,',
            '                          kFlagBptc = 1u << 4, kFlagYuv = 1u << 5, kFlagDepth = 1u << 6, kFlagStencil = 1u << 7,',
            '                          kFlagSeparateStencil = 1u << 8, kFlagTwoChannel8 = 1u << 9, kFlagScaled = 1u << 10;',
            'inline constexpr uint8_t kNoFormat = 0xff;   // "-": not supported for that use (also fmt6::kNONE)',
            'struct FormatRow {',
            '  const char* name;',
            '  uint8_t vertex, texture, color;   // fmt6 codes or kNoFormat',
            '  uint8_t swap;',
            '  uint8_t depth;                    // depth:: code; kDEPTH6_NONE for colour formats',
            '  uint8_t block_bytes;              // bytes per block of the first plane',
            '  uint8_t block_w, block_h;         // pixels per block (1 x 1 for uncompressed formats)',
            '  uint8_t components;               // channels that carry data (X padding excluded; 0 for compressed formats)',
            '  uint8_t planes;                   // 1, or 2 / 3 for planar YUV',
            '  uint8_t plane_bytes[3];           // bytes per pixel of each plane (planes after the first are 2 x 2 subsampled)',
            '  uint16_t flags;                   // kFlag*',
            '};', 'inline constexpr FormatRow kFormatRows[] = {']
    counts = {'rows': 0}
    for name, cells, swap in rows:
        size, bw, bh, comps, flags = format_sizes(name)
        if 'SRGB' in name:
            flags.append('srgb')
        if name.startswith('BPTC_'):
            flags.append('bptc')
        if name in DEPTH:
            flags.append('depth')
        if name in STENCIL:
            flags.append('stencil')
        if name in ('Z32_FLOAT_S8X24_UINT', 'X32_S8X24_UINT'):
            flags.append('separate_stencil')
        if 'SCALED' in name:
            flags.append('scaled')
        if size == 2 and comps == 2 and 'yuv' not in flags:
            flags.append('two_channel_8')
        planes = PLANAR.get(name, (size,))
        flag_expr = ' | '.join('kFlag' + pascal(f) for f in flags) or '0'
        codes_expr = ', '.join('fmt6::' + ident(c) if c else 'kNoFormat' for c in cells)
        plane_expr = ', '.join(str(b) for b in (list(planes) + [0, 0, 0])[:3])
        out.append('    {"%s", %s, swap::%s, depth::%s, %d, %d, %d, %d, %d, {%s}, %s},'
                   % (name, codes_expr, ident(swap), ident(DEPTH.get(name, 'DEPTH6_NONE')), size, bw, bh, comps, len(planes),
                      plane_expr, flag_expr))
        counts['rows'] += 1
    out += ['};',
            'static_assert(sizeof(kFormatRows) / sizeof(kFormatRows[0]) == static_cast<unsigned>(ApiFormat::Count));', '',
            '}  // namespace hardware::adreno_a6xx::formats', '']
    with open(os.path.join(here, 'AdrenoA6xxFormatTable.hpp'), 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    return len(codes), counts['rows']


# --------------------------------------------------------------------------------------------------------------------------- descriptors (J4)

DESCRIPTORS = [  # heading prefix in AdrenoA6xx.CpAndDescriptors.md -> namespace, dwords
    ('Sampler descriptor (A6XX_TEX_SAMP)', 'samp', 4),
    ('Texture / image memory-object descriptor (A6XX_TEX_MEMOBJ)', 'memobj', 16),
    ('Uniform buffer descriptor (A6XX_UBO)', 'ubo', 2),
]
DESC_FIELD = re.compile(r'`(\w+)` \[(\d+)(?::(\d+))?\]( \(([^)]*)\))?')


def parse_descriptors():
    lines = read('AdrenoA6xx.CpAndDescriptors.md')
    result = []
    for heading, ns, dwords in DESCRIPTORS:
        start = None
        for i, line in enumerate(lines):
            if line.startswith('## ' + heading):
                start = i
                break
        if start is None:
            fail('descriptor heading %r not found' % heading)
        fields = []
        seen = set()
        rows = 0
        for line in lines[start + 1:]:
            if line.startswith('## '):
                break
            m = ROW.match(line)
            if not m:
                continue
            rows += 1
            dword = int(m.group(1), 16)
            for f in DESC_FIELD.finditer(m.group(5)):
                name = f.group(1)
                hi = int(f.group(2))
                lo = int(f.group(3)) if f.group(3) is not None else hi
                if lo > hi:
                    hi, lo = lo, hi
                notes = f.group(5) or ''
                shift = re.search(r'value>>(\d+)', notes)
                if name in seen:
                    fail('descriptor %s: field %s twice' % (ns, name))
                seen.add(name)
                fields.append((name, dword, lo, hi - lo + 1, int(shift.group(1)) if shift else 0))
        if rows != dwords:
            fail('descriptor %s: %d dwords' % (ns, rows))
        result.append((ns, dwords, fields))
    return result


def write_descriptors(descriptors):
    out = [LICENSE, '',
           '// The descriptor layouts of docs/Hardware/Qualcomm/AdrenoA6xx.CpAndDescriptors.md (sampler, texture / image memory object, UBO): every field',
           '// with its dword, bit position and width. Generated from that document by generate_tables.py beside this file; do not edit by hand.',
           '// value_shift is the register database\'s "value>>N" note; AdrenoA6xx.md 11.11 says where Mesa stores another unit (the flag-buffer',
           '// array pitch is bytes >> 6), so AdrenoA6xxDescriptors.cpp does not apply it blindly.',
           '#pragma once', '#include <stdint.h>', '',
           'namespace hardware::adreno_a6xx::desc {', '',
           'struct DescField {', '  uint8_t dword;', '  uint8_t shift;', '  uint8_t bits;', '  uint8_t value_shift;',
           '  constexpr uint32_t mask() const { return (bits >= 32 ? 0xffffffffu : ((1u << bits) - 1u)) << shift; }',
           '  constexpr uint32_t max() const { return bits >= 32 ? 0xffffffffu : (1u << bits) - 1u; }',
           '};', '']
    total = 0
    for ns, dwords, fields in descriptors:
        out.append('namespace %s {' % ns)
        out.append('inline constexpr uint32_t kDwords = %d;' % dwords)
        for name, dword, lo, bits, shift in fields:
            out.append('inline constexpr DescField k%s{%d, %d, %d, %d};' % (pascal(name), dword, lo, bits, shift))
            total += 1
        out.append('}  // namespace %s' % ns)
        out.append('')
    out += ['}  // namespace hardware::adreno_a6xx::desc', '']
    with open(os.path.join(here, 'AdrenoA6xxDescriptorFields.hpp'), 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    return total


# ------------------------------------------------------------------------------------------------------------------ performance counters (K1)

PERF_LIST = re.compile(r'^- `a6xx_(\w+)_perfcounter_select`: (.*)$')
PERF_PAIR = re.compile(r'(PERF_\w+) = (\d+)')


def parse_perfcounters(register_rows):
    lines = read('AdrenoA6xx.CpAndDescriptors.md')
    start = None
    for i, line in enumerate(lines):
        if line.startswith('## Performance-counter selectors'):
            start = i
            break
    if start is None:
        fail('performance-counter heading not found')
    lists = []
    current = None
    for line in lines[start + 1:]:
        if line.startswith('## '):
            break
        m = PERF_LIST.match(line)
        if m:
            current = [m.group(1), m.group(2)]
            lists.append(current)
        elif current is not None and line.startswith('  '):
            current[1] += ' ' + line.strip()
        else:
            current = None
    gpu = [r for r in register_rows if r[0] == 'gpu']
    groups = []
    for block, text in lists:
        # The countable names are wrapped anywhere in the document, a name or "= N" may be split over two lines: join and re-split.
        text = re.sub(r'\s+', ' ', text)
        pairs = [(name, int(value)) for name, value in PERF_PAIR.findall(text)]
        if not pairs:
            fail('perfcounter list %s is empty' % block)
        if len(set(v for _, v in pairs)) != len(pairs) or len(set(n for n, _ in pairs)) != len(pairs):
            fail('perfcounter list %s repeats a name or value' % block)
        upper = block.upper()
        counters = [r for r in gpu if r[2].startswith('RBBM_PERFCTR_%s[' % upper)]
        selects = [r for r in gpu if re.match(r'^\w+_PERFCTR_%s_SEL\[' % upper, r[2])]
        if len(counters) != 1 or len(selects) != 1:
            fail('perfcounter block %s: %d counter arrays, %d select arrays' % (block, len(counters), len(selects)))
        counter, select = counters[0], selects[0]
        if counter[7] != 2 or select[7] != 1 or counter[6] != select[6]:
            fail('perfcounter block %s: counters %d stride %d, selects %d stride %d' % (block, counter[6], counter[7], select[6], select[7]))
        groups.append((block, select[1], select[2].split('[')[0], counter[1], counter[6], pairs))
    return groups


def write_perfcounters(groups):
    out = [LICENSE, '',
           '// The performance-counter groups of the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoA6xx.CpAndDescriptors.md, "Performance-counter',
           '// selectors", with the select and counter arrays of AdrenoA6xx.Registers.md): per block the select array (one countable per',
           '// counter), the 64-bit RBBM_PERFCTR_<block> counter pairs (stride 2, low dword first) and every countable of its list. Generated by',
           '// generate_tables.py beside this file; do not edit by hand.',
           '#pragma once', '#include <stdint.h>', '#include "Utility/ArrayView.hpp"', '',
           'namespace hardware::adreno_a6xx::perf {', '',
           'struct Countable {', '  const char* name;', '  uint16_t value;', '};', '',
           'struct Group {',
           '  const char* name;          // the block, as the select enum names it',
           '  const char* select_name;   // the select array',
           '  uint32_t select_reg;       // dword offset of select 0 (stride 1)',
           '  uint32_t counter_reg;      // dword offset of counter 0 low (stride 2)',
           '  uint8_t counters;',
           '  ArrayView<const Countable> countables;   // in value order',
           '};', '']
    out.append('enum class GroupId : uint8_t {')
    out.append('  ' + ', '.join(pascal(b) for b, *_ in groups) + ',')
    out.append('  Count,')
    out.append('};')
    out.append('')
    total = 0
    for block, sel_off, sel_name, ctr_off, count, pairs in groups:
        pairs = sorted(pairs, key=lambda p: p[1])
        out.append('inline constexpr Countable k%sCountables[] = {' % pascal(block))
        for name, value in pairs:
            out.append('    {"%s", %d},' % (name, value))
            total += 1
        out.append('};')
    out.append('')
    out.append('inline constexpr Group kGroups[] = {')
    for block, sel_off, sel_name, ctr_off, count, pairs in groups:
        out.append('    {"%s", "%s", 0x%05x, 0x%05x, %d, ArrayView<const Countable>(k%sCountables)},   // %d'
                   % (block.upper(), sel_name, sel_off, ctr_off, count, pascal(block), len(pairs)))
    out.append('};')
    out.append('static_assert(sizeof(kGroups) / sizeof(kGroups[0]) == static_cast<unsigned>(GroupId::Count));')
    out.append('inline constexpr uint32_t kCountableRows = %d;' % total)
    out += ['', '}  // namespace hardware::adreno_a6xx::perf', '']
    with open(os.path.join(here, 'AdrenoA6xxPerfCounterTable.hpp'), 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    return len(groups), total


# ---------------------------------------------------------------------------------------------------------------------------------- snapshot

RANGE = re.compile(r'0x([0-9a-fA-F]+)(?:-0x([0-9a-fA-F]+))?')
CLUSTER_IDS = re.compile(r'Cluster ids: (.*?)\.')
CLUSTER_ROW = re.compile(r'^\| (\w+) \| (?:RB_SUB_BLOCK_SEL_CNTL_CD = (0x[0-9a-f]+)|-) \| (.*) \|$')
DBGAHB_ROW = re.compile(r'^\| (\w+) \| (0x[0-9a-fA-F]+) \| (0x[0-9a-fA-F]+) \| (.*) \|$')
HLSQ_ROW = re.compile(r'^\| (0x[0-9a-fA-F]+) \| (0x[0-9a-fA-F]+) \| (.*) \|$')
SHADER_ROW = re.compile(r'^\| A6XX_(\w+) \| (0x[0-9a-f]+) \| (0x[0-9a-f]+) \|$')
PLAIN_LIST = re.compile(r'^- `(\w+)`: (.*)$')
BLOCK_ID = re.compile(r'(\w+) = (0x[0-9a-f]+)')
BLOCK_LIST = re.compile(r'^- `(\w+)` \(([^)]*)\): (.*)$')
BLOCK_ENTRY = re.compile(r'(\w+) (0x[0-9a-f]+)')


def ranges_of(text):
    out = []
    for m in RANGE.finditer(text):
        first = int(m.group(1), 16)
        last = int(m.group(2), 16) if m.group(2) else first
        if last < first:
            fail('bad range %s' % m.group(0))
        out.append((first, last))
    if not out:
        fail('no ranges in %r' % text)
    return out


def subsections(lines):
    """Splits a section by '### ' heading; a list item's continuation lines (indented) are joined to the item."""
    joined = []
    for line in lines:
        if line.startswith('  ') and joined and joined[-1].startswith('- '):
            joined[-1] += ' ' + line.strip()
        else:
            joined.append(line)
    result, current = {}, None
    for line in joined:
        if line.startswith('### '):
            current = line[4:].strip()
            result[current] = []
        elif current is not None:
            result[current].append(line)
    return result


def parse_snapshot():
    part = sections(read('AdrenoA6xx.Tables.md'))['5. Debug and crash-dump register lists']
    sub = subsections(part)
    clusters_body = sub['Cluster registers (read through CP_APERTURE_CNTL_CD)']
    ids = None
    for line in clusters_body:
        m = CLUSTER_IDS.search(line)
        if m:
            ids = [(n, int(v)) for n, v in (item.strip().split(' ') for item in m.group(1).split(','))]
    if not ids:
        fail('no cluster ids')
    id_of = dict(ids)
    clusters = []
    for line in clusters_body:
        m = CLUSTER_ROW.match(line)
        if m and m.group(1) in id_of:
            clusters.append((m.group(1), int(m.group(2), 16) if m.group(2) else None, ranges_of(m.group(3))))
    dbgahb = []
    for line in sub['HLSQ debug-AHB clusters (read through HLSQ_DBG_READ_SEL / HLSQ_DBG_AHB_READ_APERTURE)']:
        m = DBGAHB_ROW.match(line)
        if m and m.group(1) in id_of:
            dbgahb.append((m.group(1), int(m.group(2), 16), int(m.group(3), 16), ranges_of(m.group(4))))
    hlsq = []
    for line in sub['HLSQ debug register lists']:
        m = HLSQ_ROW.match(line)
        if m:
            hlsq.append((int(m.group(1), 16), int(m.group(2), 16), ranges_of(m.group(3))))
    shaders = []
    for line in sub['Shader / state RAM blocks']:
        m = SHADER_ROW.match(line)
        if m:
            shaders.append((m.group(1), int(m.group(2), 16), int(m.group(3), 16)))
    plain = []
    for line in sub['Plain register lists']:
        m = PLAIN_LIST.match(line)
        if m:
            plain.append((m.group(1), ranges_of(m.group(2))))
    body = ' '.join(sub['Debug-bus block ids'])
    lists_at = body.find('Block lists')
    block_ids = [(n, int(v, 16)) for n, v in BLOCK_ID.findall(body[:lists_at])]
    known = dict(block_ids)
    block_lists = []
    for line in sub['Debug-bus block ids']:
        m = BLOCK_LIST.match(line)
        if m:
            entries = [(n, int(c, 16)) for n, c in BLOCK_ENTRY.findall(m.group(3))]
            for n, _ in entries:
                if n not in known:
                    fail('debug-bus block %s has no id' % n)
            block_lists.append((m.group(1), entries))
    # Counts the companion states or that its lists show (a list cut short by a parsing mistake fails here).
    expected_blocks = {'a6xx_debugbus_blocks': 39, 'a6xx_cx_debugbus_blocks': 2, 'a650_debugbus_blocks': 13}
    for name, entries in block_lists:
        if expected_blocks.get(name) != len(entries):
            fail('%s: %d blocks' % (name, len(entries)))
    if sum(r[1] - r[0] + 1 for name, rs in plain if name == 'a6xx_registers' for r in rs) < 1000:
        fail('a6xx_registers cut short')
    return ids, clusters, dbgahb, hlsq, shaders, plain, block_ids, block_lists


def write_ranges(out, name, ranges):
    out.append('inline constexpr Range %s[] = {%s};' % (name, ', '.join('{0x%05x, 0x%05x}' % r for r in ranges)))


def write_snapshot(parsed):
    ids, clusters, dbgahb, hlsq, shaders, plain, block_ids, block_lists = parsed
    out = [LICENSE, '',
           '// The debug and crash-dump register lists of the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoA6xx.Tables.md section 5): the cluster',
           '// registers read through CP_APERTURE_CNTL_CD, the HLSQ debug-AHB clusters and register lists read through HLSQ_DBG_READ_SEL, the',
           '// shader and state RAM blocks, the plain register lists and the debug-bus blocks. Ranges are inclusive dword offsets. Generated by',
           '// generate_tables.py beside this file; do not edit by hand.',
           '#pragma once', '#include <stdint.h>', '#include "Utility/ArrayView.hpp"', '',
           'namespace hardware::adreno_a6xx::snapshot {', '',
           'struct Range {', '  uint32_t first, last;', '  uint32_t count() const { return last - first + 1; }', '};', '',
           '// The cluster ids of the crash-dump lists (CP_APERTURE_CNTL_CD bits 15:8).',
           'enum class ClusterId : uint8_t {']
    out.append('  ' + ', '.join('%s = %d' % (pascal(n), v) for n, v in ids) + ',')
    out += ['};', '',
            'struct Cluster {', '  ClusterId id;', '  bool has_select;      // RB_SUB_BLOCK_SEL_CNTL_CD is written first', '  uint32_t select;',
            '  ArrayView<const Range> ranges;', '};']
    for i, (name, select, ranges) in enumerate(clusters):
        write_ranges(out, 'kCluster%dRanges' % i, ranges)
    out.append('inline constexpr Cluster kClusters[] = {')
    for i, (name, select, ranges) in enumerate(clusters):
        out.append('    {ClusterId::%s, %s, 0x%x, kCluster%dRanges},' % (pascal(name), 'true' if select is not None else 'false',
                                                                    select or 0, i))
    out += ['};', '',
            '// HLSQ debug-AHB clusters: HLSQ_DBG_READ_SEL = (state_type + 2 * context) << 8; register R reads at',
            '// HLSQ_DBG_AHB_READ_APERTURE + (R - base / 4).',
            'struct DbgAhbCluster {', '  ClusterId id;', '  uint32_t base;', '  uint32_t state_type;', '  ArrayView<const Range> ranges;', '};']
    for i, (name, base, st, ranges) in enumerate(dbgahb):
        write_ranges(out, 'kDbgAhb%dRanges' % i, ranges)
    out.append('inline constexpr DbgAhbCluster kDbgAhbClusters[] = {')
    for i, (name, base, st, ranges) in enumerate(dbgahb):
        out.append('    {ClusterId::%s, 0x%08x, 0x%02x, kDbgAhb%dRanges},' % (pascal(name), base, st, i))
    out += ['};', '',
            '// HLSQ debug register lists (one context: HLSQ_DBG_READ_SEL = state_type << 8).',
            'struct HlsqRegisters {', '  uint32_t base;', '  uint32_t state_type;', '  ArrayView<const Range> ranges;', '};']
    for i, (base, st, ranges) in enumerate(hlsq):
        write_ranges(out, 'kHlsq%dRanges' % i, ranges)
    out.append('inline constexpr HlsqRegisters kHlsqRegisters[] = {')
    for i, (base, st, ranges) in enumerate(hlsq):
        out.append('    {0x%08x, 0x%02x, kHlsq%dRanges},' % (base, st, i))
    out += ['};', '',
            '// Shader and state RAM blocks: HLSQ_DBG_READ_SEL = (type << 8) | bank for banks 0..2, `dwords` per bank from the aperture.',
            'inline constexpr uint32_t kShaderBanks = 3;',
            'struct ShaderBlock {', '  const char* name;', '  uint8_t type;', '  uint32_t dwords;', '};',
            'inline constexpr ShaderBlock kShaderBlocks[] = {']
    for name, t, n in shaders:
        out.append('    {"%s", 0x%02x, 0x%x},' % (name, t, n))
    out += ['};', '', '// The plain register lists.']
    for name, ranges in plain:
        write_ranges(out, 'k%s' % pascal(name), ranges)
    out += ['', '// Debug-bus blocks (DBGC_CFG_DBGBUS_SEL_A..D bits 15:8) and the lists a crash dumper reads.',
            'enum class DebugBusBlock : uint8_t {']
    out.append('  ' + ', '.join('%s = 0x%02x' % (pascal(n), v) for n, v in block_ids) + ',')
    out += ['};', 'struct DebugBusEntry {', '  DebugBusBlock block;', '  uint16_t count;   // indices (bits 7:0 of the select)', '};']
    for name, entries in block_lists:
        out.append('inline constexpr DebugBusEntry k%s[] = {' % pascal(name))
        line = '   '
        for n, c in entries:
            item = ' {DebugBusBlock::%s, 0x%x},' % (pascal(n), c)
            if len(line) + len(item) > 140:
                out.append(line)
                line = '   '
            line += item
        out.append(line)
        out.append('};')
    total = sum(r[1] - r[0] + 1 for _, _, rs in clusters for r in rs)
    out += ['', 'inline constexpr uint32_t kClusterRegisters = %d;   // per context, every row' % total,
            '', '}  // namespace hardware::adreno_a6xx::snapshot', '']
    with open(os.path.join(here, 'AdrenoA6xxSnapshotTables.hpp'), 'w', encoding='utf-8') as handle:
        handle.write('\n'.join(out))
    return len(clusters), len(dbgahb), len(hlsq), len(shaders), len(plain), len(block_ids), len(block_lists)


if __name__ == '__main__':
    register_rows = parse_registers()
    totals = write_registers(register_rows)
    counts = write_tables()
    print('AdrenoA6xxRegisters.hpp: %s' % ', '.join('%s %d' % t for t in totals))
    print('AdrenoA6xxTables.hpp: %d HWCG digests, %d protect tables, %d device rows, %d magic sets, %d UBWC rows, %d device properties' % counts)
    print('AdrenoA6xxFormatTable.hpp: %d hardware formats, %d API formats' % write_formats(*parse_formats()))
    print('AdrenoA6xxDescriptorFields.hpp: %d fields' % write_descriptors(parse_descriptors()))
    print('AdrenoA6xxPerfCounterTable.hpp: %d groups, %d countables' % write_perfcounters(parse_perfcounters(register_rows)))
    print('AdrenoA6xxSnapshotTables.hpp: %d clusters, %d debug-AHB clusters, %d HLSQ lists, %d shader blocks, %d plain lists, %d debug-bus blocks, %d block lists' % write_snapshot(parse_snapshot()))

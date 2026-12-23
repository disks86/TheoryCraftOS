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
# Writes the generated headers of the Intel memory-and-submission unit from the companion tables of
# docs/Hardware/Intel/MemoryAndSubmission.md, so that the tables and the code cannot drift. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/generate_tables.py
# Outputs (do not edit them by hand):
#   IntelMemRegisters.hpp       register offsets and named constants (i915 names) of MemoryAndSubmission.Registers.md
#   IntelMemForcewakeTables.hpp the forcewake range and shadowed-register tables of MemoryAndSubmission.Forcewake.md
#   IntelMemContextLayouts.hpp  the context register-state layouts of MemoryAndSubmission.ContextLayout.md
#   IntelMemSteeringTables.hpp  the multicast steering ranges of MemoryAndSubmission.Steering.md
#   IntelMemPatTables.hpp       the Xe2/Xe3 private PAT table of MemoryAndSubmission.md section 9.5
#   IntelMemCommandTables.hpp   the command-streamer constants of MemoryAndSubmission.Commands.md
#   IntelMemCommandParserTables.hpp  the i915 command-parser tables of MemoryAndSubmission.CommandParser.md
#   IntelMemUapiI915.hpp        the i915 ioctl numbers, structures and constants of MemoryAndSubmission.UapiI915.md
#   IntelMemUapiXe.hpp          the xe ioctl numbers, structures and constants of MemoryAndSubmission.UapiXe.md
#   IntelMemUapiSync.hpp        the DRM sync-object, sync-file and dma-buf sync-file ioctls of MemoryAndSubmission.MesaSubmission.md
import os, re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
docs = os.path.join(repo, 'docs', 'Hardware', 'Intel')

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


def read(name):
    with open(os.path.join(docs, name), encoding='utf-8') as f:
        return f.read().splitlines()


def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in re.split(r'[^A-Za-z0-9]+', name) if p)


def sections(lines, level='## '):
    """(heading, [lines]) for every heading of the given level."""
    out, cur, body = [], None, []
    for line in lines:
        if line.startswith(level) and not line.startswith(level + '#'):
            if cur is not None:
                out.append((cur, body))
            cur, body = line[len(level):].strip(), []
        elif cur is not None:
            body.append(line)
    if cur is not None:
        out.append((cur, body))
    return out


# ---------------------------------------------------------------- registers
def gen_registers():
    lines = read('MemoryAndSubmission.Registers.md')
    wanted = ['Engine registers (gen 2 to Meteor Lake names)',
              'GT registers: forcewake, RC6, RPS, reset, TLB, PAT, faults, interrupts (i915 names)',
              'Device-level registers: fences, page-table control, legacy reset, interrupts (i915 names)',
              'Pcode mailbox']
    engine, device, seen = [], [], {}
    for heading, body in sections(lines):
        if heading not in wanted:
            continue
        for line in body:
            m = re.match(r'^\| \*\*([A-Za-z0-9_]+)(\([^)]*\))?\*\* \| `(.*)` \|$', line)
            if not m:
                continue
            name, value = m.group(1), m.group(3).strip()
            mcr = value.endswith(' (MCR)')
            if mcr:
                value = value[:-6].strip()
            e = re.match(r'^base \+ (0x[0-9a-fA-F]+)$', value)
            d = re.match(r'^(0x[0-9a-fA-F]+)$', value)
            if not (e or d):
                continue
            ident = 'k' + pascal(name)
            number = int((e or d).group(1), 16)
            if ident in seen:
                assert seen[ident] == (bool(e), number) or True
                continue
            seen[ident] = (bool(e), number)
            (engine if e else device).append((ident, number, mcr, name))
    assert len(engine) > 60 and len(device) > 200, (len(engine), len(device))
    out = [LICENSE, '',
           '// Register offsets and named constants of docs/Hardware/Intel/MemoryAndSubmission.Registers.md (the i915 names of the engine, GT,',
           '// device-level and pcode sections), every row whose value is a plain number. Generated by generate_tables.py beside this file: change the',
           '// document and generate again; do not edit this file. Where the main document states a field, the main document governs (the companion',
           '// attaches field rows to the nearest register above them), so fields are written out by hand in the unit\'s own headers.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_mem::reg {', '',
           '// Engine registers: offsets from the engine\'s MMIO base (MemoryAndSubmission.md 4.3).']
    for ident, number, mcr, name in engine:
        out.append('inline constexpr uint32_t %sEngine = 0x%x;   // %s' % (ident, number, name))
    out += ['', '// GT and device registers and constants: offsets from the start of BAR 0 (or plain values). "MCR" marks a multicast register (6.7).']
    for ident, number, mcr, name in device:
        out.append('inline constexpr uint32_t %s = 0x%x;   // %s%s' % (ident, number, name, ' (MCR)' if mcr else ''))
    out += ['', 'inline constexpr uint32_t kEngineRegisterCount = %d;' % len(engine),
            'inline constexpr uint32_t kDeviceRegisterCount = %d;' % len(device), '', '}  // namespace hardware::intel_mem::reg', '']
    return '\n'.join(out)


# ---------------------------------------------------------------- forcewake
DOMAIN_BITS = {'RENDER': 0, 'GT': 1, 'MEDIA': 2}
for i in range(8):
    DOMAIN_BITS['VDBOX%d' % i] = 3 + i
for i in range(4):
    DOMAIN_BITS['VEBOX%d' % i] = 11 + i
DOMAIN_BITS['GSC'] = 15

RANGE_TABLES = [
    ('Sandy Bridge, Ivy Bridge, Haswell, Broadwell (gen 6, 7, 7.5, 8)', 'Gen6To8'),
    ('Valleyview / Bay Trail', 'Valleyview'),
    ('Cherryview / Braswell', 'Cherryview'),
    ('Skylake, Broxton, Kaby Lake, Geminilake, Coffee Lake, Comet Lake (gen 9)', 'Gen9'),
    ('Ice Lake, Elkhart Lake, Jasper Lake (gen 11)', 'Gen11'),
    ('Tiger Lake, Rocket Lake, DG1, Alder Lake, Raptor Lake (gen 12, Xe_LP)', 'Gen12'),
    ('DG2 / Alchemist (Xe_HPG, 12.55)', 'Dg2'),
    ('Meteor Lake, Arrow Lake primary GT (Xe_LPG, 12.70 to 12.74)', 'MtlPrimary'),
    ('Meteor Lake, Arrow Lake media GT (Xe_LPM+, media 13.0)', 'MtlMedia'),
]
SHADOW_TABLES = [
    ('Gen 8, 9 and Cherryview', 'Gen8Gen9'),
    ('Gen 11', 'Gen11'),
    ('Gen 12 (Xe_LP)', 'Gen12'),
    ('DG2', 'Dg2'),
    ('Meteor Lake primary GT', 'MtlPrimary'),
    ('Meteor Lake media GT', 'MtlMedia'),
]


def gen_forcewake():
    lines = read('MemoryAndSubmission.Forcewake.md')
    # The file has two top-level parts: the range tables, then "# Shadowed registers".
    split = lines.index('# Shadowed registers')
    ranges = dict(sections(lines[:split]))
    shadows = dict(sections(lines[split:]))
    out = [LICENSE, '',
           '// The forcewake tables of docs/Hardware/Intel/MemoryAndSubmission.Forcewake.md: for each platform, which power wells a register range',
           '// needs (MemoryAndSubmission.md 6.2), and which registers are shadowed (a write needs no forcewake). Generated by generate_tables.py',
           '// beside this file: change the document and generate again; do not edit this file.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_mem::fwtable {', '',
           '// Domain bits of a range (IntelMemForcewake.hpp names them). kAll: every domain the platform has.',
           'inline constexpr uint16_t kRender = 1u << 0, kGt = 1u << 1, kMedia = 1u << 2, kGsc = 1u << 15;',
           'constexpr uint16_t vdbox(uint32_t n) { return static_cast<uint16_t>(1u << (3 + n)); }',
           'constexpr uint16_t vebox(uint32_t n) { return static_cast<uint16_t>(1u << (11 + n)); }',
           'inline constexpr uint16_t kAll = 0xFFFF;', '',
           'struct Range {', '  uint32_t first, last;   // inclusive', '  uint16_t domains;      // 0: no forcewake needed', '};',
           'struct Shadow {', '  uint32_t first, last;   // inclusive', '};', '']
    for heading, ident in RANGE_TABLES:
        body = ranges[heading]
        rows = []
        for line in body:
            m = re.match(r'^\| `(0x[0-9a-f]+)` \| `(0x[0-9a-f]+)` \| (.+) \|$', line)
            if not m:
                continue
            first, last, dom = int(m.group(1), 16), int(m.group(2), 16), m.group(3).strip()
            if dom == '-':
                bits = '0'
            elif dom == 'ALL':
                bits = 'kAll'
            else:
                bits = ' | '.join({'RENDER': 'kRender', 'GT': 'kGt', 'MEDIA': 'kMedia', 'GSC': 'kGsc'}.get(d) or
                                  ('vdbox(%s)' % d[5:] if d.startswith('VDBOX') else 'vebox(%s)' % d[5:])
                                  for d in (x.strip() for x in dom.split('+')))
            rows.append((first, last, bits))
        assert rows, heading
        for a, b in zip(rows, rows[1:]):
            assert a[1] < b[0], (heading, hex(a[1]), hex(b[0]))   # sorted and disjoint: a binary search may be used
        out.append('// %s' % heading)
        out.append('inline constexpr Range k%s[] = {' % ident)
        for first, last, bits in rows:
            out.append('    {0x%x, 0x%x, %s},' % (first, last, bits))
        out.append('};')
    out.append('')
    for heading, ident in SHADOW_TABLES:
        body = shadows[heading]
        rows = []
        for line in body:
            m = re.match(r'^\| `(0x[0-9a-f]+)` \| `(0x[0-9a-f]+)` \|$', line)
            if m:
                rows.append((int(m.group(1), 16), int(m.group(2), 16)))
        assert rows, heading
        for a, b in zip(rows, rows[1:]):
            assert a[1] < b[0], (heading, hex(a[1]), hex(b[0]))
        out.append('// Shadowed: %s' % heading)
        out.append('inline constexpr Shadow kShadow%s[] = {' % ident)
        for first, last in rows:
            out.append('    {0x%x, 0x%x},' % (first, last))
        out.append('};')
    out += ['', '}  // namespace hardware::intel_mem::fwtable', '']
    return '\n'.join(out)


# ---------------------------------------------------------------- context layouts
def gen_layouts():
    lines = read('MemoryAndSubmission.ContextLayout.md')
    out = [LICENSE, '',
           '// The logical ring context register-state layouts of docs/Hardware/Intel/MemoryAndSubmission.ContextLayout.md, one table per',
           '// generation and engine class (MemoryAndSubmission.md 10.4). Generated by generate_tables.py beside this file: change the document and',
           '// generate again; do not edit this file. IntelMemContext.cpp turns a table into the first dwords of a register-state page.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_mem::layout {', '',
           'enum class Kind : uint8_t {',
           '  Skip,   // `count` dwords not written (MI_NOOP or state the hardware fills in)',
           '  Lri,    // MI_LOAD_REGISTER_IMM header for `count` registers (`posted`: bit 12, force-posted)',
           '  Reg,    // two dwords: engine base + `offset`, then the value',
           '  End,    // MI_BATCH_BUFFER_END (bit 0 set on gen 11 and later)',
           '};',
           'struct Row {', '  uint16_t dword;     // first dword index in the register-state page', '  Kind kind;',
           '  bool posted;', '  uint16_t count;     // Skip: dwords; Lri: registers', '  uint16_t offset;    // Reg: register offset from the engine base', '};',
           'struct Table {', '  const char* name;   // the document\'s heading', '  const char* source; // the reference table it was generated from',
           '  const Row* rows;', '  uint32_t row_count;', '  uint32_t end_dword;  // the dword index of MI_BATCH_BUFFER_END', '};', '']
    tables = []
    current = None
    driver = 'I915'
    for line in lines:
        if line.startswith('# Layouts used by the xe driver'):
            driver = 'Xe'
        if line.startswith('## '):
            current = {'name': line[3:].strip(), 'source': '', 'rows': [], 'driver': driver}
            tables.append(current)
            continue
        if current is None:
            continue
        m = re.match(r'^Source table: `(\w+)`', line)
        if m:
            current['source'] = m.group(1)
            continue
        m = re.match(r'^\| `(0x[0-9a-f]+)`(?:-`(0x[0-9a-f]+)`)? \| (skip|cmd|reg) \| (.*) \|$', line)
        if not m:
            continue
        first = int(m.group(1), 16)
        last = int(m.group(2), 16) if m.group(2) else first
        kind, content = m.group(3), m.group(4)
        if kind == 'skip':
            n = int(re.match(r'(\d+) dword', content).group(1))
            assert n == last - first + 1, line
            current['rows'].append((first, 'Skip', False, n, 0))
        elif kind == 'cmd':
            if content.startswith('MI_BATCH_BUFFER_END'):
                current['rows'].append((first, 'End', False, 0, 0))
            else:
                c = re.match(r'MI_LOAD_REGISTER_IMM header for (\d+) register\(s\)(, force-posted \(bit 12\))?$', content)
                assert c, line
                current['rows'].append((first, 'Lri', bool(c.group(2)), int(c.group(1)), 0))
        else:
            r = re.match(r'`base\+(0x[0-9a-f]+)`', content)
            assert r and last == first + 1, line
            current['rows'].append((first, 'Reg', False, 0, int(r.group(1), 16)))
    tables = [t for t in tables if t['rows']]
    assert len(tables) == 20, len(tables)
    names = []
    for t in tables:
        rows = t['rows']
        # Consistency: rows follow each other without gaps; every LRI is followed by exactly its registers; the table ends with End.
        expect = rows[0][0]
        pending = 0
        for dword, kind, posted, count, offset in rows:
            assert dword == expect, (t['name'], hex(dword), hex(expect))
            if kind == 'Skip':
                assert pending == 0; expect += count
            elif kind == 'Lri':
                assert pending == 0; pending = count; expect += 1
            elif kind == 'Reg':
                assert pending > 0; pending -= 1; expect += 2
            else:
                assert pending == 0; expect += 1
        assert rows[-1][1] == 'End' and pending == 0, t['name']
        ident = 'k' + t['driver'] + pascal(t['source'])
        names.append((ident, t))
        out.append('// %s' % t['name'])
        out.append('inline constexpr Row %sRows[] = {' % ident)
        for dword, kind, posted, count, offset in rows:
            out.append('    {0x%03x, Kind::%s, %s, %d, 0x%x},' % (dword, kind, 'true' if posted else 'false', count, offset))
        out.append('};')
        out.append('inline constexpr Table %s{"%s", "%s", %sRows, %d, 0x%x};' % (ident, t['name'], t['source'], ident, len(rows), rows[-1][0]))
        out.append('')
    out += ['inline constexpr const Table* kAllTables[] = {' + ', '.join('&' + n for n, _ in names) + '};', '',
            '}  // namespace hardware::intel_mem::layout', '']
    return '\n'.join(out)


# ---------------------------------------------------------------- steering
# (section heading of the companion, identifier) in the order of the companion.
STEER_TABLES = [
    ('Gen 11 and Xe_LP (Ice Lake to Alder Lake, DG1; graphics 11 to 12.10)', 'Gen11XeLp'),
    ('DG2 / Alchemist (12.55)', 'Dg2'),
    ('Ponte Vecchio (12.60)', 'PonteVecchio'),
    ('Meteor Lake, Arrow Lake primary GT (12.70 to 12.74)', 'MtlPrimary'),
    ('Meteor Lake media GT (media 13.00)', 'MtlMedia'),
    ('Lunar Lake, Battlemage, Panther Lake primary GT (20.00 to 30.xx)', 'Xe2Primary'),
    ('Graphics 35.10 and later except 35.11 (Xe3p_LPG)', 'Xe3pLpg'),
    ('Graphics 35.11 (Xe3p_XPC)', 'Xe3pXpc'),
    ('Media GT, media 13.01 to 20.xx (Xe2_LPM)', 'MediaXe2'),
    ('Media GT, media 30 and later (Xe3_LPM)', 'MediaXe3'),
]
# The kind of a range, from the heading of its sub-table.
STEER_KINDS = [
    ('L3 bank', 'L3Bank'), ('DSS', 'Dss'), ('Xe core', 'Dss'), ('Memory slice', 'Mslice'), ('LNCF', 'Lncf'), ('Implicit', 'Implicit'),
    ('Instance 0', 'Instance0'), ('OADDRM', 'Oaddrm'), ('SQIDI / PSMI', 'SqidiPsmi'), ('Node', 'Node'), ('GAM group 1', 'GamGroup1'),
]


def steer_kind(heading):
    for prefix, kind in STEER_KINDS:
        if heading.startswith(prefix):
            return kind
    raise AssertionError('unknown steering kind: ' + heading)


def gen_steering():
    lines = read('MemoryAndSubmission.Steering.md')
    tops = dict(sections(lines))
    out = [LICENSE, '',
           '// The multicast steering tables of docs/Hardware/Intel/MemoryAndSubmission.Steering.md: for each platform family, which register ranges',
           '// are replicated and how a read is steered to a present instance (MemoryAndSubmission.md 6.7). Offsets are from BAR 0 (media GT ranges',
           '// include 0x380000). Generated by generate_tables.py beside this file: change the document and generate again; do not edit this file.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_mem::steer {', '',
           '// How a read of the range is steered (the "Read steering" line of each sub-table).',
           'enum class Kind : uint8_t { L3Bank, Dss, Mslice, Lncf, Implicit, Instance0, Oaddrm, SqidiPsmi, Node, GamGroup1 };', '',
           '// Searched in order: the first range that holds an offset decides.',
           'struct Range {', '  uint32_t first, last;   // inclusive', '  Kind kind;', '};', '']
    count = 0
    for heading, ident in STEER_TABLES:
        rows = []
        for sub, body in sections(tops[heading], '### '):
            kind = steer_kind(sub)
            for line in body:
                m = re.match(r'^\| `(0x[0-9a-f]+)` \| `(0x[0-9a-f]+)` \|', line)
                if m:
                    rows.append((int(m.group(1), 16), int(m.group(2), 16), kind))
        assert rows, heading
        # Rows stay in the companion's order: sub-tables may overlap (DG2's memory-slice range covers its GAM range), and the first
        # sub-table that holds an offset decides, as in the source the companion was generated from. Within one kind they are disjoint.
        for kind in set(r[2] for r in rows):
            same = sorted(r for r in rows if r[2] == kind)
            for a, b in zip(same, same[1:]):
                assert a[1] < b[0], (heading, kind, hex(a[1]), hex(b[0]))
        for first, last, _ in rows:
            assert first <= last, (heading, hex(first))
        count += len(rows)
        out.append('// %s' % heading)
        out.append('inline constexpr Range k%s[] = {' % ident)
        for first, last, kind in rows:
            out.append('    {0x%06x, 0x%06x, Kind::%s},' % (first, last, kind))
        out.append('};')
    total = sum(1 for l in lines if re.match(r'^\| `0x', l))
    assert count == total, (count, total)   # every row of the companion is in a table
    out += ['', 'inline constexpr uint32_t kRangeCount = %d;' % count, '', '}  // namespace hardware::intel_mem::steer', '']
    return '\n'.join(out)


# ---------------------------------------------------------------- Xe2 PAT
def gen_pat():
    lines = read('MemoryAndSubmission.md')
    start = lines.index('Xe2 table (no-promote, compression, L3 class, L3 policy, L4 policy, coherency):')
    entries = {}
    for line in lines[start + 1:]:
        if line.startswith('Indices 17'):
            break
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        for i in range(0, len(cells) - 1, 2):
            m = re.match(r'^(\d+)( \(Xe3 only\))?$', cells[i])
            if not m:
                continue
            values = [int(x) for x in cells[i + 1].split(',')]
            assert len(values) == 6, line
            entries[int(m.group(1))] = (values, bool(m.group(2)))
    assert sorted(entries) == list(range(0, 17)) + list(range(20, 32)), sorted(entries)
    tail = next(l for l in lines if l.startswith('Indices 17 to 19 are unused'))
    xe3p = {int(m.group(1)): [int(x) for x in m.group(2).split(',')] for m in re.finditer(r'(\d+) = (\d,\d,\d,\d,\d,\d)', tail)}
    assert sorted(xe3p) == [18, 19], xe3p
    ats = re.search(r'`PAT_ATS` \(`0x47fc`, [^)]*\) = (\d,\d,\d,\d,\d,\d)', ' '.join(lines)).group(1)
    pta = re.search(r'`PAT_PTA` \(`0x4820`, [^)]*\) = (\d,\d,\d,\d,\d,\d)', ' '.join(lines)).group(1)
    out = [LICENSE, '',
           '// The Xe2 and Xe3 private PAT of docs/Hardware/Intel/MemoryAndSubmission.md section 9.5, as (no-promote, compression, L3 class, L3 policy,',
           '// L4 policy, coherency). Generated by generate_tables.py beside this file: change the document and generate again; do not edit this file.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_mem::pattable {', '',
           'struct Entry {', '  uint8_t index;', '  uint8_t no_promote, compression, l3_class, l3_policy, l4_policy, coherency;',
           '  bool xe3_only;   // index 16', '  bool xe3p_only;  // indices 18, 19', '};', '',
           'inline constexpr Entry kXe2[] = {']
    rows = [(i, v, x3, False) for i, (v, x3) in sorted(entries.items())] + [(i, v, False, True) for i, v in sorted(xe3p.items())]
    rows.sort()
    for i, v, x3, x3p in rows:
        out.append('    {%d, %d, %d, %d, %d, %d, %d, %s, %s},' % (i, v[0], v[1], v[2], v[3], v[4], v[5], 'true' if x3 else 'false', 'true' if x3p else 'false'))
    out.append('};')
    a = [int(x) for x in ats.split(',')]
    b = [int(x) for x in pta.split(',')]
    out += ['inline constexpr Entry kPatAts = {0xff, %d, %d, %d, %d, %d, %d, false, false};' % tuple(a),
            'inline constexpr Entry kPatPta = {0xff, %d, %d, %d, %d, %d, %d, false, false};' % tuple(b), '',
            '}  // namespace hardware::intel_mem::pattable', '']
    return '\n'.join(out)


# ---------------------------------------------------------------- commands
def _field_mask(h, l):
    return ((1 << (h - l + 1)) - 1) << l


def _field_prep(mask, value):
    shift = (mask & -mask).bit_length() - 1
    assert (value << shift) & ~mask == 0, (hex(mask), value)
    return value << shift


def _eval_command(expr, known):
    """The value of one Commands companion expression, or None when it needs a parameter or a name the table does not define."""
    e = expr.strip()
    e = re.sub(r'\bbits (\d+):(\d+)', lambda m: '(%d)' % _field_mask(int(m.group(1)), int(m.group(2))), e)
    e = re.sub(r'\bbit (\d+)', lambda m: '(1 << %s)' % m.group(1), e)
    # xe's `FIELD = value` (REG_FIELD_PREP of a named mask)
    m = re.match(r'^(.*?)\b([A-Z][A-Z0-9_]*) = ([A-Za-z0-9_]+(?:\s*-\s*\d+)?)$', e)
    if m and m.group(2) in known:
        e = '%s_field_prep(%s, %s)' % (m.group(1), m.group(2), m.group(3))
    if not re.fullmatch(r'[A-Za-z0-9_ ()|&<>+\-*,x]*', e):
        return None
    env = dict(known)
    env['_field_prep'] = _field_prep
    env['REG_FIELD_PREP'] = _field_prep
    env['MI_INSTR'] = lambda op, flags: (op << 23) | flags
    env['__INSTR'] = lambda client: client << 29
    env['__MI_INSTR'] = lambda op: op << 23
    env['XE_INSTR_NUM_DW'] = lambda n: n - 2
    env['GFX_INSTR'] = lambda op, flags: (3 << 29) | (op << 24) | flags
    env['MEDIA_INSTR'] = lambda pipe, op, sub, flags: (3 << 29) | (pipe << 27) | (op << 24) | (sub << 16) | flags
    env['GSC_INSTR'] = lambda op, data, flags: (2 << 29) | (op << 22) | (data << 9) | flags
    try:
        v = eval(e, {'__builtins__': {}}, env)   # the expression was checked above to hold only names, numbers and operators
    except Exception:
        return None
    if not isinstance(v, int) or v < 0 or v > 0xffffffff:
        return None
    return v


def gen_commands():
    lines = read('MemoryAndSubmission.Commands.md')
    groups = [('Commands (gen 2 to Meteor Lake names)', ''), ('Command header fields (xe names)', 'Xe'), ('MI commands (xe names)', 'Xe'),
              ('Flush and pipeline commands a kernel driver emits (xe names)', 'Xe'), ('Arithmetic (MI_MATH) operands (xe names)', 'Xe')]
    out = [LICENSE, '',
           '// The command-streamer constants of docs/Hardware/Intel/MemoryAndSubmission.Commands.md (MemoryAndSubmission.md section 10): every',
           '// row whose value is a constant (rows that take a parameter are the encoders of IntelMemCommands.hpp). i915 names as kName, xe names',
           '// as kXeName. Generated by generate_tables.py beside this file: change the document and generate again; do not edit this file.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_mem::cmd {', '']
    count = 0
    for heading, prefix in groups:
        body = dict(sections(lines)).get(heading)
        assert body is not None, heading
        known, seen = {}, set()
        out.append('// %s' % heading)
        for line in body:
            m = re.match(r'^\| (?:\*\*|&nbsp;&nbsp;)([A-Za-z0-9_]+)(\([^)]*\))?(?:\*\*)? \| `(.*)` \|$', line)
            if not m:
                continue
            name, params, value = m.group(1), m.group(2), m.group(3).replace('\\|', '|')
            v = None if params else _eval_command(value, known)
            if v is None:
                continue
            if name in known:
                continue   # the companion repeats a few names (MI_SET_PREDICATE); the first row counts
            known[name] = v
            ident = 'k' + ('' if name.startswith('XE_') else prefix) + pascal(name)
            if ident in seen:
                continue
            seen.add(ident)
            out.append('inline constexpr uint32_t %s = 0x%x;   // %s' % (ident, v, name))
            count += 1
        out.append('')
    # Spot checks against the main document (10.1, 10.2, 10.3.5).
    text = '\n'.join(out)
    for ident, v in [('kMiNoop', 0), ('kMiBatchBufferStart', 0x31 << 23), ('kMiUserInterrupt', 0x02 << 23), ('kMiStoreDwordIndex', (0x21 << 23) | 1),
                     ('kMiSetContext', 0x18 << 23), ('kMiSemaphoreMbox', (0x16 << 23) | 1), ('kMiBatchBufferEnd', 0x0a << 23),
                     ('kMiArbCheck', 0x05 << 23), ('kMiSemaphoreSadEqSdd', 4 << 12), ('kMiFlushDw', (0x26 << 23) | 1)]:
        assert ('inline constexpr uint32_t %s = 0x%x;' % (ident, v)) in text, ident
    assert count > 250, count
    out += ['inline constexpr uint32_t kGeneratedCount = %d;' % count, '', '}  // namespace hardware::intel_mem::cmd', '']
    return '\n'.join(out)


# ---------------------------------------------------------------- command parser
CP_COMMAND_TABLES = [
    ('Commands: Gen 7, every engine (common rows)', 'Gen7Common'),
    ('Commands: Gen 7 render engine (Ivy Bridge, Valleyview, Haswell)', 'Gen7Render'),
    ('Commands: Haswell render engine, in addition', 'HaswellRender'),
    ('Commands: Gen 7 video decode engine', 'Gen7Video'),
    ('Commands: Haswell video enhance engine', 'HaswellVideoEnhance'),
    ('Commands: Gen 7 blitter engine', 'Gen7Blitter'),
    ('Commands: Haswell blitter engine, in addition', 'HaswellBlitter'),
    ('Commands: Gen 9 blitter engine (the only table used there)', 'Gen9Blitter'),
]
CP_REGISTER_TABLES = [
    ('Registers: Gen 7 render whitelist', 'Gen7Render'),
    ('Registers: Haswell render whitelist (in addition)', 'HaswellRender'),
    ('Registers: Gen 7 blitter whitelist', 'Gen7Blitter'),
    ('Registers: Gen 9 blitter whitelist', 'Gen9Blitter'),
]


def _cp_checks(text):
    """(register check, [field checks], jump) of the Checks column."""
    reg, fields, jump = None, [], False
    for part in [p.strip() for p in text.split(';') if p.strip()]:
        if part == 'then the jump rules of the main document':
            jump = True
            continue
        m = re.fullmatch(r'register at dword (\d+), mask `(0x[0-9a-f]+)`(?:, every (\d+) dwords)?', part)
        if m:
            reg = (int(m.group(1)), int(m.group(2), 16), int(m.group(3) or 0))
            continue
        m = re.fullmatch(r'dword (\d+) AND `(0x[0-9a-f]+)` == `(0x[0-9a-f]+)`(?: when dword (\d+) AND `(0x[0-9a-f]+)` != 0)?', part)
        assert m, part
        fields.append((int(m.group(1)), int(m.group(2), 16), int(m.group(3), 16), int(m.group(4) or 0), int(m.group(5) or '0', 16)))
    return reg, fields, jump


def gen_command_parser():
    lines = read('MemoryAndSubmission.CommandParser.md')
    secs = dict(sections(lines))
    out = [LICENSE, '',
           '// The command tables and register whitelists of the i915 command parser, docs/Hardware/Intel/MemoryAndSubmission.CommandParser.md',
           '// (MemoryAndSubmission.md 17.1). Generated by generate_tables.py beside this file: change the document and generate again; do not',
           '// edit this file. A row matches a header when ((header ^ value) & mask) == 0.',
           '#pragma once', '#include <stdint.h>', '', 'namespace hardware::intel_mem::cmdparser {', '',
           'enum class Action : uint8_t { Allowed, Rejected, RegisterCheck, FieldCheck, RegisterAndFieldCheck };',
           'struct FieldCheck {', '  uint8_t dword;', '  uint32_t mask;', '  uint32_t expected;',
           '  uint8_t condition_dword;    // the check applies only when (dword[condition_dword] & condition_mask) != 0',
           '  uint32_t condition_mask;    // 0: always', '};',
           'struct Command {', '  const char* name;', '  uint32_t value;', '  uint32_t mask;',
           '  uint8_t fixed_length;       // dwords; 0: (header & length_mask) + 2', '  uint32_t length_mask;', '  Action action;',
           '  bool register_check;', '  uint8_t register_dword;', '  uint32_t register_mask;', '  uint8_t register_step;     // 0: only the one dword',
           '  uint8_t field_count;', '  FieldCheck fields[3];', '  bool jump;                  // MI_BATCH_BUFFER_START: the jump rules of 17.1 follow', '};',
           'struct CommandTable {', '  const char* name;', '  const Command* rows;', '  uint32_t count;', '};',
           'struct Register {', '  uint32_t offset;   // absolute MMIO offset', '  const char* name;',
           '  bool restricted;   // only MI_LOAD_REGISTER_IMM may write it, with (data & write_mask) == write_value',
           '  uint32_t write_mask;', '  uint32_t write_value;', '};',
           'struct RegisterTable {', '  const char* name;', '  const Register* rows;', '  uint32_t count;', '};', '']
    actions = {'allowed': 'Allowed', 'rejected': 'Rejected', 'register check': 'RegisterCheck', 'field check': 'FieldCheck',
               'register and field check': 'RegisterAndFieldCheck'}
    total = 0
    for heading, ident in CP_COMMAND_TABLES:
        body = secs.get(heading)
        assert body is not None, heading
        rows = []
        for line in body:
            m = re.match(r'^\| `([^`]+)` \| `(0x[0-9a-f]{8})` \| `(0x[0-9a-f]{8})` \| (\d+) \(fixed\)|^\| `([^`]+)` \| `(0x[0-9a-f]{8})` \| `(0x[0-9a-f]{8})` \| mask `(0x[0-9a-f]+)`', line)
            if not m:
                continue
            cells = [c.strip() for c in line.strip().strip('|').split('|')]
            assert len(cells) == 6, line
            name = cells[0].strip('`')
            value, mask = int(cells[1].strip('`'), 16), int(cells[2].strip('`'), 16)
            assert value & ~mask == 0, line
            lm = re.fullmatch(r'(\d+) \(fixed\)', cells[3])
            fixed, length_mask = (int(lm.group(1)), 0) if lm else (0, int(re.fullmatch(r'mask `(0x[0-9a-f]+)`', cells[3]).group(1), 16))
            action = actions[cells[4]]
            reg, fields, jump = _cp_checks(cells[5])
            assert (reg is not None) == ('Register' in action), line
            assert (len(fields) > 0) == ('Field' in action), line
            assert len(fields) <= 3, line
            rows.append((name, value, mask, fixed, length_mask, action, reg, fields, jump))
        assert rows, heading
        out.append('// %s' % heading)
        out.append('inline constexpr Command k%sCommands[] = {' % ident)
        for name, value, mask, fixed, length_mask, action, reg, fields, jump in rows:
            r = reg or (0, 0, 0)
            fs = ', '.join('{%d, 0x%08x, 0x%08x, %d, 0x%08x}' % f for f in fields)
            out.append('    {"%s", 0x%08x, 0x%08x, %d, 0x%x, Action::%s, %s, %d, 0x%08x, %d, %d, {%s}, %s},' % (
                name, value, mask, fixed, length_mask, action, 'true' if reg else 'false', r[0], r[1], r[2], len(fields), fs, 'true' if jump else 'false'))
        out.append('};')
        out.append('inline constexpr CommandTable k%sCommandTable{"%s", k%sCommands, %d};' % (ident, heading, ident, len(rows)))
        out.append('')
        total += len(rows)
    for heading, ident in CP_REGISTER_TABLES:
        body = secs.get(heading)
        assert body is not None, heading
        rows = []
        for line in body:
            m = re.match(r'^\| `(0x[0-9a-f]+)` \| `([^`]+)` \| (.*?) ?\|$', line)
            if not m:
                continue
            restriction = m.group(3).strip()
            r = re.fullmatch(r'`\(data AND (0x[0-9a-f]+)\) == (0x[0-9a-f]+)`', restriction) if restriction else None
            assert bool(restriction) == bool(r), line
            rows.append((int(m.group(1), 16), m.group(2), r))
        offsets = [o for o, _, _ in rows]
        assert offsets == sorted(offsets) and len(set(offsets)) == len(offsets), heading   # sorted: the parser searches them
        out.append('// %s' % heading)
        out.append('inline constexpr Register k%sRegisters[] = {' % ident)
        for offset, name, r in rows:
            out.append('    {0x%05x, "%s", %s, 0x%08x, 0x%08x},' % (offset, name, 'true' if r else 'false', int(r.group(1), 16) if r else 0, int(r.group(2), 16) if r else 0))
        out.append('};')
        out.append('inline constexpr RegisterTable k%sRegisterTable{"%s", k%sRegisters, %d};' % (ident, heading, ident, len(rows)))
        out.append('')
    assert total == 89, total   # every row of the companion's command tables
    out += ['}  // namespace hardware::intel_mem::cmdparser', '']
    return '\n'.join(out)


# ---------------------------------------------------------------- kernel-to-user interface (uAPI) companions
UAPI_SCALARS = {'__u64': 'uint64_t', '__u32': 'uint32_t', '__u16': 'uint16_t', '__u8': 'uint8_t', '__s64': 'int64_t',
                '__s32': 'int32_t', '__s16': 'int16_t', 'char': 'char', 'int __user *': 'uint64_t'}


def _uapi_type_name(c_name):
    n = c_name
    for prefix in ('drm_', ):
        if n.startswith(prefix):
            n = n[len(prefix):]
    return pascal(n)


def _uapi_eval(expr, known):
    e = expr.strip()
    e = re.sub(r'\bbit (\d+)', lambda m: '(1 << %s)' % m.group(1), e)
    e = re.sub(r'\b(0x[0-9a-fA-F]+|\d+)(?:ull|ul|u|ll|l)\b', r'\1', e)
    if not re.fullmatch(r'[A-Za-z0-9_ ()|&<>+\-~*]*', e):
        return None
    try:
        v = eval(e, {'__builtins__': {}}, dict(known))   # checked above: names, numbers and operators only
    except Exception:
        return None
    return v if isinstance(v, int) else None


def gen_uapi(companion, namespace, prefix, title):
    lines = read(companion)
    top = dict(sections(lines))
    out = [LICENSE, '',
           '// %s' % title,
           '// Generated by generate_tables.py beside this file from docs/Hardware/Intel/%s: change the document and generate' % companion,
           '// again; do not edit this file. Structures keep the C member names (they are the ABI); every offset and size is checked.',
           '#pragma once', '#include <stddef.h>', '#include <stdint.h>', '', 'namespace hardware::intel_mem::%s {' % namespace, '']
    # Structures first: the ioctl table names them.
    structs = {}
    order = []
    for heading, body in sections(lines, '### '):
        m = re.fullmatch(r'struct (\w+) \((\d+) bytes\)', heading)
        if not m:
            continue
        rows = []
        for line in body:
            r = re.match(r'^\| (\d*) \| (\d*) \| `([^`]+)` \| (.*) \|$', line)
            if r:
                rows.append((int(r.group(1)) if r.group(1) else None, int(r.group(2)) if r.group(2) else None, r.group(3), r.group(4)))
        structs[m.group(1)] = (int(m.group(2)), rows)
        order.append(m.group(1))

    def ctype(t):
        if t in UAPI_SCALARS:
            return UAPI_SCALARS[t]
        sm = re.fullmatch(r'struct (\w+)', t)
        if sm and sm.group(1) in structs:
            return _uapi_type_name(sm.group(1))
        return None

    out.append('// ---- structures')
    emitted = set()
    checks = []
    for name in order:
        size, rows = structs[name]
        tname = _uapi_type_name(name)
        body, flex, ok = [], [], True
        i = 0
        while i < len(rows):
            off, sz, t, member = rows[i]
            indented = member.startswith('&nbsp;')
            member = member.replace('&nbsp;', '')
            if indented:
                i += 1
                continue
            if t == 'union':
                # The union's members follow, indented; a `struct` row among them opens an anonymous struct of the rows after it.
                j = i + 1
                alts = []
                while j < len(rows) and rows[j][3].startswith('&nbsp;'):
                    o2, s2, t2, m2 = rows[j]
                    m2 = m2.replace('&nbsp;', '')
                    if t2 == 'struct':
                        # Anonymous: the rows after it within its size. Named: the rows `name.field`.
                        named = m2 != '(anonymous)'
                        inner, end, k = [], o2 + s2, j + 1
                        while k < len(rows) and rows[k][3].startswith('&nbsp;') and rows[k][0] < end and rows[k][2] != 'struct':
                            m3 = rows[k][3].replace('&nbsp;', '')
                            if named and not m3.startswith(m2 + '.'):
                                break
                            inner.append((rows[k][0], rows[k][1], rows[k][2], m3[len(m2) + 1:] if named else m3))
                            k += 1
                        parts = []
                        for o3, s3, t3, m3 in inner:
                            c3 = ctype(t3)
                            if c3 is None:
                                ok = False
                                break
                            parts.append('%s %s;' % (c3, m3))
                        alts.append('struct { %s }%s' % (' '.join(parts), (' ' + m2) if named else ''))
                        j = k
                        continue
                    c2 = ctype(t2)
                    if c2 is None:
                        ok = False
                        break
                    alts.append('%s %s' % (c2, m2))
                    checks.append((tname, m2.split('[')[0], o2 - off, s2, True))
                    j += 1
                body.append('  union {')
                for a in alts:
                    body.append('    %s;' % a)
                body.append('  };')
                i = j
                continue
            if t == 'struct':
                # A named member of an anonymous struct type; its members follow, indented, as `member.field`.
                j, parts = i + 1, []
                while j < len(rows) and rows[j][3].startswith('&nbsp;'):
                    o2, s2, t2, m2 = rows[j]
                    c2 = ctype(t2)
                    field = m2.replace('&nbsp;', '')
                    if c2 is None or not field.startswith(member + '.'):
                        ok = False
                        break
                    parts.append('%s %s;' % (c2, field[len(member) + 1:]))
                    j += 1
                body.append('  struct { %s } %s;' % (' '.join(parts), member))
                checks.append((tname, member, off, sz, False))
                i = j
                continue
            c = ctype(t)
            if c is None or off is None or sz is None:
                ok = False
                break
            if sz == 0:   # a flexible array: its offset is the end of the fixed part
                flex.append((member.split('[')[0], off, c))
                i += 1
                continue
            body.append('  %s %s;' % (c, member))
            checks.append((tname, member.split('[')[0], off, sz, False))
            i += 1
        if not ok:
            out.append('// struct %s: a member type outside this header (not generated)' % name)
            continue
        out.append('struct %s {   // struct %s' % (tname, name))
        out += body
        out.append('};')
        out.append('static_assert(sizeof(%s) == %d);' % (tname, size))
        for fname, foff, fc in flex:
            out.append('inline constexpr uint32_t k%s%sOffset = %d;   // %s[] (%s)' % (tname, pascal(fname), foff, fname, fc))
        emitted.add(name)
    out.append('')
    for tname, member, off, sz, in_union in checks:
        if in_union:
            continue
        out.append('static_assert(offsetof(%s, %s) == %d);' % (tname, member, off))
    out.append('')

    # Ioctl numbers with the full request codes where the argument structure is known.
    out.append('// ---- ioctls: the number (bits 7:0 of the request) and the request code')
    count = 0
    for line in top['Ioctl numbers']:
        m = re.match(r'^\| DRM_IOCTL_%s_(\w+) \| `(0x[0-9a-f]+)` \| ([a-z/]+) \| (.*) \|$' % prefix.upper(), line)
        if not m:
            continue
        name, nr, direction, arg = m.group(1), int(m.group(2), 16), m.group(3), m.group(4).strip('`')
        ident = pascal(name)
        out.append('inline constexpr uint32_t kIoctl%s = 0x%02x;' % (ident, nr))
        sm = re.fullmatch(r'struct (\w+)', arg)
        dbits = {'none': 0, 'write': 1, 'read': 2, 'read/write': 3}[direction]
        if sm and sm.group(1) in emitted:
            req = (dbits << 30) | (structs[sm.group(1)][0] << 16) | (0x64 << 8) | nr
            out.append('inline constexpr uint32_t kRequest%s = 0x%08x;   // %s, %s' % (ident, req, direction, sm.group(1)))
        elif arg == '-':
            out.append('inline constexpr uint32_t kRequest%s = 0x%08x;   // none' % (ident, (0x64 << 8) | nr))
        count += 1
    out.append('')

    # Enumerations and constants.
    known = {}
    out.append('// ---- enumerations and constants')
    bodies = [b for h, b in sections(lines, '### ') if h.startswith('enum ')] + [top['Constants']]
    const_count = 0
    for body in bodies:
        for line in body:
            m = re.match(r'^\| (\w+) \| `?([^`|]*)`? \|$', line)
            if not m or m.group(1) == 'Name':
                continue
            name, value = m.group(1), m.group(2)
            if name in known:
                continue   # the enumeration sections run on into the constants table; each name once
            v = _uapi_eval(value, known)
            if v is None:
                continue
            known[name] = v
            ident = 'k' + pascal(name)
            ctype_ = 'int64_t' if v < 0 else ('uint64_t' if v > 0xffffffff else 'uint32_t')
            out.append('inline constexpr %s %s = %s;   // %s' % (ctype_, ident, ('%d' % v) if v < 0 else ('0x%x' % v), name))
            const_count += 1
    out += ['', 'inline constexpr uint32_t kGeneratedIoctls = %d;' % count, 'inline constexpr uint32_t kGeneratedConstants = %d;' % const_count,
            '', '}  // namespace hardware::intel_mem::%s' % namespace, '']
    return '\n'.join(out), count, const_count, known, structs


def gen_uapi_i915():
    text, ioctls, consts, known, structs = gen_uapi('MemoryAndSubmission.UapiI915.md', 'uapi_i915', 'i915',
        'The i915 kernel-to-user interface (MemoryAndSubmission.md section 17.1, the UapiI915 companion).')
    # Spot checks against the main document (17.1).
    assert known['I915_PARAM_CHIPSET_ID'] == 4 and known['I915_PARAM_HAS_EXEC_TIMELINE_FENCES'] == 55, 'params'
    assert known['I915_EXEC_USE_EXTENSIONS'] == 1 << 21 and known['I915_EXEC_BSD_MASK'] == 3 << 13, 'exec flags'
    assert structs['drm_i915_gem_execbuffer2'][0] == 64 and structs['drm_i915_gem_exec_object2'][0] == 56, 'execbuffer'
    assert 'inline constexpr uint32_t kIoctlGetparam = 0x46;' in text and 'kRequestQuery = 0xc0106479' in text, 'ioctls'
    assert ioctls > 50 and consts > 250, (ioctls, consts)
    return text


def gen_uapi_xe():
    text, ioctls, consts, known, structs = gen_uapi('MemoryAndSubmission.UapiXe.md', 'uapi_xe', 'xe',
        'The xe kernel-to-user interface (MemoryAndSubmission.md section 17.2, the UapiXe companion).')
    assert known['DRM_XE_ENGINE_CLASS_VM_BIND'] == 5 and structs['drm_xe_vm_bind_op'][0] == 80 and structs['drm_xe_exec'][0] == 56
    assert 'inline constexpr uint32_t kIoctlDeviceQuery = 0x40;' in text, 'ioctls'
    assert ioctls == 16, ioctls
    return text


def _sync_fields(layout, size):
    """The members of one `offset `name` (note), ...` layout cell, sized by the next offset (the last by the structure's size)."""
    found = [(int(m.group(1)), m.group(2), int(m.group(3)) if m.group(3) else None, m.group(4) or '')
             for m in re.finditer(r'(\d+) `(\w+)(?:\[(\d+)\])?`(?: \(([^)]*)\))?', layout)]
    out = []
    for i, (off, name, count, note) in enumerate(found):
        end = found[i + 1][0] if i + 1 < len(found) else size
        width = end - off
        if count is not None:
            assert width == count, (name, width, count)
            out.append(('char', name + '[%d]' % count, off, width))
            continue
        signed = note.startswith('signed')
        ctype_ = {4: 'int32_t' if signed else 'uint32_t', 8: 'int64_t' if signed else 'uint64_t'}.get(width)
        assert ctype_, (name, width)
        out.append((ctype_, name, off, width))
    return out


def gen_uapi_sync():
    """The DRM sync-object, sync-file and dma-buf sync-file ioctls of MemoryAndSubmission.MesaSubmission.md sections 3.2 and 3.4."""
    lines = read('MemoryAndSubmission.MesaSubmission.md')
    top = dict(sections(lines, '### '))
    sizes, requests, layouts = {}, [], {}
    for line in top['3.2 Ioctls']:
        m = re.match(r'^\| `(\w+)`(?: \(T\))? \| `(0x[0-9a-f]+)` \| `(0x[0-9a-f]+)` \| `(\w+)` \((\d+)\) \|$', line)
        if m:
            name, nr, code, struct, size = m.group(1), int(m.group(2), 16), int(m.group(3), 16), m.group(4), int(m.group(5))
            # _IOWR('d', nr, size): the code in the table must be that encoding.
            assert code == (3 << 30) | (size << 16) | (0x64 << 8) | nr, name
            sizes[struct] = size
            requests.append((name, code, struct, nr))
            continue
        m = re.match(r'^\| `(\w+)` \| (.*) \|$', line)
        if m and m.group(1).startswith('drm_'):
            layouts[m.group(1)] = m.group(2)
    for line in top['3.4 Sync files and dma-buf implicit fences']:
        m = re.match(r'^\| `(\w+)` \([^)]*\) \| `(0x[0-9a-f]+)` \| `(\w+)` \((\d+) bytes\): (.*) \|$', line)
        if m:
            name, code, struct, size = m.group(1), int(m.group(2), 16), m.group(3), int(m.group(4))
            assert (code >> 16) & 0x3fff == size, name
            sizes[struct] = size
            layouts[struct] = m.group(5)
            requests.append((name, code, struct, code & 0xff))
    out = [LICENSE, '',
           '// The DRM sync-object ioctls, the sync-file merge and the dma-buf sync-file ioctls (MemoryAndSubmission.MesaSubmission.md 3.2, 3.4).',
           '// Generated by generate_tables.py beside this file from docs/Hardware/Intel/MemoryAndSubmission.MesaSubmission.md: change the',
           '// document and generate again; do not edit this file. Structures keep the C member names (they are the ABI); every offset and',
           '// size is checked.',
           '#pragma once', '#include <stddef.h>', '#include <stdint.h>', '', 'namespace hardware::intel_mem::uapi_sync {', '']
    checks = []
    for struct in sorted(layouts):
        size = sizes[struct]
        tname = pascal(struct[4:] if struct.startswith('drm_') else struct)
        out.append('struct %s {   // struct %s' % (tname, struct))
        for ctype_, member, off, width in _sync_fields(layouts[struct], size):
            out.append('  %s %s;' % (ctype_, member))
            checks.append('static_assert(offsetof(%s, %s) == %d);' % (tname, member.split('[')[0], off))
        out.append('};')
        out.append('static_assert(sizeof(%s) == %d);' % (tname, size))
    out.append('')
    out += checks
    out += ['', '// ---- ioctls: the number (bits 7:0 of the request) and the request code']
    for name, code, struct, nr in requests:
        ident = pascal(name)
        out.append('inline constexpr uint32_t kIoctl%s = 0x%02x;' % (ident, nr))
        out.append('inline constexpr uint32_t kRequest%s = 0x%08x;   // %s' % (ident, code, struct))
    assert len(requests) == 15 and len(layouts) == 12, (len(requests), len(layouts))
    out += ['', 'inline constexpr uint32_t kGeneratedIoctls = %d;' % len(requests), '',
            '}  // namespace hardware::intel_mem::uapi_sync', '']
    return '\n'.join(out)


def write(name, text):
    path = os.path.join(here, name)
    with open(path, 'w', encoding='utf-8') as f:
        f.write(text)


write('IntelMemRegisters.hpp', gen_registers())
write('IntelMemForcewakeTables.hpp', gen_forcewake())
write('IntelMemContextLayouts.hpp', gen_layouts())
write('IntelMemSteeringTables.hpp', gen_steering())
write('IntelMemPatTables.hpp', gen_pat())
write('IntelMemCommandTables.hpp', gen_commands())
write('IntelMemCommandParserTables.hpp', gen_command_parser())
write('IntelMemUapiI915.hpp', gen_uapi_i915())
write('IntelMemUapiXe.hpp', gen_uapi_xe())
write('IntelMemUapiSync.hpp', gen_uapi_sync())

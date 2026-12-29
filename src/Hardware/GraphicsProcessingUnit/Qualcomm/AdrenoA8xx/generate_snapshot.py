#!/usr/bin/env python3
# Writes AdrenoA8xxSnapshotTables.hpp from docs/Hardware/Qualcomm/AdrenoA8xx.Snapshot.md, the GPU state capture companion of AdrenoA8xx.md
# (section 15, "GPU state capture"): the SP/TP/HLSQ state types, the debug-bus block lists per chip, every register range list a family uses,
# and per family the indexed CP state, memory pools, plain, pre-crash-dumper, GMU-side and external lists, the CP and cluster register groups,
# the SP/TP register groups and the shader memories. Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/generate_snapshot.py
#
# Only the three KGSL table families the unit's chips use are written: 8.0 (A830), 8.2 (A840, and the GEN2 chips without KGSL tables) and 8.3
# (A810). The script checks the range and register counts each list announces, that every list a family names exists, and that every table row
# has the columns it expects, so a document edit it does not understand fails here instead of silently dropping rows.
import os
import re

here = os.path.dirname(os.path.abspath(__file__))
repo = os.path.abspath(os.path.join(here, '..', '..', '..', '..', '..'))
doc = os.path.join(repo, 'docs', 'Hardware', 'Qualcomm', 'AdrenoA8xx.Snapshot.md')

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

PIPES = {'NONE': 'None', 'BR': 'Br', 'BV': 'Bv', 'LPAC': 'Lpac', 'AQE0': 'Aqe0', 'AQE1': 'Aqe1', 'DDE_BR': 'DdeBr', 'DDE_BV': 'DdeBv'}
CLUSTERS = {'NONE': 0, 'FE_US': 1, 'FE_S': 2, 'SP_VS': 3, 'VPC_VS': 4, 'VPC_US': 5, 'GRAS': 6, 'SP_PS': 7, 'VPC_PS': 8, 'PS': 9}
CONTEXTS = {'NON_CONTEXT': 0, 'TOGGLE': 1, 'FORCE_CTXT_0': 2, 'FORCE_CTXT_1': 3}
LOCATIONS = {'HLSQ_STATE': 0, 'HLSQ_DP': 1, 'SP_TOP': 2, 'USPTP': 3, 'HLSQ_DP_STR': 4}
USPTP_IDS = {'uSPTP0': 0, 'uSPTP1': 1, 'SPTOP': 15}
# The chip families written, with the debug-bus column of the block table and the lists a family takes from another (the companion's
# "Per-chip capture lists" paragraph).
FAMILIES = [
    ('8.0', 'gen8_0_0', 0, {}),
    ('8.2', 'gen8_2_0', 1, {}),
    ('8.3', 'gen8_3_0', 2, {'plain': '8.0', 'pre_cd': '8.0', 'mempool': '8.0', 'cx_misc': '8.0'}),
]
FAMILY_HEADING = re.compile(r'^### (8\.\d+) ')


def pascal(name):
    return ''.join(p[:1].upper() + p[1:].lower() for p in name.split('_') if p)


def number(text):
    text = text.strip()
    return int(text, 16) if text.startswith('0x') else int(text)


def read():
    return open(doc, encoding='utf-8').read().split('\n')


def parse_state_types(lines):
    types = {}
    start = lines.index('### SP/TP/HLSQ state types (`SP_READ_SEL` bits 15:8)')
    for line in lines[start + 1:]:
        if line.startswith('### '):
            break
        if not line.startswith('| ') or line.startswith('| Value') or line.startswith('|---'):
            continue
        cells = [c.strip() for c in line.strip('|').split('|')]
        for i in range(0, len(cells) - 1, 2):
            if cells[i]:
                types[cells[i + 1]] = int(cells[i])
    if len(types) != 89:
        raise SystemExit('state types: %d, expected 89' % len(types))
    return types


def parse_debug_bus(lines):
    start = lines.index('### Debug-bus block IDs (`DBGC_CFG_DBGBUS_SEL_*` bits 24:16)')
    blocks = []
    for line in lines[start + 1:]:
        if line.startswith('## '):
            break
        m = re.match(r'^\| (\d+) \| (\w+) \|(.*)\|$', line)
        if not m:
            continue
        cols = [c.strip() for c in m.group(3).split('|')]
        if len(cols) != 5:
            raise SystemExit('debug bus row %s: %d columns' % (m.group(1), len(cols)))
        blocks.append((int(m.group(1)), m.group(2), [c == 'x' for c in cols]))
    if len(blocks) != 158:
        raise SystemExit('debug-bus blocks: %d, expected 158' % len(blocks))
    return blocks


def parse_ranges(lines):
    lists = {}
    start = lines.index('## Register ranges')
    i = start
    while i < len(lines):
        m = re.match(r'^### (gen8_\w+)$', lines[i])
        if not m:
            i += 1
            continue
        name = m.group(1)
        j = i + 1
        while not lines[j].strip():
            j += 1
        head = re.search(r'(\d+) ranges, (\d+) registers\.$', lines[j])
        if not head:
            raise SystemExit('%s: no count line' % name)
        region = 'SLICE' if 'REGION SLICE' in lines[j] else 'UNSLICE'
        j += 1
        text = []
        while j < len(lines) and not lines[j].startswith('### ') and not lines[j].startswith('## '):
            text.append(lines[j])
            j += 1
        ranges = []
        for token in ' '.join(text).replace(',', ' ').split():
            a, _, b = token.partition('-')
            first = int(a, 16)
            last = int(b, 16) if b else first
            if last < first:
                raise SystemExit('%s: backwards range %s' % (name, token))
            ranges.append((first, last))
        count = sum(b - a + 1 for a, b in ranges)
        if len(ranges) != int(head.group(1)) or count != int(head.group(2)):
            raise SystemExit('%s: %d ranges / %d registers, the heading says %s / %s' % (name, len(ranges), count, head.group(1), head.group(2)))
        lists[name] = (ranges, region)
        i = j
    if len(lists) != 242:
        raise SystemExit('range lists: %d, expected 242' % len(lists))
    return lists


def table_rows(section, header):
    rows = []
    for k, line in enumerate(section):
        if line == header:
            for row in section[k + 2:]:
                if not row.startswith('| '):
                    break
                rows.append([c.strip() for c in row.strip('|').split('|')])
            return rows
    return None


def list_line(section, prefix):
    for line in section:
        if line.startswith(prefix):
            out = []
            for m in re.finditer(r'`(gen8_\w+)`(?: \((UNSLICE|SLICE)\))?', line):
                out.append((m.group(1), m.group(2)))
            return out
    return None


def parse_families(lines):
    start = lines.index('## Per-chip capture lists')
    end = lines.index('## Register ranges')
    sections = {}
    current = None
    for line in lines[start:end]:
        m = FAMILY_HEADING.match(line)
        if m:
            current = m.group(1)
            sections[current] = []
        elif current:
            sections[current].append(line)
    return sections


def main():
    lines = read()
    state_types = parse_state_types(lines)
    debug_bus = parse_debug_bus(lines)
    ranges = parse_ranges(lines)
    sections = parse_families(lines)

    # The RB sub-block selects some families name symbolically: their values are the ones the 8.0 table gives the same lists.
    symbolic = {}

    def sub_block(cell, list_name):
        if not cell:
            return -1
        m = re.match(r'^RB_SUB_BLOCK_SEL_CNTL = (\S+)$', cell)
        if not m:
            raise SystemExit('sub-block select %r' % cell)
        value = m.group(1)
        if value.startswith('gen8_'):
            if value not in symbolic:
                raise SystemExit('symbolic sub-block select %s before its value is known' % value)
            return symbolic[value]
        v = number(value)
        kind = 'rac' if list_name.endswith('_rac_registers') else ('rbp' if list_name.endswith('_rbp_registers') else None)
        if kind:
            key = 'gen8_0_0_rb_%s_sel' % kind
            if symbolic.setdefault(key, v) != v:
                raise SystemExit('%s: two values' % key)
        return v

    used = set()
    families = {}
    for fam, prefix, column, reuse in FAMILIES:
        sec = sections[fam]
        f = {}
        f['indexed'] = table_rows(sec, '| ADDR register | DATA register | Region | Pipe | Count (dwords) |')
        # The memory-pool table is the second ADDR/DATA table of a section (the first is the indexed state).
        tables = [k for k, line in enumerate(sec) if line == '| ADDR register | DATA register | Region | Pipe | Count (dwords) |']
        f['mempool'] = table_rows(sec[tables[1]:], sec[tables[1]]) if len(tables) > 1 else None
        f['plain'] = list_line(sec, 'Plain register lists')
        f['pre_cd'] = list_line(sec, 'Registers read over AHB before the crash dumper runs')
        f['gmu_gx'] = list_line(sec, 'GMU GX-side lists')
        f['external'] = list_line(sec, 'External blocks')
        cp_start = [k for k, line in enumerate(sec) if line.startswith('CP registers per pipe')]
        cl_start = [k for k, line in enumerate(sec) if line.startswith('Cluster (MVC) registers')]
        hdr = '| Cluster | Region | Pipe | Context | Ranges | Sub-block select |'
        f['cp_pipe'] = table_rows(sec[cp_start[0]:], hdr) if cp_start else None
        f['cluster'] = table_rows(sec[cl_start[0]:], hdr) if cl_start else None
        f['sp'] = table_rows(sec, '| Cluster | Region | SPs | uSPTPs | State type | Pipe | Context | Location | Ranges | Register base |')
        f['shader'] = table_rows(sec, '| State type | Size (dwords) | SPs | uSPTP | Pipe | Location | Region | Contexts |')
        for key, source in reuse.items():
            if key == 'cx_misc':
                continue
            if f.get(key) is not None:
                raise SystemExit('%s has its own %s although it is said to reuse %s' % (fam, key, source))
            f[key] = families[source][key]
        for key in ('indexed', 'mempool', 'plain', 'pre_cd', 'gmu_gx', 'external', 'cp_pipe', 'cluster', 'sp', 'shader'):
            if f[key] is None:
                raise SystemExit('%s: no %s table' % (fam, key))
        # GMU-side lists the section does not place (GMU, RSCC, CX_MISC): read with the external blocks.
        named = set()
        for key in ('plain', 'pre_cd', 'gmu_gx', 'external'):
            named |= {n for n, _ in f[key]}
        extra = []
        for suffix in ('gmu_registers', 'gmuao_registers', 'gmucx_registers', 'rscc_rsc_registers', 'cx_misc_registers'):
            name = '%s_%s' % (prefix, suffix)
            if suffix == 'cx_misc_registers' and 'cx_misc' in reuse:
                name = '%s_%s' % (dict((a, b) for a, b, _, _ in FAMILIES)[reuse['cx_misc']], suffix)
            if name in ranges and name not in named:
                extra.append((name, 'UNSLICE'))
        f['extra'] = extra
        f['prefix'] = prefix
        f['column'] = column
        families[fam] = f

    out = [LICENSE.strip(), '',
           '// The GPU state capture tables of docs/Hardware/Qualcomm/AdrenoA8xx.Snapshot.md (section 15 of AdrenoA8xx.md, "GPU state capture").',
           '// Generated by generate_snapshot.py beside this file from the companion: change the document and generate again; do not edit this file.',
           '//',
           '// Register offsets are 32-bit words from the GPU register base. Ranges are inclusive. Only the KGSL table families of the unit\'s chips are',
           '// here: 8.0 (A830), 8.2 (A840; the other GEN2 chips have no KGSL tables and use these, status file) and 8.3 (A810, with the lists the',
           '// companion says it takes from 8.0).',
           '#pragma once', '#include <stdint.h>',
           '#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCatalog.hpp"',
           '#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"',
           '#include "Utility/ArrayView.hpp"', '',
           'namespace hardware::adreno_a8xx::snapshot {', '',
           'enum class Region : uint8_t { Unslice, Slice };',
           '// CP_APERTURE_CNTL_* bits 11:8 and SP_READ_SEL.',
           'enum class Cluster : uint8_t { %s };' % ', '.join('%s = %d' % (pascal(k), v) for k, v in CLUSTERS.items()),
           '// CP_APERTURE_CNTL_*.CONTEXTID3D (bits 5:4).',
           'enum class Context : uint8_t { NonContext = 0, Toggle = 1, ForceContext0 = 2, ForceContext1 = 3 };',
           '// SP_READ_SEL bits 20:18.',
           'enum class Location : uint8_t { %s };' % ', '.join('%s = %d' % (pascal(k), v) for k, v in LOCATIONS.items()),
           '// SP_READ_SEL bits 15:8.',
           'namespace state {']
    for name, value in sorted(state_types.items(), key=lambda kv: kv[1]):
        out.append('inline constexpr uint8_t k%s = %d;' % (pascal(name), value))
    out += ['}  // namespace state', '',
            'struct Range {', '  uint32_t first, last;   // inclusive', '  constexpr uint32_t count() const { return last - first + 1; }', '};',
            'struct RangeList {', '  const char* name;', '  ArrayView<const Range> ranges;', '  uint32_t registers;   // the sum of the counts', '};', '',
            'struct IndexedEntry {', '  uint32_t addr, data;   // the ADDR and DATA registers', '  Region region;', '  Pipe pipe;',
            '  uint32_t count;        // dwords', '};',
            'struct ListEntry {', '  const RangeList* list;', '  Region region;', '};',
            'struct ClusterEntry {', '  Cluster cluster;', '  Region region;', '  Pipe pipe;', '  Context context;', '  const RangeList* list;',
            '  int32_t sub_block;     // RB_SUB_BLOCK_SEL_CNTL value, -1: none', '};',
            'struct SpRegisterEntry {', '  Cluster cluster;', '  Region region;', '  uint8_t sps, usptps;', '  uint8_t state_type;', '  Pipe pipe;',
            '  uint8_t context;       // SP_READ_SEL bits 30:26', '  Location location;', '  const RangeList* list;',
            '  uint32_t base;         // register r is read at SP_AHB_READ_APERTURE + (r - base)', '};',
            'struct ShaderMemoryEntry {', '  uint8_t state_type;', '  uint32_t size;          // dwords', '  uint8_t sps;',
            '  uint8_t usptp;         // the uSPTP id (uSPTP0 0, uSPTP1 1, SPTOP 15)', '  Pipe pipe;', '  Location location;', '  Region region;',
            '  uint8_t contexts;', '};',
            'struct DebugBusBlock {', '  uint16_t id;', '  const char* name;', '};', '']

    referenced = set()
    for fam, f in families.items():
        for key in ('plain', 'pre_cd', 'gmu_gx', 'external', 'extra'):
            for n, _ in f[key]:
                referenced.add(n)
        for row in f['cp_pipe'] + f['cluster']:
            referenced.add(row[4].strip('`'))
        for row in f['sp']:
            referenced.add(row[8].strip('`'))
    for n in sorted(referenced):
        if n not in ranges:
            raise SystemExit('list %s is named but not defined' % n)
        rs, _ = ranges[n]
        out.append('inline constexpr Range k%sRanges[] = {' % pascal(n))
        body = ', '.join('{0x%05x, 0x%05x}' % (a, b) for a, b in rs)
        line = '   '
        for token in body.split(', '):
            if len(line) + len(token) + 2 > 150:
                out.append(line.rstrip())
                line = '   '
            line += ' ' + token + ','
        out.append(line.rstrip())
        out.append('};')
        out.append('inline constexpr RangeList k%s{"%s", k%sRanges, %d};' % (pascal(n), n, pascal(n), sum(b - a + 1 for a, b in rs)))
    out.append('')

    def region(text):
        if text not in ('UNSLICE', 'SLICE'):
            raise SystemExit('region %r' % text)
        return 'Region::Unslice' if text == 'UNSLICE' else 'Region::Slice'

    def pipe(text):
        if text not in PIPES:
            raise SystemExit('pipe %r' % text)
        return 'Pipe::' + PIPES[text]

    def list_region(name, given):
        actual = ranges[name][1]
        if given and given != actual:
            raise SystemExit('%s: the family line says %s, the list %s' % (name, given, actual))
        return region(given or actual)

    for fam, f in families.items():
        tag = fam.replace('.', '_')
        p = 'k%s' % pascal('family_' + tag)
        out.append('// ---- KGSL %s (`%s` tables)' % (fam, f['prefix']))
        out.append('inline constexpr IndexedEntry %sIndexed[] = {' % p)
        for row in f['indexed']:
            if len(row) != 5:
                raise SystemExit('%s indexed row %r' % (fam, row))
            out.append('    {reg::gpu::k%s, reg::gpu::k%s, %s, %s, 0x%x},' % (pascal(row[0]), pascal(row[1]), region(row[2]), pipe(row[3]), number(row[4])))
        out.append('};')
        out.append('inline constexpr IndexedEntry %sMemPool[] = {' % p)
        for row in f['mempool']:
            out.append('    {reg::gpu::k%s, reg::gpu::k%s, %s, %s, 0x%x},' % (pascal(row[0]), pascal(row[1]), region(row[2]), pipe(row[3]), number(row[4])))
        out.append('};')
        for key, label in (('plain', 'Plain'), ('pre_cd', 'PreCd'), ('gmu_gx', 'GmuGx'), ('external', 'External'), ('extra', 'GmuSide')):
            out.append('inline constexpr ListEntry %s%s[] = {' % (p, label))
            for n, given in f[key]:
                if n not in ranges:
                    raise SystemExit('%s: list %s not defined' % (fam, n))
                out.append('    {&k%s, %s},' % (pascal(n), list_region(n, given)))
            out.append('};')
        for key, label in (('cp_pipe', 'CpPipe'), ('cluster', 'Cluster')):
            out.append('inline constexpr ClusterEntry %s%s[] = {' % (p, label))
            for row in f[key]:
                if len(row) != 6:
                    raise SystemExit('%s %s row %r' % (fam, key, row))
                n = row[4].strip('`')
                if row[0] not in CLUSTERS or row[3] not in CONTEXTS:
                    raise SystemExit('%s: cluster/context %r' % (fam, row))
                if region(row[1]) != list_region(n, None) and ranges[n][1] == 'SLICE':
                    raise SystemExit('%s: %s is a slice list read as unsliced' % (fam, n))
                out.append('    {Cluster::%s, %s, %s, Context::%s, &k%s, %d},' % (
                    pascal(row[0]), region(row[1]), pipe(row[2]),
                    {'NON_CONTEXT': 'NonContext', 'TOGGLE': 'Toggle', 'FORCE_CTXT_0': 'ForceContext0', 'FORCE_CTXT_1': 'ForceContext1'}[row[3]],
                    pascal(n), sub_block(row[5], n)))
            out.append('};')
        out.append('inline constexpr SpRegisterEntry %sSpRegisters[] = {' % p)
        for row in f['sp']:
            if len(row) != 10:
                raise SystemExit('%s sp row %r' % (fam, row))
            n = row[8].strip('`')
            if row[4] not in state_types or row[7] not in LOCATIONS:
                raise SystemExit('%s: sp row %r' % (fam, row))
            out.append('    {Cluster::%s, %s, %d, %d, state::k%s, %s, %d, Location::%s, &k%s, 0x%x},' % (
                pascal(row[0]), region(row[1]), int(row[2]), int(row[3]), pascal(row[4]), pipe(row[5]), int(row[6]), pascal(row[7]), pascal(n),
                number(row[9])))
        out.append('};')
        out.append('inline constexpr ShaderMemoryEntry %sShaderMemory[] = {' % p)
        for row in f['shader']:
            if len(row) != 8 or row[0] not in state_types or row[3] not in USPTP_IDS or row[5] not in LOCATIONS:
                raise SystemExit('%s shader row %r' % (fam, row))
            out.append('    {state::k%s, 0x%x, %d, %d, %s, Location::%s, %s, %d},' % (
                pascal(row[0]), number(row[1]), int(row[2]), USPTP_IDS[row[3]], pipe(row[4]), pascal(row[5]), region(row[6]), int(row[7])))
        out.append('};')
        out.append('// The GX debug-bus blocks of the family (column %s of the block table); blocks 1-3 (CX_DBGC) and 8 (GBIF GX) are on every chip.' % fam)
        out.append('inline constexpr DebugBusBlock %sDebugBus[] = {' % p)
        for bid, name, cols in debug_bus:
            if cols[f['column']]:
                out.append('    {%d, "%s"},' % (bid, name))
        out.append('};')
        out.append('')

    out += ['struct FamilyTables {', '  const char* name;   // the KGSL revision whose tables these are',
            '  ArrayView<const IndexedEntry> indexed, mem_pool;',
            '  ArrayView<const ListEntry> plain, pre_crash_dumper, gmu_gx, external, gmu_side;',
            '  ArrayView<const ClusterEntry> cp_pipe, cluster;', '  ArrayView<const SpRegisterEntry> sp_registers;',
            '  ArrayView<const ShaderMemoryEntry> shader_memory;', '  ArrayView<const DebugBusBlock> debug_bus;', '};']
    for fam, f in families.items():
        p = 'k%s' % pascal('family_' + fam.replace('.', '_'))
        out.append('inline constexpr FamilyTables %s{"%s", %sIndexed, %sMemPool,' % (p, fam, p, p))
        out.append('    %sPlain, %sPreCd, %sGmuGx, %sExternal, %sGmuSide,' % (p, p, p, p, p))
        out.append('    %sCpPipe, %sCluster, %sSpRegisters, %sShaderMemory, %sDebugBus};' % (p, p, p, p, p))
    out += ['',
            '// The CX_DBGC blocks (read through CX_DBGC) and the GBIF GX block (through DBGC) of every chip.',
            'inline constexpr uint16_t kCxBlockGbif = 1, kCxBlockGmu = 2, kCxBlockCx = 3, kGxBlockGbif = 8;', '',
            '}  // namespace hardware::adreno_a8xx::snapshot']
    open(os.path.join(here, 'AdrenoA8xxSnapshotTables.hpp'), 'w').write('\n'.join(out) + '\n')
    if os.environ.get('SHOW_COUNTS'):
        for fam, f in families.items():
            print(fam, {k: len(v) for k, v in f.items() if isinstance(v, list)})


main()

#!/usr/bin/env python3
# Writes AmdNavi1xStateRegisters.hpp from docs/Hardware/AMD/Navi1x.Registers.md (every register of the graphics core with its fields,
# the enumerations and the resource descriptor words) and AmdNavi1xPerfCounterTables.hpp from docs/Hardware/AMD/Navi1x.PerfCounters.md
# (the counter blocks, their select and counter registers, the SPM block-select values). Run from anywhere:
#   python3 -I src/Hardware/GraphicsProcessingUnit/AMD/Navi1x/generate_state.py
# Both headers are generated so that they cannot drift from the companions: change a companion and generate again; do not edit the headers
# by hand.
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..', '..', '..', '..'))
DOCS = os.path.join(REPO, 'docs', 'Hardware', 'AMD')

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
    # Upper-case words (register, field and value names) become Pascal case; a word already in mixed case (an enumeration name such as
    # ReadPolicy) keeps its case.
    return ''.join(p[:1].upper() + (p[1:].lower() if p.upper() == p else p[1:]) for p in re.split(r'[^A-Za-z0-9]+', name) if p)


def die(message):
    sys.stderr.write('generate_state.py: %s\n' % message)
    sys.exit(1)


FIELD = re.compile(r'`([A-Za-z0-9_]+)` \[(\d+)(?::(\d+))?\](?: \(([A-Za-z0-9_]+)\))?')
SECTIONS = [
    ('Privileged and system registers', 'privileged'),
    ('Config registers', 'config'),
    ('Persistent-state (SH) registers', 'sh'),
    ('Context registers', 'context'),
    ('User-config registers', 'uconfig'),
]


def parse_fields(text, where):
    fields = []
    for part in text.split(';'):
        part = part.strip()
        if not part:
            continue
        m = FIELD.fullmatch(part)
        if not m:
            die('%s: cannot read field "%s"' % (where, part))
        high = int(m.group(2))
        low = int(m.group(3)) if m.group(3) is not None else high
        if low > high or high > 31:
            die('%s: bad bit range in "%s"' % (where, part))
        fields.append((m.group(1), low, high - low + 1, m.group(4)))
    return fields


def parse_registers():
    text = open(os.path.join(DOCS, 'Navi1x.Registers.md')).read()
    registers = []        # (section, offset, name, fields or None, same_as)
    descriptors = []      # (offset or None, name, fields)
    enums = []            # (name, [(value, name)])
    section = None
    in_descriptors = False
    for line in text.splitlines():
        if line.startswith('## '):
            heading = line[3:]
            section = None
            in_descriptors = heading.startswith('Resource descriptor words')
            for start, space in SECTIONS:
                if heading.startswith(start):
                    section = space
            continue
        if not line.startswith('| '):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if len(cells) == 3 and (section or in_descriptors) and (cells[0].startswith('0x') or cells[0] == '-'):
            offset = int(cells[0], 16) if cells[0] != '-' else None
            name, body = cells[1], cells[2]
            if body.startswith('same fields as '):
                fields, same = None, body[len('same fields as '):].strip()
            elif body.startswith('(whole'):
                fields, same = [], None
            else:
                fields, same = parse_fields(body, name), None
            if in_descriptors:
                descriptors.append((offset, name, fields or []))
            else:
                registers.append((section, offset, name, fields, same))
        elif len(cells) == 2 and '=' in cells[1] and cells[0] not in ('Enumeration',):
            values = []
            for item in cells[1].split(', '):
                value, _, vname = item.partition('=')
                values.append((int(value), vname.strip()))
            enums.append((cells[0], values))
    if len(registers) < 1500:
        die('only %d registers read' % len(registers))
    return registers, descriptors, enums


def write_state(registers, descriptors, enums):
    out = [LICENSE, '',
           '// The graphics-core registers of Navi 10, 12, 14 and Cyan Skillfish as the state code of docs/Hardware/AMD/Navi1x.md section 11',
           '// writes them: every register, field and enumeration of docs/Hardware/AMD/Navi1x.Registers.md and the resource descriptor words.',
           '// Generated from that table by generate_state.py beside this file; do not edit this file.',
           '//',
           '// A register is its byte offset in the register BAR; `kName_Field` is a field as {shift, bits}. A register with "same fields as X"',
           '// uses the fields of X. `sh_index` and friends give the dword index a SET_*_REG packet starts from (amd_core\'s writer takes the',
           '// absolute dword index). Enumerations are namespaces of `k<Value>` constants; descriptor words are dword indices with their fields.',
           '#pragma once',
           '#include <stdint.h>',
           '#include "Hardware/Driver/RegisterSpace.hpp"',
           '',
           'namespace hardware::amd_navi1x::st {',
           '',
           'using Field = driver::RegisterField;',
           '',
           'inline constexpr uint32_t kConfigBase = 0x8000, kShBase = 0xB000, kContextBase = 0x28000, kUconfigBase = 0x30000;',
           'constexpr uint32_t dword_index(uint32_t byte_offset) { return byte_offset / 4; }',
           '']
    names = set()
    counts = {}
    nfields = 0
    known = {r[2] for r in registers}
    for section, offset, name, fields, same in registers:
        cname = 'k' + pascal(name)
        if cname in names:
            die('register name %s twice' % cname)
        names.add(cname)
        counts[section] = counts.get(section, 0) + 1
        note = ''
        if same:
            if same not in known:
                die('%s: same fields as unknown %s' % (name, same))
            note = '   // fields of %s' % same
        out.append('inline constexpr uint32_t %s = 0x%05X;%s' % (cname, offset, note))
        for fname, shift, bits, enum in fields or []:
            if bits == 32:
                continue
            fc = '%s_%s' % (cname, pascal(fname))
            if fc in names:
                continue   # a field listed twice under one register keeps its first position
            names.add(fc)
            nfields += 1
            out.append('inline constexpr Field %s{%d, %d};%s' % (fc, shift, bits, ('   // ' + enum) if enum else ''))
    out.append('')
    out.append('inline constexpr uint32_t kRegisterCount = %d;' % len(registers))
    out.append('inline constexpr uint32_t kFieldCount = %d;' % nfields)
    for _, space in SECTIONS:
        out.append('inline constexpr uint32_t k%sRegisterCount = %d;' % (pascal(space), counts.get(space, 0)))
    out.append('')
    out.append('// --- resource descriptor words (dword index inside the descriptor) ---')
    out.append('namespace desc {')
    for offset, name, fields in descriptors:
        cname = 'k' + pascal(name)
        if offset is None:
            out.append('// %s: not a descriptor word (an export instruction field set)' % name)
        else:
            out.append('inline constexpr uint32_t %s = %d;' % (cname, offset // 4))
        for fname, shift, bits, enum in fields:
            if bits == 32:
                continue
            out.append('inline constexpr Field %s_%s{%d, %d};' % (cname, pascal(fname), shift, bits))
    out.append('}  // namespace desc')
    out.append('')
    out.append('// --- enumerations ---')
    out.append('namespace en {')
    enames = set()
    for ename, values in enums:
        space = pascal(ename)
        if space in enames:
            die('enumeration %s twice' % ename)
        enames.add(space)
        out.append('namespace %s {' % space)
        seen = set()
        for value, vname in values:
            c = 'k' + pascal(vname)
            if c in seen:
                continue
            seen.add(c)
            out.append('inline constexpr uint32_t %s = %d;' % (c, value))
        out.append('}  // namespace %s' % space)
    out.append('}  // namespace en')
    out.append('')
    out.append('}  // namespace hardware::amd_navi1x::st')
    out.append('')
    open(os.path.join(HERE, 'AmdNavi1xStateRegisters.hpp'), 'w').write('\n'.join(out))
    return len(registers), nfields, len(enums), len(descriptors)


# --- Performance counters ------------------------------------------------------------------------------------------------------------

SCOPES = {'global': 'kGlobal', 'per shader engine': 'kShaderEngine', 'per shader array': 'kShaderArray'}
ADDR = re.compile(r'`0x([0-9A-Fa-f]+)` ([A-Z0-9_]+)')


def parse_perf():
    text = open(os.path.join(DOCS, 'Navi1x.PerfCounters.md')).read()
    blocks = []
    lists = {}
    current = None
    spm_global, spm_se = [], []
    table = None
    for line in text.splitlines():
        if line.startswith('## SPM global'):
            table = spm_global
            current = None
            continue
        if line.startswith('## SPM shader-engine'):
            table = spm_se
            current = None
            continue
        if line.startswith('### '):
            current = line[4:].strip()
            lists[current] = {'select': [], 'select1': [], 'counter': [], 'select_or': None}
            table = None
            continue
        if current and line.startswith('- '):
            key, _, rest = line[2:].partition(':')
            addrs = [int(a, 16) for a, _ in ADDR.findall(rest)]
            if key == 'SELECT':
                lists[current]['select'] = addrs
            elif key == 'SELECT1':
                lists[current]['select1'] = addrs
            elif key.startswith('counter'):
                lists[current]['counter'] = addrs
            elif key == 'select_or':
                m = re.search(r'S_[0-9A-F]+_([A-Z_]+)\((\d+)\)', rest)
                if not m:
                    die('cannot read select_or of %s' % current)
                lists[current]['select_or'] = (m.group(1), int(m.group(2)))
            continue
        if not line.startswith('| '):
            continue
        cells = [c.strip() for c in line.strip().strip('|').split('|')]
        if table is not None and len(cells) == 2 and cells[0].isdigit():
            table.append((int(cells[0]), cells[1]))
        elif len(cells) == 7 and cells[0] not in ('Block',) and not cells[0].startswith('---'):
            if cells[1] not in SCOPES:
                continue
            spm = cells[6]
            if spm == 'none':
                spm_info = None
            else:
                m = re.fullmatch(r'(\d+) / (\d+) / (global|SE) (\d+) \(([A-Z0-9_]+)\)', spm)
                if not m:
                    die('cannot read SPM column of %s: %s' % (cells[0], spm))
                spm_info = (int(m.group(1)), int(m.group(2)), m.group(3) == 'SE', int(m.group(4)))
            blocks.append({'name': cells[0], 'scope': SCOPES[cells[1]], 'selectors': int(cells[2]),
                           'instances': int(cells[3]) if cells[3] else 0, 'counters': int(cells[4]),
                           'flags': [f.strip() for f in cells[5].split(',') if f.strip()], 'spm': spm_info})
    for b in blocks:
        if b['name'] not in lists:
            die('no register list for %s' % b['name'])
        b.update(lists[b['name']])
        if len(b['select']) > b['counters']:
            die('%s: more selects than counters' % b['name'])
    if len(blocks) < 25:
        die('only %d counter blocks read' % len(blocks))
    return blocks, spm_global, spm_se


def write_perf(blocks, spm_global, spm_se):
    out = [LICENSE, '',
           '// The performance-counter blocks of Navi 10, 12, 14 and Cyan Skillfish (docs/Hardware/AMD/Navi1x.md 11.13): every row of',
           '// docs/Hardware/AMD/Navi1x.PerfCounters.md. Generated from that table by generate_state.py beside this file; do not edit this file.',
           '//',
           '// Each block gives its scope, event-selector count, fixed instance count (0: one, or the count the chip reports for the scope),',
           '// counter count, flags, the SPM modules/wires/block select, and the byte offsets of its SELECT, SELECT1 and counter LO registers',
           '// (counter n at counter_lo[0] + 8 n where only one is listed). The SPM block-select values of the global and shader-engine segments',
           '// follow.',
           '#pragma once',
           '#include <stdint.h>',
           '',
           'namespace hardware::amd_navi1x::perf {',
           '',
           'enum class Scope : uint8_t { kGlobal, kShaderEngine, kShaderArray };',
           'inline constexpr uint32_t kFlagSe = 1, kFlagInstanceGroups = 2, kFlagShaderWindowed = 4, kFlagShader = 8;',
           'inline constexpr uint32_t kMaxSelects = 16, kMaxSelect1 = 4, kMaxCounterLo = 2;',
           '',
           'struct BlockInfo {',
           '  const char* name;',
           '  Scope scope;',
           '  uint16_t selectors;',
           '  uint8_t instances;',
           '  uint8_t counters;',
           '  uint8_t flags;',
           '  bool spm;                 // has streaming modules',
           '  uint8_t spm_modules, spm_wires;',
           '  bool spm_se;              // block select in the shader-engine numbering',
           '  uint8_t spm_block_select;',
           '  uint8_t select_count, select1_count, counter_lo_count;',
           '  uint32_t select[kMaxSelects];',
           '  uint32_t select1[kMaxSelect1];',
           '  uint32_t counter_lo[kMaxCounterLo];',
           '  uint32_t select_or;       // bits ORed into every SELECT (SQ: SQC_BANK_MASK)',
           '};',
           '',
           'inline constexpr BlockInfo kBlocks[] = {']
    flagmap = {'SE': 'kFlagSe', 'INSTANCE_GROUPS': 'kFlagInstanceGroups', 'SHADER_WINDOWED': 'kFlagShaderWindowed', 'SHADER': 'kFlagShader'}
    for b in blocks:
        if len(b['select']) > 16 or len(b['select1']) > 4 or len(b['counter']) > 2:
            die('%s: list too long' % b['name'])
        flags = ' | '.join(flagmap[f] for f in b['flags']) or '0'
        spm = b['spm']
        select_or = '0'
        if b['select_or']:
            fname, value = b['select_or']
            if fname != 'SQC_BANK_MASK':
                die('unknown select_or field %s' % fname)
            # SQ_PERFCOUNTER0_SELECT.SQC_BANK_MASK is [15:12] in Navi1x.Registers.md; checked by the unit's static_assert.
            select_or = '%du << 12' % value
        def arr(values, n):
            vals = ['0x%05X' % v for v in values] + ['0'] * (n - len(values))
            return '{' + ', '.join(vals) + '}'
        out.append('    {"%s", Scope::%s, %d, %d, %d, %s, %s, %d, %d, %s, %d, %d, %d, %d, %s, %s, %s, %s},' % (
            b['name'], b['scope'], b['selectors'], b['instances'], b['counters'], flags,
            'true' if spm else 'false', spm[0] if spm else 0, spm[1] if spm else 0, 'true' if spm and spm[2] else 'false',
            spm[3] if spm else 0, len(b['select']), len(b['select1']), len(b['counter']),
            arr(b['select'], 16), arr(b['select1'], 4), arr(b['counter'], 2), select_or))
    out.append('};')
    out.append('inline constexpr uint32_t kBlockCount = %d;' % len(blocks))
    out.append('')
    out.append('struct SpmSelect {')
    out.append('  uint8_t value;')
    out.append('  const char* block;')
    out.append('};')
    out.append('inline constexpr SpmSelect kSpmGlobal[] = {')
    for v, n in spm_global:
        out.append('    {%d, "%s"},' % (v, n))
    out.append('};')
    out.append('inline constexpr SpmSelect kSpmShaderEngine[] = {')
    for v, n in spm_se:
        out.append('    {%d, "%s"},' % (v, n))
    out.append('};')
    out.append('// GFX10 uses global values 0-19 and shader-engine values 0-13 (the rest are GFX11 and later).')
    out.append('inline constexpr uint8_t kSpmGlobalLimit = 19, kSpmShaderEngineLimit = 13;')
    out.append('')
    out.append('}  // namespace hardware::amd_navi1x::perf')
    out.append('')
    open(os.path.join(HERE, 'AmdNavi1xPerfCounterTables.hpp'), 'w').write('\n'.join(out))
    return len(blocks)


if __name__ == '__main__':
    state = write_state(*parse_registers())
    perf = write_perf(*parse_perf())
    print('AmdNavi1xStateRegisters.hpp: %d registers, %d fields, %d enumerations, %d descriptor words' % state)
    print('AmdNavi1xPerfCounterTables.hpp: %d counter blocks' % perf)
